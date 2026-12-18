/* The real backend: RTDRV sockopts, /proc, ioctls, process control. */
#include "hw.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <netpacket/packet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/netlink.h>
#include <mtd/mtd-user.h>
#include <sys/ioctl.h>
#include <sys/msg.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "omci.h"
#include "util.h"

/*
 * The ioctl request parameter is int on musl (the target) and unsigned long
 * on glibc (host analysis builds); requests are passed in this type.
 */
#ifdef __GLIBC__
typedef unsigned long ioctl_req;
#else
typedef int ioctl_req;
#endif

static int rt_fd = -1;

/* One raw socket for the whole run (librtk opens one per call). */
static int rtsock(void)
{
	if (rt_fd < 0)
		rt_fd = socket(AF_INET, SOCK_RAW | SOCK_CLOEXEC, IPPROTO_RAW);
	return rt_fd;
}

void hw_linux_close(void)
{
	if (rt_fd >= 0)
		close(rt_fd);
	rt_fd = -1;
}

static int lx_get(void *ctx, int opt, void *buf, unsigned len)
{
	socklen_t l = len;
	int fd = rtsock(), r;

	(void)ctx;
	if (fd < 0)
		return -errno;
	r = getsockopt(fd, IPPROTO_IP, opt, buf, &l);
	return r < 0 ? -errno : r;
}

static int lx_set(void *ctx, int opt, const void *buf, unsigned len)
{
	int fd = rtsock(), r;

	(void)ctx;
	if (fd < 0)
		return -errno;
	r = setsockopt(fd, IPPROTO_IP, opt, buf, len);
	return r < 0 ? -errno : r;
}

static long lx_read_file(void *ctx, const char *path, char *buf, unsigned long cap)
{
	unsigned long got = 0;
	ssize_t n = 0;
	int fd;

	(void)ctx;
	if ((fd = open(path, O_RDONLY)) < 0)
		return -errno;
	while (got < cap && (n = read(fd, buf + got, cap - got)) > 0)
		got += (unsigned long)n;
	if (n < 0 && got == 0) {
		int e = errno;

		close(fd);
		return -e;
	}
	close(fd);
	return (long)got;
}

static int lx_write_proc(void *ctx, const char *path, const char *data)
{
	size_t len = strlen(data);
	ssize_t n;
	int fd, e;

	(void)ctx;
	if ((fd = open(path, O_WRONLY)) < 0)
		return -errno;
	n = write(fd, data, len);
	e = errno;
	close(fd);
	if (n < 0)
		return -e;
	return (size_t)n == len ? 0 : -EIO;
}

/* linux/if_vlan.h, without depending on kernel headers. */
struct vlan_args {
	int cmd;
	char device1[24];
	union {
		char device2[24];
		int VID;
		unsigned int skb_priority;
		unsigned int name_type;
		unsigned int bind_type;
		unsigned int flag;
	} u;
	short vlan_qos;
};
#define ODI_SIOCSIFVLAN 0x8983
#define ODI_ADD_VLAN_CMD 0
#define ODI_DEL_VLAN_CMD 1
#define ODI_SET_VLAN_NAME_TYPE_CMD 6
#define ODI_VLAN_NAME_TYPE_RAW_PLUS_VID_NO_PAD 3

static int vlan_cmd(int fd, int cmd, const char *dev, int vid)
{
	struct vlan_args a;

	memset(&a, 0, sizeof(a));
	a.cmd = cmd;
	snprintf(a.device1, sizeof(a.device1), "%s", dev);
	if (cmd == ODI_SET_VLAN_NAME_TYPE_CMD)
		a.u.name_type = ODI_VLAN_NAME_TYPE_RAW_PLUS_VID_NO_PAD;
	else
		a.u.VID = vid;
	return ioctl(fd, ODI_SIOCSIFVLAN, &a);
}

typedef char sockaddr_fits[sizeof(struct sockaddr) >= sizeof(struct sockaddr_in) ? 1 : -1];

static void sin_set(struct sockaddr *sa, unsigned long a)
{
	struct sockaddr_in s;

	memset(&s, 0, sizeof(s));
	s.sin_family = AF_INET;
	s.sin_addr.s_addr = htonl((uint32_t)a);
	memcpy(sa, &s, sizeof(s));
}

