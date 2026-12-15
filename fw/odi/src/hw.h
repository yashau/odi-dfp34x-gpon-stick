/* The narrow interface between odi's logic and the stick. hw_linux.c
 * is the real one; tests/fake_hw.c records calls and serves fixtures. */
#ifndef ODI_HW_H
#define ODI_HW_H

#include "rtdrv.h"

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
	/* Stop the running omci_app and start argv; 0 or -errno. */
	int (*omci_restart)(void *ctx, char *const argv[], char *err, unsigned cap);
	/* PID of a running process by name, or 0. */
	int (*find_pid)(void *ctx, const char *comm);
	int (*reboot)(void *ctx);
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
