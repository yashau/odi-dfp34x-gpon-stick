/* Unit tests for logging (ring, formats, parsers), DNS, SNTP and the
 * clock. Fixtures for the formats are written out in full here; the
 * same lines were checked against a real RFC 5424 parser (see the PR). */
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "../src/backup.h"
#include "../src/clock.h"
#include "../src/dns.h"
#include "../src/log.h"
#include "../src/md5.h"
#include "../src/safe.h"
#include "../src/sntp.h"
#include "../src/util.h"
#include "check.h"
#include "fake_hw.h"

static unsigned long long rnd = 0x9e3779b97f4a7c15ULL;

static int num(const char *s)
{
	return (int)str_num(s, INT_MIN, INT_MAX);
}

static unsigned rnd32(void)
{
	rnd ^= rnd << 13;
	rnd ^= rnd >> 7;
	rnd ^= rnd << 17;
	return (unsigned)(rnd >> 16);
}

static void tmpdir(char *dir, size_t cap, const char *name)
{
	const char *t = getenv("TMPDIR");

	snprintf(dir, cap, "%s/%s-XXXXXX", t ? t : ".", name);
	if (!mkdtemp(dir))
		dir[0] = 0;
}

static int rm_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)st;
	(void)flag;
	(void)ftw;
	return remove(path);
}

static void rmtree(const char *dir)
{
	nftw(dir, rm_one, 16, FTW_DEPTH | FTW_PHYS);
}

/* ---- the ring ---- */