static int if_addr(int fd, const char *ifn, unsigned long a, unsigned long mask)
{
	struct ifreq r;

	memset(&r, 0, sizeof(r));
	snprintf(r.ifr_name, sizeof(r.ifr_name), "%s", ifn);
	sin_set(&r.ifr_addr, a);
	if (ioctl(fd, SIOCSIFADDR, &r) < 0)
		return -1;
	if (!a)
		return 0;
	sin_set(&r.ifr_netmask, mask);
	if (ioctl(fd, SIOCSIFNETMASK, &r) < 0)
		return -1;
	if (ioctl(fd, SIOCGIFFLAGS, &r) < 0)
		return -1;
	r.ifr_flags |= IFF_UP;
	return ioctl(fd, SIOCSIFFLAGS, &r);
}

static int route(int fd, ioctl_req req, unsigned long gw)
{
	struct rtentry rt;

	memset(&rt, 0, sizeof(rt));
	sin_set(&rt.rt_dst, 0);
	sin_set(&rt.rt_genmask, 0);
	sin_set(&rt.rt_gateway, gw);
	rt.rt_flags = RTF_UP | (gw ? RTF_GATEWAY : 0);
	return ioctl(fd, req, &rt);
}

static int lx_mgmt_set(void *ctx, const struct mgmt *m, char *err, unsigned cap)
{
	char ifn[IFNAMSIZ];
	unsigned long mask = m->prefix == 32 ? 0xffffffffUL
					     : (0xffffffffUL << (32 - m->prefix)) & 0xffffffffUL;
	int fd = socket(AF_INET, SOCK_DGRAM, 0), rc = -1;
	const char *step = "socket";

	(void)ctx;
	if (fd < 0)
		goto out;
	if (m->old_vlan && m->old_vlan != m->vlan) {
		snprintf(ifn, sizeof(ifn), "%s.%d", m->ifname, m->old_vlan);
		step = "remove the old VLAN interface";
		if (vlan_cmd(fd, ODI_DEL_VLAN_CMD, ifn, 0) < 0 && errno != ENODEV && errno != EINVAL)
			goto out;
	}
	if (m->vlan) {
		step = "set the VLAN name type";
		if (vlan_cmd(fd, ODI_SET_VLAN_NAME_TYPE_CMD, "", 0) < 0)
			goto out;
		step = "create the VLAN interface";
		if (vlan_cmd(fd, ODI_ADD_VLAN_CMD, m->ifname, m->vlan) < 0 && errno != EEXIST)
			goto out;
		step = "clear the address on the bridge";
		if (if_addr(fd, m->ifname, 0, 0) < 0)
			goto out;
		snprintf(ifn, sizeof(ifn), "%s.%d", m->ifname, m->vlan);
	} else {
		snprintf(ifn, sizeof(ifn), "%s", m->ifname);
	}
	step = "set the address";
	if (if_addr(fd, ifn, m->addr, mask) < 0)
		goto out;
	step = "remove the default route";
	if (route(fd, SIOCDELRT, 0) < 0 && errno != ESRCH && errno != ENOENT)
		goto out;
	if (m->gateway) {
		step = "add the default route";
		if (route(fd, SIOCADDRT, m->gateway) < 0)
			goto out;
	}
	rc = 0;
out:
	if (rc)
		snprintf(err, cap, "%s: %s", step, strerror(errno));
	if (fd >= 0)
		close(fd);
	return rc;
}

/* An alias label (br0:0) is one IPv4 address. Setting it creates it;
 * taking the label down deletes it (devinet_ioctl, SIOCSIFFLAGS on a
 * label with a colon: `ifconfig br0:0 down`). */
static int lx_addr_alias(void *ctx, const char *ifname, unsigned long addr, int prefix, char *err,
			 unsigned cap)
{
	unsigned long mask = prefix == 32 ? 0xffffffffUL
					  : (0xffffffffUL << (32 - prefix)) & 0xffffffffUL;
	int fd = socket(AF_INET, SOCK_DGRAM, 0), rc = -1;
	const char *step = "socket";
	struct ifreq r;

	(void)ctx;
	if (fd < 0)
		goto out;
	if (addr) {
		step = "set the address";
		rc = if_addr(fd, ifname, addr, mask);
		goto out;
	}
	memset(&r, 0, sizeof(r));
	snprintf(r.ifr_name, sizeof(r.ifr_name), "%s", ifname);
	step = "remove the address";
	if (ioctl(fd, SIOCGIFFLAGS, &r) < 0) {
		rc = errno == ENODEV || errno == EADDRNOTAVAIL ? 0 : -1;
		goto out;
	}
	r.ifr_flags &= ~IFF_UP;
	rc = ioctl(fd, SIOCSIFFLAGS, &r) < 0 ? -1 : 0;
out:
	if (rc)
		snprintf(err, cap, "%s %s: %s", ifname, step, strerror(errno));
	if (fd >= 0)
		close(fd);
	return rc;
}

