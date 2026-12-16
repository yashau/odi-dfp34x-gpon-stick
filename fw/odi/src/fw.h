/* `odi system firmware`: the only way bank variables change.
 *
 *   install --manifest <rootfs.bin.manifest> [<file>]
 *       Check the build's sidecar manifest (this device, well-formed,
 *       built for this partition size), stream the rootfs image (stdin,
 *       or file) into the inactive bank's rootfs MTD one erase block at a
 *       time (no copy in RAM), erase the rest of the partition, check the
 *       image's size and the partition's MD5 against the manifest's
 *       image_size and padded_md5, copy the running kernel to the
 *       inactive kernel MTD and check it, then set sw_tryactive: the next
 *       boot tries the new bank once, a power cycle after that returns to
 *       the committed bank. tools/flash-inactive-bank.sh, without the
 *       copy in /var/tmp.
 *   install --commit
 *       After a trial boot that works: sw_commit = the running bank.
 *   status
 *       Running bank, sw_commit, sw_tryactive, versions (read-only).
 *
 * `odi version` shows the image's own manifest, /etc/odi/manifest
 * (ODI_MANIFEST overrides the path). Both manifests are written by
 * fw/scripts/assemble-rootfs.sh.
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

#define ODI_DEVICE "dfp-34x-2iy3"

/* An image manifest: /etc/odi/manifest in the image (the first five
 * fields), or the build's sidecar <rootfs.bin>.manifest (all of them). */
struct manifest {
	char device[32];
	char version[65];
	char commit[41];
	long long build_time;      /* SOURCE_DATE_EPOCH of the build */
	char payload[65];          /* sha256 of the tree, fw/scripts/payload-sha256.py */
	unsigned long image_size;  /* sidecar only */
	unsigned long part_size;   /* sidecar only: the partition it was built for */
	char md5[33];              /* sidecar only: padded MD5 */
};

/* 0, or -1 with err set. sidecar: the image fields are required too.
 * Keys this build doesn't know are ignored. */
int fw_manifest_read(const char *path, int sidecar, struct manifest *m, char *err, size_t cap);
/* `odi version`: 0, or 1 when the image has no valid manifest. */
int fw_print_version(const char *odi_version, FILE *out);

struct banks {
	int running;   /* 0 or 1 */
	int kmtd[2];   /* kernel MTD numbers, by bank */
	int rmtd[2];   /* rootfs MTD numbers */
};

/* 0, or -1 with err set. */
int fw_banks(const struct hw_ro *h, struct banks *b, char *err, size_t cap);

int fw_install(const struct hw *h, int in_fd, const struct manifest *m, FILE *out);
int fw_commit(const struct hw *h, FILE *out);
int fw_status(const struct hw_ro *h, FILE *out);

#endif