static void rec(struct lrec *r, int n, int pad)
{
	memset(r, 0, sizeof(*r));
	r->pri = LF_DAEMON << 3 | LS_INFO;
	r->tq = LT_SYNCED;
	r->real_us = 1765879200000000LL + n;
	r->mono_ms = (unsigned)n;
	strcpy(r->app, "odi");
	snprintf(r->procid, sizeof(r->procid), "%d", n);
	snprintf(r->msg, sizeof(r->msg), "line %d %.*s", n, pad,
		 "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
}

static void test_ring(void)
{
	static unsigned char mem[32 + 4096];
	struct ring r;
	struct lrec a, b;
	uint32_t pos;
	int n, k, lost, prev, count;

	CHECK(ring_attach(&r, mem, 1000, 1) < 0); /* not a power of two */
	CHECK(ring_attach(&r, mem, 1024, 1) < 0); /* below RING_MIN */
	CHECK(ring_attach(&r, mem, 2048, 1) == 0);
	pos = ring_tail(&r);
	CHECK(ring_get(&r, &pos, &b, NULL) == 0);
	rec(&a, 7, 3);
	strcpy(a.msgid, "gpon");
	strcpy(a.sd, "[gpon@1187710599 state=\"O5\" prev=\"O4\"]");
	ring_put(&r, &a);
	CHECK(ring_get(&r, &pos, &b, NULL) == 1);
	CHECK(b.pri == a.pri && b.tq == a.tq && b.real_us == a.real_us && b.mono_ms == 7);
	CHECK_STR(b.app, "odi");
	CHECK_STR(b.procid, "7");
	CHECK_STR(b.msgid, "gpon");
	CHECK_STR(b.sd, a.sd);
	CHECK_STR(b.msg, "line 7 xxx");
	CHECK(ring_get(&r, &pos, &b, NULL) == 0);

	/* wraparound: the newest records, whole and in order */
	for (n = 8; n < 300; n++) {
		rec(&a, n, n % 40);
		ring_put(&r, &a);
	}
	CHECK(ring_head(&r) - ring_tail(&r) <= 2048);
	CHECK(ring_head(&r) > 2048);
	pos = ring_tail(&r);
	prev = -1;
	count = 0;
	while (ring_get(&r, &pos, &b, NULL)) {
		k = num(b.procid);
		CHECK(prev < 0 || k == prev + 1);
		CHECK(b.mono_ms == (unsigned)k);
		prev = k;
		count++;
	}
	CHECK(prev == 299);
	CHECK(count > 20);
	/* a reader that fell behind is moved up and told */
	pos = 0;
	lost = 0;
	CHECK(ring_get(&r, &pos, &b, &lost) == 1);
	CHECK(lost == 1);
	CHECK(num(b.procid) == 299 - count + 1);

	/* the byte counters wrap at 2^32 */
	ring_attach(&r, mem, 4096, 1);
	{
		const uint32_t w[2] = { 0xffffff00u, 0xffffff00u }; /* head, tail */

		memcpy(mem + 8, w, sizeof(w));
	}
	for (n = 0; n < 100; n++) {
		rec(&a, n, 20);
		ring_put(&r, &a);
	}
	CHECK(ring_head(&r) < 0x10000);
	prev = -1;
	pos = ring_tail(&r);
	while (ring_get(&r, &pos, &b, NULL)) {
		CHECK(prev < 0 || num(b.procid) == prev + 1);
		prev = num(b.procid);
	}
	CHECK(prev == 99);

	/* a damaged length: no crash, nothing returned past it */
	mem[32 + (ring_tail(&r) & 4095)] = 0xff;
	pos = ring_tail(&r);
	CHECK(ring_get(&r, &pos, &b, NULL) == 0);
	CHECK(pos == ring_head(&r));
	rec(&a, 1, 0);
	ring_put(&r, &a); /* a reader past the damage goes on */
	CHECK(ring_get(&r, &pos, &b, NULL) == 1 && num(b.procid) == 1);
	for (n = 0; n < 200; n++)
		ring_put(&r, &a); /* the writer evicts the damage */
	pos = ring_tail(&r);
	CHECK(ring_get(&r, &pos, &b, NULL) == 1);

	/* `odi log -n`: the last records as of a snapshot of the head, not
	 * what the writer adds while the reader reads (across the 2^32 wrap) */
	ring_attach(&r, mem, 4096, 1);
	{
		const uint32_t w[2] = { 0xffffffc0u, 0xffffffc0u }; /* head, tail */

		memcpy(mem + 8, w, sizeof(w));
	}
	for (n = 0; n < 5; n++) {
		rec(&a, n, 0);
		ring_put(&r, &a);
	}
	{
		uint32_t end = ring_head(&r);

		rec(&a, 5, 0);
		ring_put(&r, &a); /* written after the snapshot */
		pos = ring_last(&r, end, 1);
		CHECK(ring_get_until(&r, &pos, end, &b, NULL) == 1 && num(b.procid) == 4);
		CHECK(ring_get_until(&r, &pos, end, &b, NULL) == 0);
		pos = ring_last(&r, end, 3);
		for (count = 0; ring_get_until(&r, &pos, end, &b, NULL); count++)
			CHECK(num(b.procid) == 2 + count);
		CHECK(count == 3);
		pos = ring_last(&r, end, 50); /* fewer than asked: all of them */
		CHECK(pos == ring_tail(&r));
		pos = ring_last(&r, end, 0);
		CHECK(ring_get_until(&r, &pos, end, &b, NULL) == 0);
		CHECK(ring_get(&r, &pos, &b, NULL) == 1 && num(b.procid) == 5);
	}
}

static void test_ring_file(void)
{
	char dir[256], path[300];
	struct ring r, ro;
	struct lrec a, b;
	struct stat st;
	uint32_t pos;
	int fresh, n, last;

	tmpdir(dir, sizeof(dir), "odi-ring");
	CHECK(dir[0]);
	snprintf(path, sizeof(path), "%s/log", dir);
	CHECK(ring_open_ro(&ro, path) < 0);
	CHECK(ring_open(&r, path, 4096, &fresh) == 0);
	CHECK(fresh == 1);
	for (n = 0; n < 10; n++) {
		rec(&a, n, 0);
		ring_put(&r, &a);
	}
	ring_close(&r);
	/* the daemon restarted: the ring is kept */
	CHECK(ring_open(&r, path, 4096, &fresh) == 0);
	CHECK(fresh == 0);
	CHECK(ring_open_ro(&ro, path) == 0);
	pos = ring_tail(&ro);
	for (n = 0; ring_get(&ro, &pos, &b, NULL); n++)
		CHECK(num(b.procid) == n);
	CHECK(n == 10);
	rec(&a, 10, 0);
	ring_put(&r, &a); /* seen by the reader's mapping */
	CHECK(ring_get(&ro, &pos, &b, NULL) == 1 && num(b.procid) == 10);
	ring_close(&ro);
	ring_close(&r);
	/* a smaller ring keeps the newest records that fit */
	CHECK(ring_open(&r, path, 4096, &fresh) == 0);
	for (n = 11; n < 200; n++) {
		rec(&a, n, 30);
		ring_put(&r, &a);
	}
	ring_close(&r);
	CHECK(ring_open(&r, path, 2048, &fresh) == 0);
	CHECK(fresh == 0);
	CHECK(stat(path, &st) == 0 && st.st_size == 32 + 2048);
	pos = ring_tail(&r);
	last = -1;
	while (ring_get(&r, &pos, &b, NULL))
		last = num(b.procid);
	CHECK(last == 199);
	ring_close(&r);
	/* not a ring: re-made */
	CHECK(ring_open_ro(&ro, "/dev/null") < 0);
	{
		FILE *f = fopen(path, "w");

		if (f) {
			fputs("garbage", f);
			fclose(f);
		}
	}
	CHECK(ring_open_ro(&ro, path) < 0);
	CHECK(ring_open(&r, path, 2048, &fresh) == 0);
	CHECK(fresh == 1);
	pos = ring_tail(&r);
	CHECK(ring_get(&r, &pos, &b, NULL) == 0);
	ring_close(&r);
	/* a ring-sized file with a bad header: re-made, and the old file's
	 * descriptor is closed once (twice closed the new ring's, which
	 * reused its number) */
	CHECK(truncate(path, 32 + 2048) == 0);
	{
		int fd = open(path, O_WRONLY);

		CHECK(fd >= 0 && write(fd, "notaring", 8) == 8);
		if (fd >= 0)
			close(fd);
	}
	CHECK(ring_open(&r, path, 2048, &fresh) == 0);
	CHECK(fresh == 1);
	CHECK(fcntl(r.fd, F_GETFD) >= 0);
	ring_close(&r);
	rmtree(dir);
}

/* ---- formats: fixtures ---- */

static void ev(struct lrec *r, int tq)
{
	memset(r, 0, sizeof(*r));
	r->pri = LF_DAEMON << 3 | LS_NOTICE;
	r->tq = tq;
	r->real_us = tq ? 1765879200123456LL : 12345000LL;
	r->mono_ms = 12345;
	strcpy(r->app, "odi");
	strcpy(r->procid, "321");
	strcpy(r->msgid, "gpon");
	strcpy(r->sd, "[gpon@1187710599 state=\"O2\" prev=\"O5\"]");
	strcpy(r->msg, "PON state O5 operation -> O2 standby");
}

static void test_fmt(void)
{
	char out[LOG_LINE_MAX], small[40];
	struct lrec r;

	ev(&r, LT_SYNCED);
	log_fmt5424(&r, "stick1", out, sizeof(out));
	CHECK_STR(
	    out, "<29>1 2025-12-16T10:00:00.123456Z stick1 odi 321 gpon "
		 "[gpon@1187710599 state=\"O2\" prev=\"O5\"] PON state O5 operation -> O2 standby");
	log_fmt3164(&r, "stick1", out, sizeof(out));
	CHECK_STR(out, "<29>Dec 16 10:00:00 stick1 odi[321]: PON state O5 operation -> O2 standby "
		       "[gpon@1187710599 state=\"O2\" prev=\"O5\"]");
	log_fmt_local(&r, out, sizeof(out));
	CHECK_STR(out, "2025-12-16 10:00:00 daemon.notice odi[321]: [gpon@1187710599 state=\"O2\" "
		       "prev=\"O5\"] "
		       "PON state O5 operation -> O2 standby");

	/* before the first sync: nil timestamp, uptime */
	ev(&r, 0);
	log_fmt5424(&r, "stick1", out, sizeof(out));
	CHECK_STR(out, "<29>1 - stick1 odi 321 gpon [gpon@1187710599 state=\"O2\" prev=\"O5\"]"
		       "[timeQuality tzKnown=\"1\" isSynced=\"0\"][meta sysUpTime=\"1234\"] "
		       "PON state O5 operation -> O2 standby");
	log_fmt3164(&r, "stick1", out, sizeof(out));
	CHECK_STR(out, "<29>Jan  1 00:00:12 stick1 odi[321]: [12.345] PON state O5 operation -> "
		       "O2 standby [gpon@1187710599 state=\"O2\" prev=\"O5\"]");
	log_fmt_local(&r, out, sizeof(out));
	CHECK_STR(out,
		  "[   12.345] daemon.notice odi[321]: [gpon@1187710599 state=\"O2\" prev=\"O5\"] "
		  "PON state O5 operation -> O2 standby");
	/* restored from the fake-hwclock: an estimate, still unsynced */
	ev(&r, LT_RESTORED);
	log_fmt5424(&r, "stick1", out, sizeof(out));
	CHECK(!strncmp(out, "<29>1 - stick1 odi 321 gpon ", 28));
	log_fmt_local(&r, out, sizeof(out));
	CHECK_STR(
	    out, "~2025-12-16 10:00:00 [   12.345] daemon.notice odi[321]: "
		 "[gpon@1187710599 state=\"O2\" prev=\"O5\"] PON state O5 operation -> O2 standby");

	/* a kernel line: nil fields, no SD */
	memset(&r, 0, sizeof(r));
	r.pri = LF_KERN << 3 | LS_ERR;
	r.tq = LT_SYNCED;
	r.real_us = 1765879200000001LL;
	strcpy(r.app, "kernel");
	strcpy(r.msg, "eth0: link down");
	log_fmt5424(&r, "", out, sizeof(out));
	CHECK_STR(out, "<3>1 2025-12-16T10:00:00.000001Z - kernel - - - eth0: link down");
	log_fmt3164(&r, "odi", out, sizeof(out));
	CHECK_STR(out, "<3>Dec 16 10:00:00 odi kernel: eth0: link down");
	log_fmt_local(&r, out, sizeof(out));
	CHECK_STR(out, "2025-12-16 10:00:00 kern.err kernel: eth0: link down");

	/* header fields are PRINTUSASCII; MSG has no control characters */
	strcpy(r.app, "my app");
	strcpy(r.msg, "a\tb\nc");
	r.msgid[0] = 0;
	log_fmt5424(&r, "host name", out, sizeof(out));
	CHECK_STR(out, "<3>1 2025-12-16T10:00:00.000001Z host_name my_app - - - a b c");
	/* cut, never overrun */
	log_fmt5424(&r, "stick1", small, sizeof(small));
	CHECK(strlen(small) == sizeof(small) - 1);
	fmt_time(0, TF_BSD, small, sizeof(small));
	CHECK_STR(small, "Jan  1 00:00:00");
	fmt_time(4102444799LL, TF_ISO, small, sizeof(small));
	CHECK_STR(small, "2099-12-31T23:59:59");
	fmt_secs(-3, 1, small, sizeof(small));
	CHECK_STR(small, "-0.000003");
	fmt_secs(1000250, 1, small, sizeof(small));
	CHECK_STR(small, "+1.000250");
	fmt_secs(0, 0, small, sizeof(small));
	CHECK_STR(small, "0.000000");
	CHECK_STR(log_facility_name(3), "daemon");
	CHECK_STR(log_severity_name(4), "warning");
}

static void test_parse(void)
{
	struct lrec r;
	long long kts;
	char t[32], sd[64];
	int k;

	log_parse_kmsg("<3>[   12.345678] eth0: link down", &r, &kts);
	CHECK(r.pri == 3 && kts == 12345);
	CHECK_STR(r.app, "kernel");
	CHECK_STR(r.msg, "eth0: link down");
	log_parse_kmsg("<6>odi init: config", &r, &kts);
	CHECK(r.pri == (LF_DAEMON << 3 | LS_INFO) && kts == -1);
	CHECK_STR(r.app, "odi");
	CHECK_STR(r.msg, "odi init: config");
	log_parse_kmsg("<2>odi: trial guard: rebooting", &r, &kts);
	CHECK(r.pri == (LF_DAEMON << 3 | LS_CRIT));
	log_parse_kmsg("plain text", &r, &kts);
	CHECK(r.pri == LS_WARNING); /* the kernel's default level */
	CHECK_STR(r.msg, "plain text");
	for (k = 0; k < 8; k++) { /* printk level = severity */
		snprintf(t, sizeof(t), "<%d>[    1.5] x", k);
		log_parse_kmsg(t, &r, &kts);
		CHECK(r.pri == k && kts == 1500);
	}
	log_parse_kmsg("<14>from user space", &r, &kts);
	CHECK(r.pri == 14 && !r.app[0]);
	log_parse_kmsg("<99999>x", &r, &kts);
	CHECK(r.pri == LS_WARNING);
	CHECK_STR(r.msg, "<99999>x");
	log_parse_kmsg("<4>[ bad] x", &r, &kts);
	CHECK(kts == -1);
	CHECK_STR(r.msg, "[ bad] x");

	/* what syslog(3) sends */
	log_parse_local("<30>Dec 16 10:00:00 dropbear[123]: Exit (root)\n", 46, &r);
	CHECK(r.pri == 30);
	CHECK_STR(r.app, "dropbear");
	CHECK_STR(r.procid, "123");
	CHECK_STR(r.msg, "Exit (root)");
	log_parse_local("<13>tag: hello", 14, &r);
	CHECK_STR(r.app, "tag");
	CHECK_STR(r.msg, "hello");
	log_parse_local("no pri here", 11, &r);
	CHECK(r.pri == (LF_USER << 3 | LS_NOTICE) && !r.app[0]);
	CHECK_STR(r.msg, "no pri here");
	log_parse_local("<13>x[12: y", 11, &r); /* no closing bracket: all text */
	CHECK(!r.app[0]);
	/* RFC 5424, as odi_log() sends it */
	log_parse_local("<29>1 - - odi 77 ntp [ntp@1187710599 offset=\"+0.1\" x=\"a\\]b\"] synced",
			67, &r);
	CHECK(r.pri == 29);
	CHECK_STR(r.app, "odi");
	CHECK_STR(r.procid, "77");
	CHECK_STR(r.msgid, "ntp");
	CHECK_STR(r.sd, "[ntp@1187710599 offset=\"+0.1\" x=\"a\\]b\"]");
	CHECK_STR(r.msg, "synced");
	log_parse_local("<29>1 2025-12-16T10:00:00Z h app - - - \xef\xbb\xbfhi", 45, &r);
	CHECK_STR(r.app, "app");
	CHECK_STR(r.msg, "hi");
	log_parse_local("<29>1 broken", 12, &r);
	CHECK(!r.sd[0]);
	CHECK_STR(r.msg, "1 broken");
	log_parse_local("<29>1 - - a - - [unterminated", 29, &r);
	CHECK(!r.sd[0]);
	/* random bytes: no crash, always terminated */
	for (k = 0; k < 20000; k++) {
		char b[80] = "";
		size_t n = rnd32() % sizeof(b), i;

		for (i = 0; i < n; i++)
			b[i] = (char)(k & 1 ? "<>[]\"\\ 1-:x9"[rnd32() % 13] : (char)rnd32());
		log_parse_local(b, n, &r);
		CHECK(strlen(r.msg) <= LOG_MSG_MAX);
		b[n] = 0;
		b[sizeof(b) - 1] = 0;
		log_parse_kmsg(b, &r, &kts);
	}

	/* SD-IDs are name@1187710599; SD values are escaped */
	sd[0] = 0;
	log_sd(sd, sizeof(sd), "x", "k", "a\"b\\c]d", "n", "1", LOG_SD_END);
	CHECK_STR(sd, "[x@1187710599 k=\"a\\\"b\\\\c\\]d\" n=\"1\"]");
	log_sd(sd, sizeof(sd), "y", "long", "0123456789012345678901234567890123456789", LOG_SD_END);
	CHECK_STR(sd, "[x@1187710599 k=\"a\\\"b\\\\c\\]d\" n=\"1\"]"); /* did not fit: unchanged */
}

static struct lrec sunk;
static int nsunk;

/* the sink type is not const: the daemon's sink stamps the record */
/* cppcheck-suppress constParameterCallback */
static void test_sink(struct lrec *r)
{
	sunk = *r;
	nsunk++;
}

static void test_odi_log(void)
{
	char dir[256], path[300], b[LOG_LINE_MAX];
	struct sockaddr_un a;
	struct lrec r;
	char sd[64] = "";
	ssize_t n;
	int fd;

	/* in the daemon: the sink */
	odi_log_sink = test_sink;
	log_sd(sd, sizeof(sd), "gpon", "state", "O5", LOG_SD_END);
	odi_log(LS_NOTICE, "gpon", sd, "state %d", 5);
	CHECK(nsunk == 1);
	CHECK(sunk.pri == (LF_DAEMON << 3 | LS_NOTICE));
	CHECK_STR(sunk.msgid, "gpon");
	CHECK_STR(sunk.sd, "[gpon@1187710599 state=\"O5\"]");
	CHECK_STR(sunk.msg, "state 5");
	odi_log(LS_INFO, NULL, "[not sd", "x");
	CHECK(!sunk.sd[0]); /* malformed SD is dropped, the line kept */
	odi_log_sink = NULL;

	/* elsewhere: a datagram to /dev/log */
	tmpdir(dir, sizeof(dir), "odi-log");
	snprintf(path, sizeof(path), "%s/dev-log", dir);
	setenv("ODI_DEVLOG", path, 1);
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	CHECK(strlen(path) < sizeof(a.sun_path));
	memcpy(a.sun_path, path, strlen(path) < sizeof(a.sun_path) ? strlen(path) : 0);
	fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	CHECK(fd >= 0 && bind(fd, (struct sockaddr *)&a, sizeof(a)) == 0);
	odi_log(LS_WARNING, "ntp", sd, "no reply from %s", "x.example");
	n = fd >= 0 ? recv(fd, b, sizeof(b) - 1, MSG_DONTWAIT) : -1;
	CHECK(n > 0);
	if (n > 0) {
		b[n] = 0;
		log_parse_local(b, (size_t)n, &r);
		CHECK(r.pri == (LF_DAEMON << 3 | LS_WARNING));
		CHECK_STR(r.app, "odi");
		CHECK(num(r.procid) == (int)getpid());
		CHECK_STR(r.msgid, "ntp");
		CHECK_STR(r.sd, "[gpon@1187710599 state=\"O5\"]");
		CHECK_STR(r.msg, "no reply from x.example");
	}
	if (fd >= 0)
		close(fd);
	unsetenv("ODI_DEVLOG");
	unlink(path);
	odi_log(LS_INFO, NULL, NULL, "nobody listens"); /* no error */
	rmtree(dir);
}

void test_log(void)
{
	test_ring();
	test_ring_file();
	test_fmt();
	test_parse();
	test_odi_log();
}

/* ---- DNS ---- */

static size_t put_rr(unsigned char *b, size_t o, unsigned name_ptr, unsigned type,
		     unsigned long ttl, const unsigned char *rd, unsigned rdlen)
{
	b[o++] = (unsigned char)(0xc0 | name_ptr >> 8);
	b[o++] = (unsigned char)name_ptr;
	b[o++] = 0;
	b[o++] = (unsigned char)type;
	b[o++] = 0;
	b[o++] = 1;
	b[o++] = (unsigned char)(ttl >> 24);
	b[o++] = (unsigned char)(ttl >> 16);
	b[o++] = (unsigned char)(ttl >> 8);
	b[o++] = (unsigned char)ttl;
	b[o++] = (unsigned char)(rdlen >> 8);
	b[o++] = (unsigned char)rdlen;
	memcpy(b + o, rd, rdlen);
	return o + rdlen;
}

/* An answer to a query of q (n bytes): a CNAME to pool.example.net, then
 * its A record. */
static size_t answer(unsigned char *b, const unsigned char *q, size_t n, int rcode)
{
	static const unsigned char cname[] = "\x04pool\x07"
					     "example\x03net";
	static const unsigned char a[] = { 192, 0, 2, 7 };
	size_t o;

	memcpy(b, q, n);
	b[2] = 0x81;
	b[3] = (unsigned char)(0x80 | rcode);
	if (rcode)
		return n;
	b[7] = 2;
	o = put_rr(b, n, 12, 5, 600, cname, sizeof(cname));
	return put_rr(b, o, (unsigned)(n + 12), 1, 300, a, 4);
}

static void test_dns_wire(void)
{
	static const unsigned char want[] = "\x12\x34\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00"
					    "\x03ntp\x07"
					    "example\x03org\x00\x00\x01\x00\x01";
	unsigned char q[300], b[600];
	unsigned long a = 0;
	unsigned ttl = 0;
	int n, len, k;
	size_t m;

	n = dns_query(q, sizeof(q), 0x1234, "ntp.example.org");
	CHECK(n == (int)sizeof(want) - 1 && !memcmp(q, want, sizeof(want) - 1));
	CHECK(dns_query(q, sizeof(q), 1, "ntp.example.org.") == n); /* a trailing dot */
	CHECK(dns_query(q, sizeof(q), 1, "") < 0);
	CHECK(dns_query(q, sizeof(q), 1, "a..b") < 0);
	CHECK(dns_query(q, sizeof(q), 1,
			"x0123456789012345678901234567890123456789012345678901234567890123.org") < 0);
	CHECK(dns_query(q, 20, 1, "ntp.example.org") < 0);

	n = dns_query(q, sizeof(q), 0x1234, "ntp.example.org");
	m = answer(b, q, (size_t)n, 0);
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_OK);
	CHECK(a == 0xc0000207UL && ttl == 300);
	CHECK(dns_answer(b, m, 0x1234, "NTP.Example.ORG", &a, &ttl) == DNS_OK);
	CHECK(dns_answer(b, m, 0x1235, "ntp.example.org", &a, &ttl) == DNS_BAD); /* ID */
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.com", &a, &ttl) == DNS_BAD); /* question */
	b[2] = 0x01; /* not a reply */
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_BAD);
	b[2] = 0x83; /* truncated */
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_FAIL);
	b[2] = 0x81;
	b[n - 3] = 28; /* QTYPE AAAA: not our question */
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_BAD);
	b[n - 3] = 1;
	/* every truncation is rejected, none crashes */
	for (len = 0; len < (int)m; len++)
		CHECK(dns_answer(b, (size_t)len, 0x1234, "ntp.example.org", &a, &ttl) != DNS_OK);
	/* a compression loop */
	b[n + 0] = 0xc0;
	b[n + 1] = (unsigned char)n;
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_BAD);
	/* NXDOMAIN, SERVFAIL, no data */
	m = answer(b, q, (size_t)n, 3);
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_NXDOMAIN);
	m = answer(b, q, (size_t)n, 2);
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_FAIL);
	m = answer(b, q, (size_t)n, 0);
	b[7] = 1; /* only the CNAME: no address for the name */
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_NODATA);
	/* an A record for another name is not taken */
	{
		static const unsigned char ip[] = { 10, 0, 0, 1 };
		size_t o;

		memcpy(b, q, (size_t)n);
		b[2] = 0x81;
		b[3] = 0x80;
		b[7] = 1;
		o = (size_t)n;
		b[o++] = 1;
		b[o++] = 'x';
		b[o++] = 0xc0;
		b[o++] = 12;
		o -= 4;
		/* owner x.ntp.example.org */
		{
			/* type A, class IN, TTL 60, length 4 */
			static const unsigned char rr[10] = { 0, 1, 0, 1, 0, 0, 0, 0x3c, 0, 4 };

			memcpy(b + o + 4, rr, sizeof(rr));
		}
		memcpy(b + o + 14, ip, 4);
		CHECK(dns_answer(b, o + 18, 0x1234, "ntp.example.org", &a, &ttl) == DNS_NODATA);
	}
	/* a TTL with the top bit set counts as 0 (RFC 2181) */
	m = answer(b, q, (size_t)n, 0);
	b[n + 6] = 0x80; /* the CNAME's TTL */
	CHECK(dns_answer(b, m, 0x1234, "ntp.example.org", &a, &ttl) == DNS_OK && ttl == 0);
	/* mutations: never a crash, never an address outside the packet */
	for (k = 0; k < 30000; k++) {
		size_t i, len2;

		m = answer(b, q, (size_t)n, 0);
		for (i = 0; i < 1 + rnd32() % 4; i++)
			b[rnd32() % m] = (unsigned char)rnd32();
		len2 = k % 3 ? m : rnd32() % (m + 1);
		dns_answer(b, len2, 0x1234, "ntp.example.org", &a, &ttl);
	}
	CHECK(dns_answer(b, 11, 0x1234, "ntp.example.org", &a, &ttl) == DNS_BAD);
}