static int lx_find_pid(void *ctx, const char *comm)
{
	DIR *d = opendir("/proc");
	const struct dirent *e;
	int pid = 0;

	(void)ctx;
	if (!d)
		return 0;
	while (!pid && (e = readdir(d))) {
		char path[300], buf[64];
		const char *l, *r;
		long n;

		if (e->d_name[0] < '1' || e->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%s/stat", e->d_name);
		n = lx_read_file(NULL, path, buf, sizeof(buf) - 1);
		if (n <= 0)
			continue;
		buf[n] = 0;
		/* "<pid> (<comm>) ...": comm itself may hold a ')' */
		if (!(l = strchr(buf, '(')) || !(r = strrchr(buf, ')')) || r < l)
			continue;
		if ((size_t)(r - l - 1) == strlen(comm) && !strncmp(l + 1, comm, strlen(comm)))
			pid = (int)str_num(e->d_name, 0, INT_MAX);
	}
	closedir(d);
	return pid;
}

static void sleep_ms(long ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
		;
}

static int lx_omci_restart(void *ctx, char *const argv[], char *err, unsigned cap)
{
	int pid = lx_find_pid(ctx, "omci_app"), k, st;
	pid_t c;

	if (pid > 0) {
		kill(pid, SIGTERM);
		for (k = 0; k < 50 && kill(pid, 0) == 0; k++)
			sleep_ms(100);
		if (kill(pid, 0) == 0) {
			kill(pid, SIGKILL);
			for (k = 0; k < 20 && kill(pid, 0) == 0; k++)
				sleep_ms(100);
		}
		if (kill(pid, 0) == 0) {
			snprintf(err, cap, "omci_app (pid %d) did not exit", pid);
			return -EBUSY;
		}
	}
	/* Double fork: omci_app is re-parented to init, no zombie here. */
	c = fork();
	if (c < 0) {
		snprintf(err, cap, "fork: %s", strerror(errno));
		return -errno;
	}
	if (c == 0) {
		if (fork() == 0) {
			int fd = open("/dev/null", O_RDWR), out;

			setsid();
			/* stdout and stderr into the FIFO odi daemon reads, never
			 * blocking: with the daemon gone, omci_app's writes fail
			 * (EAGAIN) once the pipe is full, they don't stall it.
			 * O_RDWR: the open succeeds without a reader. */
			if (mkfifo(odi_path(P_OMCIOUT), 0600) < 0 && errno != EEXIST)
				out = -1;
			else
				out = open(odi_path(P_OMCIOUT), O_RDWR | O_NONBLOCK);
			if (out < 0)
				out = fd;
			if (fd >= 0) {
				dup2(fd, 0);
				if (fd > 2)
					close(fd);
			}
			if (out >= 0) {
				dup2(out, 1);
				dup2(out, 2);
				if (out > 2 && out != fd)
					close(out);
			}
			execv(argv[0], argv);
			_exit(127);
		}
		_exit(0);
	}
	waitpid(c, &st, 0);
	return 0;
}

static int lx_mount(void *ctx, const char *src, const char *dir, const char *type)
{
	(void)ctx;
	return mount(src, dir, type, 0, NULL) < 0 ? -errno : 0;
}

static int lx_bind_mount(void *ctx, const char *src, const char *dir)
{
	(void)ctx;
	return mount(src, dir, NULL, MS_BIND, NULL) < 0 ? -errno : 0;
}

static int lx_umount(void *ctx, const char *dir)
{
	(void)ctx;
	return umount2(dir, MNT_DETACH) < 0 ? -errno : 0;
}

/* init_module(2) straight from the file: no insmod fork. The module
 * buffer lives only for the call. */
static int lx_insmod(void *ctx, const char *path)
{
	struct stat st;
	char *buf;
	int fd, rc = 0;
	ssize_t n = 0;

	(void)ctx;
	if ((fd = open(path, O_RDONLY)) < 0)
		return -errno;
	if (fstat(fd, &st) < 0) {
		rc = -errno;
		close(fd);
		return rc;
	}
	if (!(buf = malloc((size_t)st.st_size + 1))) {
		close(fd);
		return -ENOMEM;
	}
	while (n < st.st_size) {
		ssize_t r = read(fd, buf + n, (size_t)(st.st_size - n));

		if (r <= 0) {
			rc = r < 0 ? -errno : -EIO;
			break;
		}
		n += r;
	}
	close(fd);
	if (!rc && syscall(SYS_init_module, buf, (unsigned long)n, "") < 0)
		rc = errno == EEXIST ? 0 : -errno;
	free(buf);
	return rc;
}

static int lx_omci_send(void *ctx, const struct omci_msg *m)
{
	int q = msgget(OMCI_MSGQ_KEY, 0600), k;

	(void)ctx;
	if (q < 0)
		return -errno;
	for (k = 0; msgsnd(q, m, sizeof(*m) - sizeof(m->mtype), IPC_NOWAIT) < 0; k++) {
		if (errno != EAGAIN || k == 3)
			return -errno;
		sleep_ms(100);
	}
	return 0;
}

static int lx_run(void *ctx, char *const argv[])
{
	pid_t c;
	int st;

	(void)ctx;
	fflush(NULL);
	if ((c = fork()) < 0)
		return -errno;
	if (c == 0) {
		execv(argv[0], argv);
		_exit(127);
	}
	while (waitpid(c, &st, 0) < 0)
		if (errno != EINTR)
			return -errno;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

#ifndef SIOCBRADDBR
#define SIOCBRADDBR 0x89a0
#define SIOCBRADDIF 0x89a2
#endif

static int if_up(int fd, const char *name)
{
	struct ifreq ifr;

	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", name);
	if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0)
		return -1;
	ifr.ifr_flags |= IFF_UP;
	return ioctl(fd, SIOCSIFFLAGS, &ifr);
}

/* SIOCSIFHWADDR with the device down: a driver whose ndo_set_mac_address
 * is eth_mac_addr refuses a running device (-EBUSY). */
static int lx_set_mac(void *ctx, const char *ifname, const unsigned char *mac, char *err, unsigned cap)
{
	struct ifreq ifr;
	const char *step = "socket";
	int fd = socket(AF_INET, SOCK_DGRAM, 0), rc = -1, was_up = 0, e;
	short flags = 0;

	(void)ctx;
	if (fd < 0)
		goto out;
	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
	step = "read the flags";
	if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0)
		goto out;
	flags = ifr.ifr_flags;
	was_up = (flags & IFF_UP) != 0;
	if (was_up) {
		step = "take it down";
		ifr.ifr_flags = (short)(flags & ~IFF_UP);
		if (ioctl(fd, SIOCSIFFLAGS, &ifr) < 0)
			goto out;
	}
	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
	ifr.ifr_hwaddr.sa_family = 1; /* ARPHRD_ETHER */
	memcpy(ifr.ifr_hwaddr.sa_data, mac, 6);
	step = "set the MAC";
	rc = ioctl(fd, SIOCSIFHWADDR, &ifr) < 0 ? -1 : 0;
	if (was_up) {
		/* back up whether or not the MAC took */
		e = errno;
		memset(&ifr, 0, sizeof(ifr));
		snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
		ifr.ifr_flags = flags;
		if (ioctl(fd, SIOCSIFFLAGS, &ifr) < 0 && !rc) {
			step = "bring it back up";
			rc = -1;
		} else {
			errno = e;
		}
	}
out:
	if (rc)
		snprintf(err, cap, "%s: %s", step, strerror(errno));
	if (fd >= 0)
		close(fd);
	return rc;
}

