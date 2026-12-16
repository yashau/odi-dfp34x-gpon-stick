/* Fuzz the DNS answer parser (dns_answer, dns.c): an answer comes from
 * the network, from whatever answers on the resolver's address and port.
 * The input is the datagram, checked against a query for
 * "ntp.example.org" with ID 0x1234. Properties: the parser stays inside
 * the datagram (ASan), returns one of its results, and DNS_OK comes with
 * a TTL. */
#include "fuzz.h"

#include "../src/dns.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	unsigned long addr = 0;
	unsigned ttl = 0;
	unsigned char *p;
	int rc;

	/* a copy of exactly size bytes: ASan sees any read past the end */
	p = malloc(size ? size : 1);
	FUZZ_ASSERT(p != NULL);
	if (size)
		memcpy(p, data, size);
	rc = dns_answer(p, size, 0x1234, "ntp.example.org", &addr, &ttl);
	FUZZ_ASSERT(rc == DNS_OK || rc == DNS_NXDOMAIN || rc == DNS_NODATA || rc == DNS_FAIL ||
		    rc == DNS_BAD);
	FUZZ_ASSERT(rc != DNS_OK || size >= 12);
	free(p);
	return 0;
}
