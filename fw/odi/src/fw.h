/* `odi system firmware`: the only way bank variables change.
 *
 *   install --md5 <padded md5> [<file>]
 *       Stream the rootfs image (stdin, or file) into the inactive
 *       bank's rootfs MTD one erase block at a time (no copy in RAM),
 *       erase the rest of the partition, check its MD5 against the
 *       padded MD5 (tools/padded-md5.py), copy the running kernel to the
 *       inactive kernel MTD and check it, then set sw_tryactive: the next
 *       boot tries the new bank once, a power cycle after that returns to
 *       the committed bank. tools/flash-inactive-bank.sh, without the
 *       copy in /var/tmp.
 *   install --commit
 *       After a trial boot that works: sw_commit = the running bank.
 *   status
 *       Running bank, sw_commit, sw_tryactive, versions (read-only).
 *
 * Banks come from /proc/mtd (k0, r0, k1, r1) and /proc/cmdline
 * (root=31:<rootfs mtd>). The variables are written with the real nv
 * (/bin/nv.real), which /bin/nv refuses for everyone else. */
#ifndef ODI_FW_H
#define ODI_FW_H

#include <stdio.h>

#include "hw.h"

#ifndef ODI_NV_REAL
#define ODI_NV_REAL "/bin/nv.real"
#endif

struct banks {
	int running;   /* 0 or 1 */
	int kmtd[2];   /* kernel MTD numbers, by bank */
	int rmtd[2];   /* rootfs MTD numbers */
};

/* 0, or -1 with err set. */
int fw_banks(const struct hw_ro *h, struct banks *b, char *err, size_t cap);

int fw_install(const struct hw *h, int in_fd, const char *md5, FILE *out);
int fw_commit(const struct hw *h, FILE *out);
int fw_status(const struct hw_ro *h, FILE *out);

#endif