static int lx_bridge(void *ctx, const char *br, const char *port, const unsigned char *mac,
		     char *err, unsigned cap)
{
	struct ifreq ifr;
	const char *step = "socket";
	int fd = socket(AF_INET, SOCK_DGRAM, 0), rc = -1;

	(void)ctx;
	if (fd < 0)
		goto out;
	step = "create the bridge";
	if (ioctl(fd, SIOCBRADDBR, br) < 0 && errno != EEXIST)
		goto out;
	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", br);
	step = "find the port";
	if (!(ifr.ifr_ifindex = (int)if_nametoindex(port)))
		goto out;
	step = "add the port";
	if (ioctl(fd, SIOCBRADDIF, &ifr) < 0 && errno != EBUSY)
		goto out;
	if (mac) {
		memset(&ifr, 0, sizeof(ifr));
		snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", br);
		ifr.ifr_hwaddr.sa_family = 1; /* ARPHRD_ETHER */
		memcpy(ifr.ifr_hwaddr.sa_data, mac, 6);
		step = "set the MAC";
		if (ioctl(fd, SIOCSIFHWADDR, &ifr) < 0)
			goto out;
	}
	step = "bring the port up";
	if (if_up(fd, port) < 0)
		goto out;
	step = "bring the bridge up";
	if (if_up(fd, br) < 0)
		goto out;
	rc = 0;
out:
	if (rc)
		snprintf(err, cap, "%s: %s", step, strerror(errno));
	if (fd >= 0)
		close(fd);
	return rc;
}