/* A fake resolver on 127.0.0.1: the next query, or -1. */
static int fake_query(int srv, unsigned char *q, struct sockaddr_in *from)
{
	struct pollfd p = { srv, POLLIN, 0 };
	socklen_t fl = sizeof(*from);

	if (poll(&p, 1, 2000) != 1)
		return -1;
	return (int)recvfrom(srv, q, 512, 0, (struct sockaddr *)from, &fl);
}

static void client_input(struct dnsc *d, long long now)
{
	struct pollfd pf[DNS_MAX_NAMES];
	int n = dns_pollfds(d, pf, DNS_MAX_NAMES), k;

	if (n && poll(pf, (nfds_t)n, 2000) > 0)
		for (k = 0; k < n; k++)
			if (pf[k].revents)
				dns_input(d, pf[k].fd, now);
}

static void test_dns_client(void)
{
	static struct dnsc d;
	unsigned char q[512], b[600];
	struct pollfd pf[4];
	struct sockaddr_in sa, from, me;
	socklen_t sl = sizeof(sa);
	unsigned long a = 0;
	const char *why = NULL;
	int srv = socket(AF_INET, SOCK_DGRAM, 0), n, ports[4], k, fd;
	size_t m;

	memset(&sa, 0, sizeof(sa));
	memset(&from, 0, sizeof(from));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(0x7f000001);
	CHECK(srv >= 0 && bind(srv, (struct sockaddr *)&sa, sizeof(sa)) == 0);
	if (srv < 0)
		return;
	CHECK(getsockname(srv, (struct sockaddr *)&sa, &sl) == 0);
	dns_init(&d);
	d.srv[0] = 0x7f000001;
	d.port[0] = ntohs(sa.sin_port);
	d.nsrv = 1;

	CHECK(dns_get(&d, "192.0.2.1", &a, 1000, &why) == 0 && a == 0xc0000201UL);
	CHECK(dns_get(&d, "bad_name", &a, 1000, &why) == -1);
	CHECK(dns_get(&d, "ntp.example.org", &a, 1000, &why) == 1);
	n = fake_query(srv, q, &from);
	CHECK(n > 12);
	if (n <= 12)
		return;
	ports[0] = ntohs(from.sin_port);
	/* a forged answer (wrong ID) is ignored */
	m = answer(b, q, (size_t)n, 0);
	b[1] ^= 1;
	sendto(srv, b, m, 0, (struct sockaddr *)&from, sizeof(from));
	client_input(&d, 1000);
	CHECK(dns_get(&d, "ntp.example.org", &a, 1000, &why) == 1);
	b[1] ^= 1;
	sendto(srv, b, m, 0, (struct sockaddr *)&from, sizeof(from));
	client_input(&d, 1000);
	CHECK(dns_get(&d, "ntp.example.org", &a, 1001, &why) == 0 && a == 0xc0000207UL);
	CHECK(d.e[0].next_ms == 1000 + 300 * 1000); /* the TTL, inside the clamp */
	CHECK(dns_pollfds(&d, pf, 4) == 0); /* socket closed */
	/* a send to it failed: asked again at the next lookup, any case */
	dns_expire(&d, "NTP.Example.org");
	CHECK(d.e[0].next_ms == 0);
	dns_expire(&d, "other.example.org");
	d.e[0].next_ms = 1000 + 300 * 1000;

	/* the refresh fails: the last good address stays */
	CHECK(dns_get(&d, "ntp.example.org", &a, 301000, &why) == 0 && a == 0xc0000207UL);
	n = fake_query(srv, q, &from); /* not answered */
	CHECK(n > 0);
	ports[1] = ntohs(from.sin_port);
	dns_tick(&d, 303000); /* timed out: the (only) resolver again */
	n = fake_query(srv, q, &from);
	CHECK(n > 0);
	ports[2] = ntohs(from.sin_port);
	dns_tick(&d, 305000); /* given up for 10 s */
	CHECK(dns_get(&d, "ntp.example.org", &a, 305001, &why) == 0 && a == 0xc0000207UL);
	CHECK_STR(why, "no answer");
	CHECK(dns_pollfds(&d, pf, 4) == 0);
	CHECK(d.e[0].next_ms == 315000);

	/* NXDOMAIN: no address */
	CHECK(dns_get(&d, "nx.example.org", &a, 400000, &why) == 1);
	n = fake_query(srv, q, &from);
	CHECK(n > 0);
	ports[3] = ntohs(from.sin_port);
	m = answer(b, q, (size_t)(n > 0 ? n : 0), 3);
	sendto(srv, b, m, 0, (struct sockaddr *)&from, sizeof(from));
	client_input(&d, 400000);
	CHECK(dns_get(&d, "nx.example.org", &a, 400001, &why) == -1); /* no second query */
	CHECK_STR(why, "no such name");
	CHECK(dns_pollfds(&d, pf, 4) == 0);
	/* each query from its own random port */
	CHECK(ports[0] != ports[1] && ports[1] != ports[2] && ports[2] != ports[3]);
	/* TTL clamped below */
	CHECK(dns_get(&d, "short.example.org", &a, 500000, &why) == 1);
	n = fake_query(srv, q, &from);
	m = answer(b, q, (size_t)(n > 0 ? n : 0), 0);
	b[n + 9] = 5; /* CNAME TTL 600 -> 5 */
	b[n + 8] = 0;
	sendto(srv, b, m, 0, (struct sockaddr *)&from, sizeof(from));
	client_input(&d, 500000);
	CHECK(dns_get(&d, "short.example.org", &a, 500001, &why) == 0);
	for (k = 0; k < DNS_MAX_NAMES; k++)
		if (!strcmp(d.e[k].name, "short.example.org"))
			CHECK(d.e[k].next_ms == 500000 + DNS_TTL_MIN * 1000);
	dns_close(&d);
	close(srv);
	/* no resolver at all: a failure, not a wait */
	dns_init(&d);
	CHECK(dns_get(&d, "ntp.example.org", &a, 1000, &why) == -1);
	CHECK(!strncmp(why, "no DNS resolver", 15));
	/* udp_open: connected, random port */
	fd = udp_open(0x7f000001, 9);
	sl = sizeof(me);
	CHECK(fd >= 0 && getsockname(fd, (struct sockaddr *)&me, &sl) == 0 &&
	      ntohs(me.sin_port) >= 1024);
	if (fd >= 0)
		close(fd);
}

