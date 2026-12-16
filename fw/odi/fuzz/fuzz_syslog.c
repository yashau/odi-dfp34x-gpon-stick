/* Fuzz the log line parsers (log.c): log_parse_local() takes every
 * datagram any local program sends to /dev/log, log_parse_kmsg() every
 * /proc/kmsg line. The first byte picks the parser; the rest is the
 * line. Properties: every field of the record is NUL-terminated inside
 * its buffer, the priority is a valid one, and the record formats in each
 * output form (RFC 5424, RFC 3164, the local `odi log` line) inside the
 * datagram bound. */
#include "fuzz.h"

#include "../src/log.h"

static void bounded(const char *s, size_t cap)
{
	FUZZ_ASSERT(memchr(s, 0, cap) != NULL);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static char line[LOG_LINE_MAX + 1];
	static char out[LOG_LINE_MAX + 1];
	struct lrec r;
	long long kts = -1;
	size_t n;

	if (size < 1)
		return 0;
	memset(&r, 0, sizeof(r));
	if (data[0] & 1) {
		/* a kmsg line is a C string of at most one read */
		n = size - 1 < LOG_LINE_MAX ? size - 1 : LOG_LINE_MAX;
		memcpy(line, data + 1, n);
		line[n] = 0;
		log_parse_kmsg(line, &r, &kts);
		FUZZ_ASSERT(kts >= -1);
	} else {
		log_parse_local((const char *)data + 1, size - 1, &r);
	}
	FUZZ_ASSERT(r.pri >= 0 && r.pri < 24 * 8);
	bounded(r.app, sizeof(r.app));
	bounded(r.procid, sizeof(r.procid));
	bounded(r.msgid, sizeof(r.msgid));
	bounded(r.sd, sizeof(r.sd));
	bounded(r.msg, sizeof(r.msg));

	n = log_fmt5424(&r, "stick1", out, sizeof(out));
	FUZZ_ASSERT(n < sizeof(out) && strlen(out) == n);
	n = log_fmt3164(&r, "stick1", out, sizeof(out));
	FUZZ_ASSERT(n < sizeof(out) && strlen(out) == n);
	n = log_fmt_local(&r, out, sizeof(out));
	FUZZ_ASSERT(n < sizeof(out) && strlen(out) == n);
	return 0;
}