static int lx_mtd_open(void *ctx, int num, int rw)
{
	char path[24];
	int fd;

	(void)ctx;
	snprintf(path, sizeof(path), "/dev/mtd%d", num);
	if ((fd = open(path, rw ? O_RDWR : O_RDONLY)) < 0)
		return -errno;
	return fd; /* the caller's to close */
}

static int lx_mtd_info(void *ctx, int fd, unsigned long *size, unsigned long *erase)
{
	struct mtd_info_user mi;

	(void)ctx;
	if (ioctl(fd, MEMGETINFO, &mi) < 0)
		return -errno;
	*size = mi.size;
	*erase = mi.erasesize;
	return 0;
}

static int lx_mtd_erase(void *ctx, int fd, unsigned long off, unsigned long len)
{
	struct erase_info_user ei;

	(void)ctx;
	ei.start = (uint32_t)off;
	ei.length = (uint32_t)len;
	/*
	 * MEMERASE has the _IOC_WRITE bit (bit 31) set, so it does not fit a
	 * signed int; musl still types the request as int and the kernel reads
	 * the same 32 bits back, so the conversion keeps the bit pattern (GCC
	 * and clang define it as modulo 2^32).
	 */
	return ioctl(fd, (ioctl_req)MEMERASE, &ei) < 0 ? -errno : 0;
}

static int lx_reboot(void *ctx)
{
	(void)ctx;
	sync();
	return reboot(RB_AUTOBOOT) < 0 ? -errno : 0;
}

