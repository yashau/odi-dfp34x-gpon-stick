/* Fuzz the SNTP reply parser (sntp_parse, sntp.c): a reply comes from the
 * network. The first 8 bytes are the transmit timestamp we sent, the rest
 * the reply. Properties: the parser stays inside the reply (ASan),
 * returns one of its results, an accepted reply echoes our timestamp and
 * has a stratum of 1..15, and a kiss-o'-death code is NUL-terminated. */
#include "fuzz.h"

#include "../src/sntp.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct sntp_reply r;
	unsigned char orig[8], *p;
	size_t n;
	int rc;

	if (size < 8)
		return 0;
	memcpy(orig, data, 8);
	n = size - 8;
	p = malloc(n ? n : 1);
	FUZZ_ASSERT(p != NULL);
	if (n)
		memcpy(p, data + 8, n);
	memset(&r, 0, sizeof(r));
	rc = sntp_parse(p, n, orig, &r);
	FUZZ_ASSERT(rc >= SNTP_OK && rc <= SNTP_DIST);
	FUZZ_ASSERT(sntp_strerr(rc) != NULL);
	if (rc == SNTP_OK) {
		FUZZ_ASSERT(n >= NTP_PACKET && !memcmp(p + 24, orig, 8));
		FUZZ_ASSERT(r.stratum >= 1 && r.stratum <= 15);
	}
	FUZZ_ASSERT(memchr(r.kiss, 0, sizeof(r.kiss)) != NULL);
	free(p);
	return 0;
}
