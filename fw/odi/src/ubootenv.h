/* Read-only U-Boot environment access (the `env` and `env2` MTD
 * partitions), so `odi show` can report the banks without running nv.
 *
 * Layout: CRC32 (little- or big-endian unknown: both are tried) over
 * the data, then an optional flags byte (redundant environment), then
 * NUL-separated name=value strings ending in an empty string. The
 * header size is detected by which CRC matches. Unverified on a stick:
 * `odi probe` prints which layout matched. */
#ifndef ODI_UBOOTENV_H
#define ODI_UBOOTENV_H

#include <stddef.h>
#include <stdint.h>

struct envblob {
	const uint8_t *data;
	size_t len;
	int hdr;        /* 4 or 5; 0 = invalid */
	int big_endian; /* CRC byte order that matched */
	uint8_t flags;  /* hdr 5 only */
};

uint32_t crc32_ieee(const uint8_t *p, size_t n);

/* Detect the header; returns 0 if a CRC matched. */
int env_check(struct envblob *e, const uint8_t *data, size_t len);

/* Of two valid copies, the one U-Boot would use (0 or 1). */
int env_pick(const struct envblob *a, const struct envblob *b);

/* Value of name, or NULL. */
const char *env_get(const struct envblob *e, const char *name);

#endif