static long long lx_clock_now(void *ctx)
{
	struct timespec ts;

	(void)ctx;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int lx_clock_step(void *ctx, long long delta_us)
{
	struct timespec ts;
	long long us;

	(void)ctx;
	clock_gettime(CLOCK_REALTIME, &ts);
	us = (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000 + delta_us;
	ts.tv_sec = (time_t)(us / 1000000);
	ts.tv_nsec = (long)(us % 1000000) * 1000;
	return clock_settime(CLOCK_REALTIME, &ts) < 0 ? -errno : 0;
}

static int lx_clock_slew(void *ctx, long long delta_us)
{
	struct timeval tv;

	(void)ctx;
	tv.tv_sec = (time_t)(delta_us / 1000000);
	tv.tv_usec = (suseconds_t)(delta_us % 1000000);
	return adjtime(&tv, NULL) < 0 ? -errno : 0;
}

static int frame_fd = -1;

static long lx_frame_recv(void *ctx, const char *ifname, unsigned char *buf, unsigned long cap,
			  int *host)
{
	struct sockaddr_ll a;
	socklen_t al = sizeof(a);
	ssize_t n;

	(void)ctx;
	*host = 0;
	if (!ifname) {
		if (frame_fd >= 0)
			close(frame_fd);
		frame_fd = -1;
		return 0;
	}
	if (frame_fd < 0) {
		/* Protocol 0 until bound: no frame from another interface is
		 * queued in between. A small receive buffer: only the first
		 * frame to this host matters, the rest are dropped. */
		int rcv = 2048, e;

		memset(&a, 0, sizeof(a));
		a.sll_family = AF_PACKET;
		a.sll_protocol = htons(ETH_P_ALL);
		if (!(a.sll_ifindex = (int)if_nametoindex(ifname)))
			return -errno;
		if ((frame_fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, 0)) < 0)
			return -errno;
		setsockopt(frame_fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
		if (bind(frame_fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
			e = errno;
			close(frame_fd);
			frame_fd = -1;
			return -e;
		}
	}
	memset(&a, 0, sizeof(a));
	n = recvfrom(frame_fd, buf, cap, MSG_DONTWAIT, (struct sockaddr *)&a, &al);
	if (n < 0)
		return errno == EAGAIN ? 0 : -errno; /* EWOULDBLOCK is EAGAIN on Linux */
	*host = a.sll_pkttype == PACKET_HOST;
	return (long)n;
}

/* Stock libpr (lib/libpr.so), what sfpapp links: a NETLINK_USERSOCK (2)
 * raw socket bound to the thread's id, then one message to the kernel
 * (pid 0): a 16-byte netlink header and {u16 cmd 1 = register, u16 app,
 * u32 pid, u8 1, u8 pad, u16 mtu}, native byte order. sfpapp registers
 * app 5 with mtu 1600. A message from the kernel is the netlink header
 * and the payload (ptk_redirect_userApp_recvPkt). */
#define PR_PROTO 2
#define PR_APP_SFP 5
#define PR_MTU 1600

struct pr_reg {
	struct nlmsghdr h;
	uint16_t cmd, app;
	uint32_t pid;
	uint8_t flag, pad;
	uint16_t mtu;
};

static int pr_fd = -1;

static long lx_sfp_app_recv(void *ctx, unsigned char *buf, unsigned long cap)
{
	static unsigned char m[NLMSG_HDRLEN + PR_MTU];
	struct sockaddr_nl a;
	ssize_t n;
	size_t len;

	(void)ctx;
	if (pr_fd < 0) {
		struct pr_reg r;
		int e;

		if ((pr_fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, PR_PROTO)) < 0)
			return -errno;
		memset(&a, 0, sizeof(a));
		a.nl_family = AF_NETLINK;
		a.nl_pid = (uint32_t)getpid(); /* one thread: its id */
		memset(&r, 0, sizeof(r));
		r.h.nlmsg_len = sizeof(r);
		r.h.nlmsg_pid = a.nl_pid;
		r.cmd = 1;
		r.app = PR_APP_SFP;
		r.pid = a.nl_pid;
		r.flag = 1;
		r.mtu = PR_MTU;
		if (bind(pr_fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
			e = errno;
			close(pr_fd);
			pr_fd = -1;
			return -e;
		}
		a.nl_pid = 0; /* the kernel */
		if (sendto(pr_fd, &r, sizeof(r), 0, (struct sockaddr *)&a, sizeof(a)) < 0) {
			e = errno;
			close(pr_fd);
			pr_fd = -1;
			return -e;
		}
	}
	n = recv(pr_fd, m, sizeof(m), MSG_DONTWAIT);
	if (n < 0)
		return errno == EAGAIN ? 0 : -errno; /* EWOULDBLOCK is EAGAIN on Linux */
	if ((size_t)n <= NLMSG_HDRLEN) {
		if (cap)
			buf[0] = 0;
		return 1;
	}
	len = (size_t)n - NLMSG_HDRLEN;
	memcpy(buf, m + NLMSG_HDRLEN, len < cap ? len : cap);
	return (long)len;
}

struct hw *hw_linux(void)
{
	static struct hw h;

	h.rt.ro.ctx = NULL;
	h.rt.ro.get = lx_get;
	h.rt.set = lx_set;
	h.ctx = NULL;
	h.read_file = lx_read_file;
	h.write_proc = lx_write_proc;
	h.mgmt_set = lx_mgmt_set;
	h.addr_alias = lx_addr_alias;
	h.omci_restart = lx_omci_restart;
	h.omci_send = lx_omci_send;
	h.find_pid = lx_find_pid;
	h.reboot = lx_reboot;
	h.mount = lx_mount;
	h.bind_mount = lx_bind_mount;
	h.umount = lx_umount;
	h.insmod = lx_insmod;
	h.run = lx_run;
	h.bridge = lx_bridge;
	h.set_mac = lx_set_mac;
	h.mtd_open = lx_mtd_open;
	h.mtd_info = lx_mtd_info;
	h.mtd_erase = lx_mtd_erase;
	h.clock_now = lx_clock_now;
	h.clock_step = lx_clock_step;
	h.clock_slew = lx_clock_slew;
	h.frame_recv = lx_frame_recv;
	h.sfp_app_recv = lx_sfp_app_recv;
	return &h;
}

#ifndef ODI_FAKE_HW
struct hw *odi_hw(void)
{
	return hw_linux();
}
#endif
