/* The narrow interface between odi's logic and the stick. hw_linux.c
 * is the real one; tests/fake_hw.c records calls and serves fixtures. */
#ifndef ODI_HW_H
#define ODI_HW_H

#include "rtdrv.h"

struct omci_msg;

struct mgmt {
	const char *ifname;     /* "br0" */
	int vlan;               /* 0 = on ifname itself, else ifname.<vlan> */
	int old_vlan;           /* the VLAN interface to remove, or 0 */
	unsigned long addr;     /* host order */
	int prefix;
	unsigned long gateway;  /* 0 = none */
};

struct hw {
	struct rtio_rw rt;
	void *ctx;
	/* Read a small file (procfs, sysfs, mtd); returns bytes or -errno. */
	long (*read_file)(void *ctx, const char *path, char *buf, unsigned long cap);
	/* Write to a procfs/sysfs file in one write(); 0 or -errno. */
	int (*write_proc)(void *ctx, const char *path, const char *data);
	int (*mgmt_set)(void *ctx, const struct mgmt *m, char *err, unsigned cap);
	/* Set the IPv4 alias <ifname> (br0:0, ...), or remove it when addr is
	 * 0 (an alias that is not there is not an error). */
	int (*addr_alias)(void *ctx, const char *ifname, unsigned long addr, int prefix, char *err,
			  unsigned cap);
	/* Stop the running omci_app and start argv; 0 or -errno. */
	int (*omci_restart)(void *ctx, char *const argv[], char *err, unsigned cap);
	/* Queue a struct omci_msg for omci_app (omci.h); 0 or -errno. */
	int (*omci_send)(void *ctx, const struct omci_msg *m);
	/* PID of a running process by name, or 0. */
	int (*find_pid)(void *ctx, const char *comm);
	int (*reboot)(void *ctx);
	/* Boot-time plumbing for `odi init`. All return 0 or -errno. */
	int (*mount)(void *ctx, const char *src, const char *dir, const char *type);
	int (*insmod)(void *ctx, const char *path);
	/* Bind-mount the file or directory src over dir, and the lazy
	 * unmount of dir (MNT_DETACH: a process still using it keeps it). */
	int (*bind_mount)(void *ctx, const char *src, const char *dir);
	int (*umount)(void *ctx, const char *dir);
	/* Run a program and wait for it: its exit status, or -errno. */
	int (*run)(void *ctx, char *const argv[]);
	/* Create bridge br (if missing), add port, set the MAC (NULL: keep
	 * the kernel's), bring both up. */
	int (*bridge)(void *ctx, const char *br, const char *port, const unsigned char *mac,
		      char *err, unsigned cap);
	/* Set a device's MAC, taking it down around the change when it is
	 * up (and back up after). */
	int (*set_mac)(void *ctx, const char *ifname, const unsigned char *mac, char *err,
		       unsigned cap);
	/* MTD character devices for `odi system firmware`: an fd for
	 * /dev/mtd<num>, its size and erase size, and erasing a range.
	 * Reads and writes are plain read()/write() on the fd. */
	int (*mtd_open)(void *ctx, int num, int rw);
	int (*mtd_info)(void *ctx, int fd, unsigned long *size, unsigned long *erase);
	int (*mtd_erase)(void *ctx, int fd, unsigned long off, unsigned long len);
	/* The wall clock (there is no RTC): read it in microseconds since
	 * the epoch, step it by delta, or slew it by delta with adjtime().
	 * 0 or -errno. */
	long long (*clock_now)(void *ctx);
	int (*clock_step)(void *ctx, long long delta_us);
	int (*clock_slew)(void *ctx, long long delta_us);
	/* The next frame received on ifname, without waiting: an AF_PACKET
	 * socket for every protocol, bound to ifname on the first call
	 * (ifname NULL closes it). Its first cap bytes go to buf, and *host
	 * says whether the kernel took it as addressed to this host
	 * (PACKET_HOST). The bytes in buf, 0 when none is pending, or
	 * -errno. */
	long (*frame_recv)(void *ctx, const char *ifname, unsigned char *buf, unsigned long cap,
			   int *host);
	/* The next message the kernel's packet redirect has for user app
	 * 5, the 2IY3's sfpapp (the host's in-band LOID set, factory reset
	 * and LOID auth status query, while /proc/lan_sds/sfp_app is 1),
	 * without
	 * waiting: odi takes app 5 on the first call (stock libpr's
	 * ptk_redirect_userApp_reg) so the kernel's sends stop failing.
	 * Its payload's first cap bytes go to buf. The payload's length
	 * (at least 1: an empty one reads as one 0 byte), 0 when none is
	 * pending, or -errno. */
	long (*sfp_app_recv)(void *ctx, unsigned char *buf, unsigned long cap);
};

/* The read-only part, for `odi probe` and `odi show`. */
struct hw_ro {
	struct rtio rt;
	void *ctx;
	long (*read_file)(void *ctx, const char *path, char *buf, unsigned long cap);
	int (*find_pid)(void *ctx, const char *comm);
};

static inline struct hw_ro hw_readonly(const struct hw *h)
{
	struct hw_ro r;

	r.rt = h->rt.ro;
	r.ctx = h->ctx;
	r.read_file = h->read_file;
	r.find_pid = h->find_pid;
	return r;
}

/* The real stick. */
struct hw *hw_linux(void);
/* The backend odi runs on: hw_linux(), or the fake in a host build. */
struct hw *odi_hw(void);
void hw_linux_close(void);

#endif