void test_dns(void)
{
	test_dns_wire();
	test_dns_client();
}

/* ---- SNTP ---- */

static void put32(unsigned char *b, uint32_t v)
{
	b[0] = (unsigned char)(v >> 24);
	b[1] = (unsigned char)(v >> 16);
	b[2] = (unsigned char)(v >> 8);
	b[3] = (unsigned char)v;
}

static void reply(unsigned char *p, const unsigned char orig[8], long long t2, long long t3)
{
	uint32_t s, f;

	memset(p, 0, NTP_PACKET);
	p[0] = 4 << 3 | 4; /* LI 0, VN 4, mode 4 (server) */
	p[1] = 2;
	put32(p + 4, 0x00000800); /* root delay 1/32 s */
	put32(p + 8, 0x00000400); /* root dispersion */
	{
		static const unsigned char refid[4] = { 0xc0, 0x00, 0x02, 0x01 };

		memcpy(p + 12, refid, sizeof(refid));
	}
	memcpy(p + 24, orig, 8);
	us_to_ntp(t2, &s, &f);
	put32(p + 32, s);
	put32(p + 36, f);
	us_to_ntp(t3, &s, &f);
	put32(p + 40, s);
	put32(p + 44, f);
}

void test_sntp(void)
{
	static const long long times[] = { 0, 1765879200123456LL, 2085978495999999LL,
					   2085978496000000LL, 4102444800000000LL };
	unsigned char p[NTP_PACKET + 4], orig[8], q[NTP_PACKET];
	struct sntp_reply r;
	long long off, delay, t;
	uint32_t s, f;
	int k;

	for (k = 0; k < 5; k++) {
		us_to_ntp(times[k], &s, &f);
		t = ntp_to_us(s, f);
		CHECK(t <= times[k] && times[k] - t <= 1);
	}
	us_to_ntp(0, &s, &f);
	CHECK(s == 2208988800u && f == 0);
	CHECK(ntp_to_us(0, 0) == 2085978496000000LL); /* era 1 starts 2036-02-07 */
	CHECK(ntp_to_us(0xffffffffu, 0) == 2085978495000000LL);
	CHECK(ntp_to_us(2208988800u, 0x80000000u) == 500000);

	sntp_request(q, 0x01020304, 0x05060708);
	CHECK(q[0] == 0x23 && q[1] == 0);
	CHECK(!memcmp(q + 40, "\x01\x02\x03\x04\x05\x06\x07\x08", 8));
	memcpy(orig, q + 40, 8);

	reply(p, orig, 1765879200000000LL, 1765879200000100LL);
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_OK);
	CHECK(r.stratum == 2 && r.t2_us == 1765879200000000LL);
	CHECK(r.t3_us >= 1765879200000099LL && r.t3_us <= 1765879200000100LL);
	CHECK(sntp_parse(p, NTP_PACKET + 4, orig, &r) == SNTP_OK); /* extension bytes */
	CHECK(sntp_parse(p, NTP_PACKET - 1, orig, &r) == SNTP_SHORT);
	p[0] = 0x23;
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_MODE);
	p[0] = 0x04;
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_VERSION);
	p[0] = 0x1c; /* VN 3 is fine */
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_OK);
	p[0] = 0xe4;
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_UNSYNC);
	p[0] = 0x24;
	p[24] ^= 1;
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_ORIGIN);
	p[24] ^= 1;
	p[1] = 0;
	memcpy(p + 12, "RATE", 4);
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_KOD);
	CHECK_STR(r.kiss, "RATE");
	p[1] = 16;
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_STRATUM);
	p[1] = 2;
	memset(p + 40, 0, 8);
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_ZERO);
	reply(p, orig, 1, 2);
	put32(p + 8, 17u << 16); /* 17 s of dispersion */
	CHECK(sntp_parse(p, NTP_PACKET, orig, &r) == SNTP_DIST);
	CHECK_STR(sntp_strerr(SNTP_KOD), "kiss-o'-death");
	/* mutations: no crash; whatever is accepted echoes our timestamp */
	for (k = 0; k < 30000; k++) {
		int i;

		reply(p, orig, 1765879200000000LL, 1765879200000100LL);
		for (i = 0; i < 1 + (int)(rnd32() % 3); i++)
			p[rnd32() % NTP_PACKET] = (unsigned char)rnd32();
		if (sntp_parse(p, k % 5 ? NTP_PACKET : rnd32() % NTP_PACKET, orig, &r) == SNTP_OK)
			CHECK(!memcmp(p + 24, orig, 8) && p[1] && p[1] <= 15);
	}

	/* offset and delay */
	sntp_offset(0, 1000500, 1000600, 1100, &off, &delay);
	CHECK(off == 1000000 && delay == 1000);
	sntp_offset(2000000, 1000000, 1000010, 2000110, &off, &delay);
	CHECK(off == -1000050 && delay == 100);
	/* a 1970 clock against 2025: no overflow */
	sntp_offset(100000000LL, 1765879200000000LL, 1765879200000040LL, 100000100LL, &off, &delay);
	CHECK(off == 1765879100000000LL - 30 && delay == 60);

	CHECK(sntp_action(1, 5, 128000) == SA_STEP); /* the first sync always steps */
	CHECK(sntp_action(0, 128000, 128000) == SA_SLEW);
	CHECK(sntp_action(0, -128000, 128000) == SA_SLEW);
	CHECK(sntp_action(0, 128001, 128000) == SA_STEP);
	CHECK(sntp_action(0, -128001, 128000) == SA_STEP);
	CHECK(sntp_retry_ms(1, 1800000, 0) == 16000);
	CHECK(sntp_retry_ms(3, 1800000, 0) == 64000);
	CHECK(sntp_retry_ms(9, 1800000, 0) == 300000); /* unsynced: 5 min at most */
	CHECK(sntp_retry_ms(9, 1800000, 1) == 1800000);
	CHECK(sntp_retry_ms(40, 60000, 1) == 60000);
}

