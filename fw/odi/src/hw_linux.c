/* The real backend: RTDRV sockopts, /proc, ioctls, process control. */
#include "hw.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int rt_fd = -1;

/* One raw socket for the whole run (librtk opens one per call). */
static int rtsock(void)
{
	if (rt_fd < 0)
		rt_fd = socket(AF_INET, SOCK_RAW, IPPROTO_RAW);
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

static void sin_set(struct sockaddr *sa, unsigned long a)
{
	struct sockaddr_in *s = (struct sockaddr_in *)(void *)sa;

	memset(s, 0, sizeof(*s));
	s->sin_family = AF_INET;
	s->sin_addr.s_addr = htonl((uint32_t)a);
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

static int route(int fd, unsigned long req, unsigned long gw)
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
	unsigned long mask = m->prefix == 32 ? 0xffffffffUL :
			     (0xffffffffUL << (32 - m->prefix)) & 0xffffffffUL;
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

static int lx_find_pid(void *ctx, const char *comm)
{
	DIR *d = opendir("/proc");
	struct dirent *e;
	int pid = 0;

	(void)ctx;
	if (!d)
		return 0;
	while (!pid && (e = readdir(d))) {
		char path[300], buf[64], *l, *r;
		long n;

		if (e->d_name[0] < '1' || e->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%s/stat", e->d_name);
		n = lx_read_file(NULL, path, buf, sizeof(buf) - 1);
		if (n <= 0)
			continue;
		buf[n] = 0;
		if (!(l = strchr(buf, '(')) || !(r = strchr(l, ')')))
			continue;
		*r = 0;
		if (!strcmp(l + 1, comm))
			pid = atoi(e->d_name);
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
			int fd = open("/dev/null", O_RDWR);

			setsid();
			if (fd >= 0) {
				dup2(fd, 0);
				dup2(fd, 1);
				dup2(fd, 2);
				if (fd > 2)
					close(fd);
			}
			execv(argv[0], argv);
			_exit(127);
		}
		_exit(0);
	}
	waitpid(c, &st, 0);
	return 0;
}

static int lx_reboot(void *ctx)
{
	(void)ctx;
	sync();
	return reboot(RB_AUTOBOOT) < 0 ? -errno : 0;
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
	h.omci_restart = lx_omci_restart;
	h.find_pid = lx_find_pid;
	h.reboot = lx_reboot;
	return &h;
}

#ifndef ODI_FAKE_HW
struct hw *odi_hw(void)
{
	return hw_linux();
}
#endif
