/* MD5 (RFC 1321), for verifying firmware written to flash against the
 * padded MD5 tools/padded-md5.py prints. Not for anything secret. */
#ifndef ODI_MD5_H
#define ODI_MD5_H

#include <stddef.h>
#include <stdint.h>

struct md5 {
	uint32_t s[4];
	uint64_t len;
	uint8_t buf[64];
};

void md5_init(struct md5 *m);
void md5_update(struct md5 *m, const void *data, size_t n);
/* 32 lowercase hex digits and a NUL into hex[33]. */
void md5_hex(struct md5 *m, char hex[33]);

#endif