/* ---- the clock ---- */

static void write_file(const char *path, const char *s)
{
	FILE *f = fopen(path, "w");

	if (f) {
		fputs(s, f);
		fclose(f);
	}
}

void test_clock(void)
{
	const struct hw *h = fake_hw();
	FILE *o = fopen("/dev/null", "w");
	char dir[256], cfgdir[300], b[64];
	struct tstate t;
	long long now, v;

	CHECK(o != NULL);
	if (!o)
		return;
	/* the rate limit */
	CHECK(!clock_should_save(TS_UNSYNCED, 1765879200, -1, 1));
	CHECK(!clock_should_save(TS_UNSYNCED, 1765879200, -1, 0));
	CHECK(clock_should_save(TS_SYNCED, 1765879200, -1, 1));
	CHECK(!clock_should_save(TS_SYNCED, 1765879200, 1765879200 - 86399, 1));
	CHECK(clock_should_save(TS_SYNCED, 1765879200, 1765879200 - 86400, 1));
	CHECK(clock_should_save(TS_RESTORED, 1765879200, 1765879200 - 86400, 1));
	CHECK(!clock_should_save(TS_RESTORED, 1765879200, 1765879200 - 3600, 1));
	CHECK(clock_should_save(TS_SYNCED, 1765879200, 1765879200 + 3600, 1)); /* file ahead */
	CHECK(!clock_should_save(TS_RESTORED, 1765879200, 1765879200 + 3600, 1));
	CHECK(clock_should_save(TS_RESTORED, 1765879200, 1765879200 - 5, 0)); /* a reboot */
	CHECK(!clock_should_save(TS_SYNCED, 1765879200, 1765879200, 0)); /* the same value */
	CHECK(!clock_should_save(TS_SYNCED, 100, -1, 0)); /* 1970 is never saved */

	tmpdir(dir, sizeof(dir), "odi-clock");
	snprintf(cfgdir, sizeof(cfgdir), "%s/cfg", dir);
	mkdir(cfgdir, 0700);
	setenv("ODI_RUN_DIR", dir, 1);
	setenv("ODI_CONFIG_DIR", cfgdir, 1);
	odi_path_reset();
	fake_reset();

	/* nothing saved: unsynced, no save */
	CHECK(clock_restore(h, o) == 0 && fake.steps == 0);
	tstate_load(&t);
	CHECK(t.st == TS_UNSYNCED);
	CHECK(clock_save(h, 0) == 0 && clock_saved() < 0);
	/* a saved time ahead: stepped there, restored */
	now = h->clock_now(h->ctx) / 1000000;
	snprintf(b, sizeof(b), "%lld\n", now + 100000);
	write_file(odi_path(P_CLOCK), b);
	CHECK(clock_saved() == now + 100000);
	CHECK(clock_restore(h, o) == 0 && fake.steps == 1);
	v = h->clock_now(h->ctx) / 1000000;
	CHECK(v >= now + 100000 && v <= now + 100002);
	tstate_load(&t);
	CHECK(t.st == TS_RESTORED && t.restored == now + 100000);
	/* the daily save: not within a day of the file, then once */
	CHECK(clock_save(h, 1) == 0);
	fake.clock_off += 86400LL * 1000000;
	CHECK(clock_save(h, 1) == 1);
	CHECK(clock_saved() >= now + 100000 + 86400);
	CHECK(clock_save(h, 1) == 0);
	/* a reboot saves whatever moved */
	fake.clock_off += 5000000;
	CHECK(clock_save(h, 0) == 1);
	CHECK(clock_save(h, 0) == 0 || clock_saved() == h->clock_now(h->ctx) / 1000000);
	/* every reboot odi does saves first */
	fake.clock_off += 5000000;
	CHECK(sys_reboot(h) == 0 && fake.reboots == 1);
	CHECK(clock_saved() == h->clock_now(h->ctx) / 1000000);
	/* a saved time behind the clock: kept, still restored */
	fake.steps = 0;
	snprintf(b, sizeof(b), "%lld\n", now - 1000);
	write_file(odi_path(P_CLOCK), b);
	CHECK(clock_restore(h, o) == 0 && fake.steps == 0);
	tstate_load(&t);
	CHECK(t.st == TS_RESTORED);
	/* nonsense in the file */
	write_file(odi_path(P_CLOCK), "12345\n");
	CHECK(clock_saved() < 0);
	write_file(odi_path(P_CLOCK), "1765879200x\n");
	CHECK(clock_saved() < 0);
	CHECK(clock_restore(h, o) == 0 && fake.steps == 0);
	tstate_load(&t);
	CHECK(t.st == TS_UNSYNCED);
	/* the state file round trip */
	memset(&t, 0, sizeof(t));
	t.st = TS_SYNCED;
	strcpy(t.server, "time.example:123");
	strcpy(t.addr, "192.0.2.1");
	t.offset_us = -1234;
	t.stepped = 1;
	t.sync_real = 1765879200;
	t.fails = 2;
	strcpy(t.err, "no reply");
	CHECK(tstate_save(&t) == 0);
	memset(&t, 0, sizeof(t));
	tstate_load(&t);
	CHECK(t.st == TS_SYNCED && t.offset_us == -1234 && t.stepped && t.fails == 2 &&
	      t.sync_real == 1765879200);
	CHECK_STR(t.server, "time.example:123");
	CHECK_STR(t.err, "no reply");
	fake_reset();
	unsetenv("ODI_CONFIG_DIR");
	unsetenv("ODI_RUN_DIR");
	odi_path_reset();
	rmtree(dir);
	fclose(o);
}

