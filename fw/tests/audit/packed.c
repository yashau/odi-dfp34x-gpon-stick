/* Must pass the audit even built with -O2 -fexpensive-optimizations: unaligned
 * accesses that a stock GCC turns into lwl/lwr/swl/swr. */
#include <stdio.h>
#include <string.h>

struct __attribute__((packed)) rec {
	char tag;
	unsigned int value;
	unsigned short port;
};

__attribute__((noinline)) unsigned int get(const struct rec *r)
{
	return r->value;
}

__attribute__((noinline)) void set(struct rec *r, unsigned int v)
{
	r->value = v;
	r->port = (unsigned short)v;
}

/* Byte loads that the load-merging pass combines into one word load. */
__attribute__((noinline)) unsigned int be32(const unsigned char *b)
{
	return (unsigned int)b[0] << 24 | (unsigned int)b[1] << 16 | (unsigned int)b[2] << 8 | b[3];
}

int main(int argc, char **argv)
{
	unsigned char buf[16];
	struct rec r;

	(void)argv;
	memset(buf, argc, sizeof buf);
	set(&r, be32(buf + argc));
	printf("%u\n", get(&r));
	return 0;
}
