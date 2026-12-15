/* U-Boot environment reader; see ubootenv.h. */
#include "ubootenv.h"

#include <string.h>

uint32_t crc32_ieee(const uint8_t *p, size_t n)
{
	uint32_t c = 0xffffffffu;
	int k;

	while (n--) {
		c ^= *p++;
		for (k = 0; k < 8; k++)
			c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
	}
	return ~c;
}

static int try_hdr(struct envblob *e, int hdr)
{
	const uint8_t *d = e->data;
	uint32_t c, le, be;

	if (e->len <= (size_t)hdr + 2)
		return -1;
	c = crc32_ieee(d + hdr, e->len - (size_t)hdr);
	le = (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
	be = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
	if (c != le && c != be)
		return -1;
	e->hdr = hdr;
	e->big_endian = c == be && c != le;
	e->flags = hdr == 5 ? d[4] : 0;
	return 0;
}

int env_check(struct envblob *e, const uint8_t *data, size_t len)
{
	e->data = data;
	e->len = len;
	e->hdr = 0;
	e->big_endian = 0;
	e->flags = 0;
	if (!try_hdr(e, 4) || !try_hdr(e, 5))
		return 0;
	return -1;
}

int env_pick(const struct envblob *a, const struct envblob *b)
{
	if (!b->hdr)
		return 0;
	if (!a->hdr)
		return 1;
	if (a->flags == b->flags)
		return 0;
	/* U-Boot: 1 = active, 0 = obsolete; else a wrapping counter. */
	if (a->flags == 255 && b->flags == 0)
		return 1;
	if (b->flags == 255 && a->flags == 0)
		return 0;
	return b->flags > a->flags;
}

const char *env_get(const struct envblob *e, const char *name)
{
	const char *p, *end;
	size_t nl = strlen(name);

	if (!e->hdr)
		return NULL;
	p = (const char *)e->data + e->hdr;
	end = (const char *)e->data + e->len;
	while (p < end && *p) {
		const char *z = memchr(p, 0, (size_t)(end - p));

		if (!z)
			return NULL;
		if ((size_t)(z - p) > nl && !memcmp(p, name, nl) && p[nl] == '=')
			return p + nl + 1;
		p = z + 1;
	}
	return NULL;
}