/* Boot-loop safe mode: the counter, the threshold, what clears it, and
 * the [log]/[snmp] tables taken over from odi.toml. */
void test_safe(void)
{
	static struct cfg st, c;
	FILE *o = fopen("/dev/null", "w");
	char dir[256], cfgdir[300], why[128], e[128];
	int k;

	tmpdir(dir, sizeof(dir), "odi-safe");
	snprintf(cfgdir, sizeof(cfgdir), "%s/cfg", dir);
	mkdir(cfgdir, 0700);
	setenv("ODI_RUN_DIR", dir, 1);
	setenv("ODI_CONFIG_DIR", cfgdir, 1);
	odi_path_reset();

	CHECK(safe_boots() == 0 && !safe_active(NULL, 0));
	for (k = 0; k < SAFE_AFTER; k++) /* boots 1..3 run normally */
		CHECK(safe_boot(o, why, sizeof(why)) == 0 && safe_boots() == k + 1);
	CHECK(safe_boot(o, why, sizeof(why)) == 1 && safe_boots() == SAFE_AFTER + 1);
	CHECK(strstr(why, "3 boots in a row") != NULL);
	/* a healthy boot clears the count, but not in safe mode */
	CHECK(safe_mark(why) == 0 && safe_active(e, sizeof(e)) && !strcmp(e, why));
	CHECK(safe_healthy() == 0 && safe_boots() == SAFE_AFTER + 1);
	unlink(odi_path(P_SAFE));
	CHECK(safe_healthy() == 1 && safe_boots() == 0);
	CHECK(safe_healthy() == 0); /* nothing to do: no write */
	CHECK(safe_boot(o, why, sizeof(why)) == 0 && safe_off() == 0 && safe_boots() == 0);
	/* a damaged count file is read as a number or 0, never negative */
	CHECK(atomic_write(odi_path(P_BOOTS), "junk\n", 5) == 0 && safe_boots() == 0);
	CHECK(atomic_write(odi_path(P_BOOTS), "-7\n", 3) == 0 && safe_boots() == 0);

	/* the threshold: system.safe_mode.boots in odi.toml; 0 = never; a file
	 * that does not parse, or a bad value, means the default 3 */
	{
		static const struct {
			const char *toml;
			int after; /* boots before safe mode; 0 never */
		} tc[] = {
			{ NULL, 3 },
			{ "[system.safe_mode]\nboots = 0\n", 0 },
			{ "[system.safe_mode]\nboots = 1\n", 1 },
			{ "[system.safe_mode]\nboots = 3\n", 3 },
			{ "[system.safe_mode]\nboots = 5\n", 5 },
			{ "[system.safe_mode]\nboots = 21\n", 3 }, /* out of range */
			{ "[system.safe_mode]\nboots = -1\n", 3 },
			{ "[system.safe_mode]\nboots = \"two\"\n", 3 }, /* wrong type */
			{ "[system.safe_mode]\nboots = 0\n[[[broken\n", 3 }, /* does not parse */
			{ "[identity]\ngpon_sn = \"ABCD12345678\"\n", 3 }, /* not set */
		};
		unsigned t;

		for (t = 0; t < sizeof(tc) / sizeof(tc[0]); t++) {
			int b, got = -1;

			unlink(odi_path(P_STARTUP));
			if (tc[t].toml)
				atomic_write(odi_path(P_STARTUP), tc[t].toml, strlen(tc[t].toml));
			safe_off();
			for (b = 1; b <= 12 && got < 0; b++)
				if (safe_boot(o, why, sizeof(why)))
					got = b - 1; /* unhealthy boots before this one */
			if (got < 0)
				got = 0;
			CHECK(got == tc[t].after);
			if (got != tc[t].after)
				fprintf(stderr, "  case %u: safe mode after %d boots, want %d\n", t,
					got, tc[t].after);
			CHECK(safe_boots() >= (tc[t].after ? tc[t].after + 1 : 12)); /* still counted */
			CHECK(safe_threshold() == tc[t].after);
		}
		unlink(odi_path(P_STARTUP));
		safe_off();
	}

	/* only [log] and [snmp] come from odi.toml, and only when valid */
	{
		static const char t[] = "[management]\naddress = \"10.9.9.9/24\"\n"
					"[log]\ntargets = [\"192.0.2.7\"]\nformat = \"rfc3164\"\n"
					"[snmp]\nenable = true\ncommunity = \"c0mm\"\n"
					"trap_receivers = [\"192.0.2.8\"]\n";

		cfg_init(&st);
		CHECK(cfg_load_text(&st, t, strlen(t), "t", NULL, e, sizeof(e)) == 0);
	}
	safe_config(&c, &st, o);
	CHECK_STR(cfg_str(&c, K("management.address")),
		  cfg_str(cfg_defaults(), K("management.address")));
	CHECK(cfg_list_n(&c, K("log.targets")) == 1);
	CHECK_STR(cfg_list_item(&c, K("log.targets"), 0), "192.0.2.7");
	CHECK_STR(cfg_str(&c, K("log.format")), "rfc3164");
	CHECK(cfg_int(&c, K("snmp.enable")) == 1);
	CHECK_STR(cfg_str(&c, K("snmp.community")), "c0mm");
	CHECK_STR(cfg_list_item(&c, K("snmp.trap_receivers"), 0), "192.0.2.8");
	CHECK(cfg_validate(&c, e, sizeof(e)) == 0);
	/* no startup config: plain defaults */
	safe_config(&c, NULL, o);
	CHECK(cfg_list_n(&c, K("log.targets")) == 0 && cfg_int(&c, K("snmp.enable")) == 0);

	unsetenv("ODI_CONFIG_DIR");
	unsetenv("ODI_RUN_DIR");
	odi_path_reset();
	rmtree(dir);
	fclose(o);
}

