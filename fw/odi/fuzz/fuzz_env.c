/* Fuzz the U-Boot environment reader (ubootenv.c) with the input as the
 * env and env2 MTD partitions: a 16-bit split point, then both copies.
 * The partitions are written by U-Boot, nv and (on a stock bank) the
 * vendor's firmware. Property: a value env_get() returns lies inside the
 * blob and is NUL-terminated there. */
#include "fuzz.h"

#include "../src/ubootenv.h"

static void lookups(const struct envblob *e, const uint8_t *blob, size_t len, const char *extra)
{
	static const char *const names[] = { "sw_active",
					     "sw_commit",
					     "sw_tryactive",
					     "sw_version0",
					     "sw_version1",
					     "bootcmd",
					     "",
					     "=",
					     NULL };
	int k;

	for (k = 0; names[k] || extra; k++) {
		const char *name = names[k] ? names[k] : extra;
		const char *v = env_get(e, name);

		if (v) {
			FUZZ_ASSERT((const uint8_t *)v >= blob && (const uint8_t *)v < blob + len);
			FUZZ_ASSERT(memchr(v, 0, (size_t)(blob + len - (const uint8_t *)v)));
		}
		if (!names[k])
			break;
	}
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct envblob e[2];
	char name[32];
	size_t split, n;
	uint8_t *a, *b;

	if (size < 2)
		return 0;
	split = (size_t)data[0] << 8 | data[1];
	data += 2;
	size -= 2;
	if (split > size)
		split = size;
	/* Separate allocations, so ASan sees a read past either copy. */
	a = malloc(split ? split : 1);
	b = malloc(size > split ? size - split : 1);
	FUZZ_ASSERT(a && b);
	memcpy(a, data, split);
	memcpy(b, data + split, size - split);
	env_check(&e[0], a, split);
	env_check(&e[1], b, size - split);
	if (e[0].hdr || e[1].hdr) {
		int pick = env_pick(&e[0], &e[1]);

		FUZZ_ASSERT(pick == 0 || pick == 1);
		FUZZ_ASSERT(e[pick].hdr);
	}
	/* A name to look up: the first bytes of the second copy. */
	n = size - split < sizeof(name) - 1 ? size - split : sizeof(name) - 1;
	memcpy(name, b, n);
	name[n] = 0;
	lookups(&e[0], a, split, name);
	lookups(&e[1], b, size - split, name);
	free(a);
	free(b);
	return 0;
}
