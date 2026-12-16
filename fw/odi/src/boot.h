/* `odi init` and `odi daemon`: what the image's init runs.
 *
 * The image's /etc/init.d/rcS does the base system first (mount proc,
 * sysfs, ramfs on /var, tmpfs on /dev, mdev -s, the /var directories,
 * lo and nas0 up): one busybox command each, nothing config-dependent.
 * Then it runs `odi init` once, and inittab respawns `odi daemon` and
 * `odi sshd`. See docs/custom-firmware.md, "odi init and odi daemon". */
#ifndef ODI_BOOT_H
#define ODI_BOOT_H

#include <stdio.h>

#include "hw.h"

struct cstate;
struct gstate;

#ifndef ODI_MODDIR
#define ODI_MODDIR "/lib/modules"
#endif
#ifndef ODI_DROPBEAR
#define ODI_DROPBEAR "/bin/dropbear"
#endif
#ifndef ODI_DROPBEARKEY
#define ODI_DROPBEARKEY "/bin/dropbearkey"
#endif

/* Every boot step in order; returns the number of steps that failed
 * (each failure is printed and the rest still run), or -1 if the boot
 * was handed to a reboot (an unconfirmed trial was rolled back). */
int odi_init(const struct hw *h, FILE *out);

/* The resident loop. passes > 0 runs that many 1-second passes without
 * sleeping (tests); 0 runs until SIGTERM. */
int odi_daemon(const struct hw *h, int passes, FILE *echo);

/* PON stall recovery must keep its hands off: no GPON serial, a MAC
 * trial (config apply --confirm), or a trial guard window (g: the guard
 * state, NULL if none). */
int rec_blocked(const char *gpon_sn, const struct cstate *s, const struct gstate *g);
/* The recovery's PON reset: deActivate, OMCI MIB reset, activate O1. */
void rec_pon_reset(const struct hw *h, FILE *o);

/* exec dropbear with the configured port and host key; returns only on
 * failure. */
int odi_sshd(const struct hw *h);

#endif