/* The backup archive: a round trip, then every kind of damage. */
static int bk_from(const char *a, size_t n, const char *stage, struct bk_info *i, char *e, size_t cap)
{
	char *copy = malloc(n ? n : 1); /* fmemopen takes a non-const buffer */
	FILE *f;
	int r;

	if (!copy)
		return -2;
	memcpy(copy, a, n);
	if (!(f = fmemopen(copy, n, "rb"))) {
		free(copy);
		return -2;
	}
	r = bk_read(f, stage, i, e, cap);
	fclose(f);
	free(copy);
	return r;
}

static void bk_damage(const char *a, size_t n, const char *from, const char *to, const char *want,
		      const char *stage)
{
	static char b[8192];
	struct bk_info i;
	char e[256] = "";
	const char *p = memmem(a, n, from, strlen(from));
	size_t j, k, m, fl = strlen(from), tl = strlen(to);

	CHECK(p != NULL);
	if (!p)
		return;
	k = (size_t)(p - a);
	m = 0;
	memcpy(b, a, k);
	m += k;
	for (j = 0; j < tl; j++) /* the text only, no NUL: b is an archive, not a string */
		b[m++] = to[j];
	memcpy(b + m, p + fl, n - k - fl);
	m += n - k - fl;
	CHECK(bk_from(b, m, stage, &i, e, sizeof(e)) == -1 && strstr(e, want));
	if (!strstr(e, want))
		fprintf(stderr, "  damage %s -> %s: %s\n", from, to, e);
}

void test_backup(void)
{
	static char a[8192], b[8192];
	struct bk_info info = { 0 };
	char dir[256], cfgdir[300], stage[320], sp[400], e[256];
	FILE *f;
	size_t n, k;
	int it;

	tmpdir(dir, sizeof(dir), "odi-backup");
	snprintf(cfgdir, sizeof(cfgdir), "%s/cfg", dir);
	snprintf(stage, sizeof(stage), "%s/stage", dir);
	mkdir(cfgdir, 0700);
	setenv("ODI_RUN_DIR", dir, 1);
	setenv("ODI_CONFIG_DIR", cfgdir, 1);
	odi_path_reset();
	CHECK(atomic_write(odi_path(P_STARTUP), "[identity]\ngpon_sn = \"ABCD12345678\"\n", 36) == 0);
	CHECK(atomic_write(odi_path(P_HOSTKEY), "KEY\n\0bin", 8) == 0);
	CHECK(atomic_write(odi_path(P_XML_HS), "<Config>\n</Config>", 18) == 0);

	f = fmemopen(a, sizeof(a), "wb");
	CHECK(f != NULL);
	if (!f)
		return;
	CHECK(bk_write(f, "2026-12-16T10:00:00Z odi test", e, sizeof(e)) == 0);
	n = (size_t)ftell(f);
	fclose(f);
	CHECK(!strncmp(a, "odi-backup 1\ncreated 2026-12-16T10:00:00Z odi test\nfile odi.toml 36 ",
		       66));
	CHECK(memmem(a, n, "file lastgood.xml", 17) == NULL); /* not there: not in it */
	CHECK(bk_from(a, n, stage, &info, e, sizeof(e)) == 0);
	CHECK(info.have[BKF_TOML] && info.have[BKF_HOSTKEY] && info.have[BKF_XML_HS] &&
	      !info.have[BKF_XML_CS]);
	CHECK_STR(info.created, "2026-12-16T10:00:00Z odi test");
	bk_stage_path(stage, BKF_HOSTKEY, sp, sizeof(sp));
	{
		char k8[16];
		FILE *g = fopen(sp, "rb");

		CHECK(g && fread(k8, 1, sizeof(k8), g) == 8 && !memcmp(k8, "KEY\n\0bin", 8));
		if (g)
			fclose(g);
	}

	bk_damage(a, n, "odi-backup 1", "odi-backup 2", "format 2", stage);
	bk_damage(a, n, "odi-backup 1", "tar", "not an odi backup", stage);
	bk_damage(a, n, "created ", "made ", "no created line", stage);
	bk_damage(a, n, "ABCD1234", "ABCD1235", "odi.toml checksum", stage);
	bk_damage(a, n, "file lastgood_hs.xml", "file passwd", "unknown file passwd", stage);
	bk_damage(a, n, "file odi.toml 36", "file odi.toml 3600000", "larger than 128 KiB", stage);
	bk_damage(a, n, "file odi.toml 36", "file odi.toml 3x", "bad line", stage);
	bk_damage(a, n, "\nend ", "\nend 0", "checksum", stage);
	bk_damage(a, n, "</Config>", "</Config>\n", "bad line", stage);
	/* the whole-archive checksum catches a consistent edit of one file */
	{
		struct md5 m;
		char hex[33], *p;
		size_t off;

		memcpy(b, a, n);
		p = memmem(b, n, "ABCD12345678", 12);
		off = (size_t)(p - b);
		b[off + 11] = '9';
		md5_init(&m);
		md5_update(&m, "[identity]\ngpon_sn = \"ABCD12345679\"\n", 36);
		md5_hex(&m, hex);
		p = memmem(b, n, "file odi.toml 36 ", 17);
		memcpy(p + 17, hex, 32);
		CHECK(bk_from(b, n, stage, &info, e, sizeof(e)) == -1 &&
		      strstr(e, "damaged backup: checksum"));
	}
	/* cut short anywhere, data after the end, a duplicate, no odi.toml */
	for (k = 0; k < n; k += 7)
		CHECK(bk_from(a, k, stage, &info, e, sizeof(e)) == -1);
	memcpy(b, a, n);
	b[n] = 'x';
	CHECK(bk_from(b, n + 1, stage, &info, e, sizeof(e)) == -1 && strstr(e, "after the end"));
	unlink(odi_path(P_STARTUP));
	f = fmemopen(b, sizeof(b), "wb");
	CHECK(f != NULL);
	if (!f)
		return;
	CHECK(bk_write(f, "x", e, sizeof(e)) == 0);
	k = (size_t)ftell(f);
	fclose(f);
	CHECK(bk_from(b, k, stage, &info, e, sizeof(e)) == -1 && strstr(e, "no odi.toml"));
	/* random damage: never accepted unless the bytes are unchanged, never a crash */
	for (it = 0; it < 20000; it++) {
		int j, nm = 1 + (int)(rnd32() % 3), changed = 0;

		memcpy(b, a, n);
		for (j = 0; j < nm; j++) {
			size_t at = rnd32() % n;
			char c = (char)(rnd32() & 0xff);

			changed |= b[at] != c;
			b[at] = c;
		}
		/* a damaged archive must not be accepted */
		CHECK(!(changed && bk_from(b, n, stage, &info, e, sizeof(e)) == 0 && memcmp(a, b, n)));
	}
	unsetenv("ODI_CONFIG_DIR");
	unsetenv("ODI_RUN_DIR");
	odi_path_reset();
	rmtree(dir);
}
