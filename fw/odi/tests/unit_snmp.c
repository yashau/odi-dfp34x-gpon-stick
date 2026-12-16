/* SNMP codec, MIB, event detector and host link drop tests; included
 * by unit.c (shares its CHECK macros and counters). */
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "../src/ctl.h"
#include "../src/dns.h"
#include "../src/events.h"
#include "../src/log.h"
#include "../src/snmp_agent.h"
#include "../src/snmp_ber.h"
#include "../src/snmp_mib.h"

/* Captured from net-snmp 5.9.4 (tests/snmp/Dockerfile) with -d:
 *   snmpget -v2c -c public 1.3.6.1.2.1.1.5.0 1.3.6.1.4.1.1187710599.1.1.1.0 */
static const uint8_t fx_get[] = {
	0x30, 0x3D, 0x02, 0x01, 0x01, 0x04, 0x06, 0x70, 0x75, 0x62, 0x6C, 0x69, 0x63,
	0xA0, 0x30, 0x02, 0x04, 0x2D, 0xD7, 0x47, 0xAE, 0x02, 0x01, 0x00, 0x02, 0x01,
	0x00, 0x30, 0x22, 0x30, 0x0C, 0x06, 0x08, 0x2B, 0x06, 0x01, 0x02, 0x01, 0x01,
	0x05, 0x00, 0x05, 0x00, 0x30, 0x12, 0x06, 0x0E, 0x2B, 0x06, 0x01, 0x04, 0x01,
	0x84, 0xB6, 0xAC, 0x8D, 0x07, 0x01, 0x01, 0x01, 0x00, 0x05, 0x00,
};
/*   snmpbulkget -v2c -c public -Cn1 -Cr3 1.3.6.1.2.1.1.3 1.3.6.1.4.1.1187710599.1.2 */
static const uint8_t fx_bulk[] = {
	0x30, 0x3A, 0x02, 0x01, 0x01, 0x04, 0x06, 0x70, 0x75, 0x62, 0x6C, 0x69, 0x63, 0xA5, 0x2D,
	0x02, 0x04, 0x6A, 0x48, 0x6C, 0x86, 0x02, 0x01, 0x01, 0x02, 0x01, 0x03, 0x30, 0x1F, 0x30,
	0x0B, 0x06, 0x07, 0x2B, 0x06, 0x01, 0x02, 0x01, 0x01, 0x03, 0x05, 0x00, 0x30, 0x10, 0x06,
	0x0C, 0x2B, 0x06, 0x01, 0x04, 0x01, 0x84, 0xB6, 0xAC, 0x8D, 0x07, 0x01, 0x02, 0x05, 0x00,
};
/*   snmptrap -v2c -c public 12345 .1.3.6.1.4.1.1187710599.2.0.3
 *            .1.3.6.1.4.1.1187710599.1.4.1.0 i 5 .1.3.6.1.4.1.1187710599.1.4.2.0 u 2
 * = odiAlarmRaised for SD (5), the second repeat, at sysUpTime 12345. */
static const uint8_t fx_trap[] = {
	0x30, 0x72, 0x02, 0x01, 0x01, 0x04, 0x06, 0x70, 0x75, 0x62, 0x6C, 0x69, 0x63, 0xA7, 0x65,
	0x02, 0x04, 0x63, 0x0F, 0xE4, 0x6E, 0x02, 0x01, 0x00, 0x02, 0x01, 0x00, 0x30, 0x57, 0x30,
	0x0E, 0x06, 0x08, 0x2B, 0x06, 0x01, 0x02, 0x01, 0x01, 0x03, 0x00, 0x43, 0x02, 0x30, 0x39,
	0x30, 0x1B, 0x06, 0x0A, 0x2B, 0x06, 0x01, 0x06, 0x03, 0x01, 0x01, 0x04, 0x01, 0x00, 0x06,
	0x0D, 0x2B, 0x06, 0x01, 0x04, 0x01, 0x84, 0xB6, 0xAC, 0x8D, 0x07, 0x02, 0x00, 0x03, 0x30,
	0x13, 0x06, 0x0E, 0x2B, 0x06, 0x01, 0x04, 0x01, 0x84, 0xB6, 0xAC, 0x8D, 0x07, 0x01, 0x04,
	0x01, 0x00, 0x02, 0x01, 0x05, 0x30, 0x13, 0x06, 0x0E, 0x2B, 0x06, 0x01, 0x04, 0x01, 0x84,
	0xB6, 0xAC, 0x8D, 0x07, 0x01, 0x04, 0x02, 0x00, 0x42, 0x01, 0x02,
};

static struct snmp_msg sm;

static void oidv(struct snmp_oid *o, const char *s)
{
	o->n = 0;
	while (*s && o->n < SNMP_OID_MAX) {
		char *end;

		o->a[o->n++] = (uint32_t)strtoul(s, &end, 10);
		s = end;
		if (*s == '.')
			s++;
	}
}

static int oid_is(const struct snmp_oid *o, const char *s)
{
	struct snmp_oid w;

	oidv(&w, s);
	return !snmp_oid_cmp(o, &w);
}

static void test_ber_fixtures(void)
{
	CHECK(snmp_parse(fx_get, sizeof(fx_get), &sm) == 0);
	CHECK(sm.version == 1 && sm.commlen == 6 && !memcmp(sm.comm, "public", 6));
	CHECK(sm.pdu == SNMP_PDU_GET && sm.reqid == 0x2DD747AE && sm.e1 == 0 && sm.e2 == 0);
	CHECK(sm.nvb == 2);
	CHECK(oid_is(&sm.vb[0].oid, "1.3.6.1.2.1.1.5.0"));
	CHECK(oid_is(&sm.vb[1].oid, "1.3.6.1.4.1.1187710599.1.1.1.0"));
	CHECK(sm.vb[0].v.type == SNMP_NULL && sm.vb[1].v.type == SNMP_NULL);

	CHECK(snmp_parse(fx_bulk, sizeof(fx_bulk), &sm) == 0);
	CHECK(sm.pdu == SNMP_PDU_GETBULK && sm.e1 == 1 && sm.e2 == 3 && sm.nvb == 2);
	CHECK(oid_is(&sm.vb[1].oid, "1.3.6.1.4.1.1187710599.1.2"));

	CHECK(snmp_parse(fx_trap, sizeof(fx_trap), &sm) == 0);
	CHECK(sm.pdu == SNMP_PDU_TRAP2 && sm.nvb == 4);
	CHECK(sm.vb[0].v.type == SNMP_TIMETICKS && sm.vb[0].v.u == 12345);
	CHECK(sm.vb[1].v.type == SNMP_OID);
	{
		struct snmp_oid t;

		CHECK(snmp_oid_dec(sm.vb[1].v.s, sm.vb[1].v.len, &t) == 0);
		CHECK(oid_is(&t, "1.3.6.1.4.1.1187710599.2.0.3"));
	}
	CHECK(sm.vb[2].v.type == SNMP_INTEGER && sm.vb[2].v.i == 5);
	CHECK(sm.vb[3].v.type == SNMP_GAUGE32 && sm.vb[3].v.u == 2);
}

static void test_ber_roundtrip(void)
{
	static uint8_t buf[2048], big[300];
	static const int64_t ints[] = { 0,
					1,
					-1,
					127,
					128,
					-128,
					-129,
					255,
					256,
					32767,
					-32768,
					2147483647LL,
					-2147483647LL - 1 };
	static const uint64_t u32s[] = { 0, 127, 128, 255, 0x7fffffff, 0x80000000u, 0xffffffffu };
	struct snmp_enc e;
	struct snmp_hdr h;
	struct snmp_oid o, ov;
	struct snmp_val v;
	size_t n, k;
	unsigned i;

	memset(big, 'x', sizeof(big));
	/* integers, in a message of their own (a request holds 16 varbinds) */
	snmp_enc_init(&e, buf, sizeof(buf));
	snmp_enc_head(&e, &h, "c", 1, SNMP_PDU_RESPONSE, -5, 0, 0);
	oidv(&o, "1.3.6.1.9");
	for (i = 0; i < sizeof(ints) / sizeof(ints[0]); i++) {
		memset(&v, 0, sizeof(v));
		v.type = SNMP_INTEGER;
		v.i = ints[i];
		CHECK(snmp_enc_vb(&e, &o, &v) == 0);
	}
	n = snmp_enc_tail(&e, &h);
	CHECK(n > 0 && snmp_parse(buf, n, &sm) == 0);
	CHECK(sm.reqid == -5 && sm.pdu == SNMP_PDU_RESPONSE && sm.nvb == i);
	for (i = 0; i < sizeof(ints) / sizeof(ints[0]); i++)
		CHECK(sm.vb[i].v.type == SNMP_INTEGER && sm.vb[i].v.i == ints[i]);
	/* the other types */
	snmp_enc_init(&e, buf, sizeof(buf));
	snmp_enc_head(&e, &h, "c", 1, SNMP_PDU_RESPONSE, 2147483647, 0, 0);
	for (i = 0; i < sizeof(u32s) / sizeof(u32s[0]); i++) {
		memset(&v, 0, sizeof(v));
		v.type = i % 3 == 0 ? SNMP_COUNTER32 : i % 3 == 1 ? SNMP_GAUGE32 : SNMP_TIMETICKS;
		v.u = u32s[i];
		CHECK(snmp_enc_vb(&e, &o, &v) == 0);
	}
	memset(&v, 0, sizeof(v));
	v.type = SNMP_COUNTER64;
	v.u = ~(uint64_t)0;
	CHECK(snmp_enc_vb(&e, &o, &v) == 0);
	v.type = SNMP_OCTETS; /* long-form lengths: 0x81 and 0x82 */
	v.s = big;
	v.len = 200;
	CHECK(snmp_enc_vb(&e, &o, &v) == 0);
	v.len = 300;
	CHECK(snmp_enc_vb(&e, &o, &v) == 0);
	oidv(&ov, "2.999.4294967295.0.128.16383.16384");
	v.type = SNMP_OID;
	v.o = &ov;
	CHECK(snmp_enc_vb(&e, &o, &v) == 0);
	memset(&v, 0, sizeof(v));
	v.type = SNMP_NOSUCHINSTANCE;
	CHECK(snmp_enc_vb(&e, &o, &v) == 0);
	n = snmp_enc_tail(&e, &h);
	CHECK(n > 0);
	CHECK(buf[1] == 0x82); /* the message itself is over 255 bytes */
	CHECK(snmp_parse(buf, n, &sm) == 0);
	CHECK(sm.reqid == 2147483647);
	k = 0;
	for (i = 0; i < sizeof(u32s) / sizeof(u32s[0]); i++, k++)
		CHECK(sm.vb[k].v.u == u32s[i] && oid_is(&sm.vb[k].oid, "1.3.6.1.9"));
	CHECK(sm.vb[k].v.type == SNMP_COUNTER64 && sm.vb[k].v.u == ~(uint64_t)0);
	k++;
	CHECK(sm.vb[k].v.len == 200 && !memcmp(sm.vb[k].v.s, big, 200));
	k++;
	CHECK(sm.vb[k].v.len == 300);
	k++;
	{
		struct snmp_oid back;

		CHECK(snmp_oid_dec(sm.vb[k].v.s, sm.vb[k].v.len, &back) == 0);
		CHECK(!snmp_oid_cmp(&back, &ov));
	}
	k++;
	CHECK(sm.vb[k].v.type == SNMP_NOSUCHINSTANCE);
	CHECK(sm.nvb == k + 1);

	/* every truncation fails, and so does a trailing byte */
	for (k = 0; k < n; k++)
		CHECK(snmp_parse(buf, k, &sm) == -1);
	buf[n] = 0;
	CHECK(snmp_parse(buf, n + 1, &sm) == -1);
	/* any one corrupted byte is rejected or parsed within bounds (ASan) */
	for (k = 0; k < n; k++) {
		uint8_t old = buf[k];
		static const uint8_t vals[] = { 0x00, 0x01, 0x7f, 0x80, 0x81, 0x82, 0x83, 0xff };

		for (i = 0; i < sizeof(vals); i++) {
			buf[k] = vals[i];
			(void)snmp_parse(buf, n, &sm);
		}
		buf[k] = old;
	}
	/* a full buffer: err, and nothing half-written by a varbind */
	snmp_enc_init(&e, buf, 40);
	snmp_enc_head(&e, &h, "public", 6, SNMP_PDU_RESPONSE, 1, 0, 0);
	memset(&v, 0, sizeof(v));
	v.type = SNMP_OCTETS;
	v.s = big;
	v.len = 30;
	k = e.pos;
	CHECK(snmp_enc_vb(&e, &o, &v) == -1);
	CHECK(e.pos == k && !e.err);
	CHECK(snmp_enc_tail(&e, &h) > 0);
}

/* A message with one varbind whose bytes are given (after the OID). */
static size_t mk(uint8_t *b, const uint8_t *vb, size_t vn)
{
	/* version 1, community "x", GetRequest; request-id 7, 0, 0, list */
	static const uint8_t head[] = { 0x02, 0x01, 0x01, 0x04, 0x01, 'x', 0xa0 };
	static const uint8_t pdu[] = { 0x02, 0x01, 0x07, 0x02, 0x01, 0x00, 0x02, 0x01, 0x00, 0x30 };
	size_t n = 0;

	b[n++] = 0x30;
	b[n++] = (uint8_t)(21 + vn);
	memcpy(b + n, head, sizeof(head));
	n += sizeof(head);
	b[n++] = (uint8_t)(13 + vn);
	memcpy(b + n, pdu, sizeof(pdu));
	n += sizeof(pdu);
	b[n++] = (uint8_t)(2 + vn);
	b[n++] = 0x30;
	b[n++] = (uint8_t)vn;
	memcpy(b + n, vb, vn);
	return n + vn;
}

static void test_ber_malformed(void)
{
	uint8_t b[256];
	struct snmp_oid o;
	size_t n;
	int k;

	n = mk(b, (const uint8_t *)"\x06\x02\x2b\x06\x05\x00", 6);
	CHECK(snmp_parse(b, n, &sm) == 0 && oid_is(&sm.vb[0].oid, "1.3.6"));
	/* an extra element inside the message, the PDU or the varbind list */
	for (k = 0; k < 3; k++) {
		n = mk(b, (const uint8_t *)"\x06\x02\x2b\x06\x05\x00", 6);
		b[1] += 2;
		if (k > 0)
			b[9] += 2;
		if (k > 1)
			b[20] += 2;
		b[n++] = 0x05;
		b[n++] = 0x00;
		CHECK(snmp_parse(b, n, &sm) == -1);
	}
	/* OID: leading 0x80, arc over 32 bits, empty, unterminated */
	n = mk(b, (const uint8_t *)"\x06\x03\x2b\x80\x01\x05\x00", 7);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x06\x2b\x90\x80\x80\x80\x00\x05\x00", 10);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x06\x2b\x8f\xff\xff\xff\x7f\x05\x00", 10);
	CHECK(snmp_parse(b, n, &sm) == 0 && sm.vb[0].oid.a[2] == 0xffffffffu);
	n = mk(b, (const uint8_t *)"\x06\x00\x05\x00", 4);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x02\x2b\x86\x05\x00", 6);
	CHECK(snmp_parse(b, n, &sm) == -1);
	/* NULL with content, negative Counter32, 6-byte Counter32, IpAddress of 3 */
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x05\x01\x00", 6);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x41\x01\x80", 6);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x41\x06\x00\x00\x00\x00\x00\x01", 11);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x41\x05\x00\xff\xff\xff\xff", 10);
	CHECK(snmp_parse(b, n, &sm) == 0 && sm.vb[0].v.u == 0xffffffffu);
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x40\x03\x01\x02\x03", 8);
	CHECK(snmp_parse(b, n, &sm) == -1);
	/* unknown value type (Opaque), high tag number, indefinite length */
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x44\x00", 5);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x1f\x00", 5);
	CHECK(snmp_parse(b, n, &sm) == -1);
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x05\x80", 5);
	CHECK(snmp_parse(b, n, &sm) == -1);
	/* varbind with bytes left over inside its sequence */
	n = mk(b, (const uint8_t *)"\x06\x01\x2b\x05\x00\x05\x00", 7);
	CHECK(snmp_parse(b, n, &sm) == -1);
	/* request-id of 5 bytes */
	memcpy(b, fx_get, sizeof(fx_get));
	b[16] = 0x05;
	CHECK(snmp_parse(b, sizeof(fx_get), &sm) == -1);
	/* a 3-byte length, and the obsolete v1 Trap-PDU */
	memcpy(b, fx_get, sizeof(fx_get));
	b[1] = 0x83;
	CHECK(snmp_parse(b, sizeof(fx_get), &sm) == -1);
	memcpy(b, fx_get, sizeof(fx_get));
	b[13] = 0xa4;
	CHECK(snmp_parse(b, sizeof(fx_get), &sm) == -1);
	/* 33 arcs, and 17 varbinds */
	{
		uint8_t vb[64];

		vb[0] = 0x06;
		vb[1] = 31; /* 0x2b is two arcs, then 30 more */
		vb[2] = 0x2b;
		memset(vb + 3, 1, 30);
		vb[33] = 0x05;
		vb[34] = 0x00;
		n = mk(b, vb, 35);
		CHECK(snmp_parse(b, n, &sm) == 0 && sm.vb[0].oid.n == 32);
		vb[1] = 32;
		vb[33] = 1;
		vb[34] = 0x05;
		vb[35] = 0x00;
		n = mk(b, vb, 36);
		CHECK(snmp_parse(b, n, &sm) == -1);
	}
	{
		static const uint8_t one[5] = { 0x30, 0x03, 0x06, 0x01, 0x2b };
		uint8_t vb[17 * 5];

		for (k = 0; k < 17; k++)
			memcpy(vb + (size_t)k * 5, one, sizeof(one));
		/* not real varbinds (no value): just the count limit first */
		n = mk(b, vb, sizeof(vb));
		CHECK(snmp_parse(b, n, &sm) == -1);
	}
	oidv(&o, "1.3");
	{
		struct snmp_oid p;

		oidv(&p, "1.3.0");
		CHECK(snmp_oid_cmp(&o, &p) < 0 && snmp_oid_cmp(&p, &o) > 0 && !snmp_oid_cmp(&o, &o));
	}
}

static struct odi_stat tst;
static int oct_calls;

static int fake_octets(void *ctx, int dir, uint64_t *v)
{
	(void)ctx;
	oct_calls++;
	*v = dir ? 0x100000000ULL : 42;
	return 0;
}

static void ctx_init(struct mib_ctx *c)
{
	memset(&tst, 0, sizeof(tst));
	tst.pon = 5;
	tst.pon_known = 1;
	tst.t = 100;
	tst.pon_since = 40;
	tst.pon_change = 4000;
	tst.alarms = 1u << 5;
	tst.temp_dc = 455;
	tst.volt_mv = 3300;
	tst.bias_ua = 14000;
	tst.tx_cdbm = 301;
	tst.rx_cdbm = -2000;
	tst.omci_pid = 77;
	tst.bank_running = 1;
	tst.bank_committed = 0;
	tst.rec_state = PRS_IDLE;
	memset(c, 0, sizeof(*c));
	c->community = "public";
	c->st = &tst;
	c->ticks = 12345;
	c->descr = "test stick";
	c->name = "stick-name";
	c->location = "";
	c->contact = "";
	c->odi_version = "dev";
	c->fw_version = "V2";
	c->gpon_sn = "ABCD00000001";
	c->olt_mode = 1;
	c->octets = fake_octets;
}

/* A request: pdu, e1, e2, OIDs ended by OIDS_END: typed, because the
 * NULL macro may be a plain 0, which va_arg(ap, const char *) must not
 * read. */
#define OIDS_END ((const char *)NULL)
static size_t req(uint8_t *b, size_t cap, const char *comm, uint8_t pdu, int e1, int e2, ...)
{
	struct snmp_enc e;
	struct snmp_hdr h;
	struct snmp_val v;
	struct snmp_oid o;
	const char *s;
	va_list ap;

	memset(&v, 0, sizeof(v));
	v.type = SNMP_NULL;
	snmp_enc_init(&e, b, cap);
	snmp_enc_head(&e, &h, comm, strlen(comm), pdu, 99, e1, e2);
	va_start(ap, e2);
	while ((s = va_arg(ap, const char *)) != NULL) {
		oidv(&o, s);
		snmp_enc_vb(&e, &o, &v);
	}
	va_end(ap);
	return snmp_enc_tail(&e, &h);
}

static void test_mib(void)
{
	static uint8_t in[600], out[SNMP_MSG_MAX];
	struct mib_ctx c;
	struct snmp_oid a, b, cur;
	size_t n, r;
	int k, steps;

	ctx_init(&c);
	/* the table is strictly sorted: the walk order */
	for (k = 0; k + 1 < mib_size(); k++) {
		mib_oid(k, &a);
		mib_oid(k + 1, &b);
		CHECK(snmp_oid_cmp(&a, &b) < 0);
	}
	/* GetNext from the root walks every entry in order, then ends */
	oidv(&cur, "1.3.6.1");
	for (steps = 0; steps <= mib_size(); steps++) {
		struct snmp_enc e;
		struct snmp_hdr h;
		struct snmp_val v;

		memset(&v, 0, sizeof(v));
		v.type = SNMP_NULL;
		snmp_enc_init(&e, in, sizeof(in));
		snmp_enc_head(&e, &h, "public", 6, SNMP_PDU_GETNEXT, steps, 0, 0);
		snmp_enc_vb(&e, &cur, &v);
		n = snmp_enc_tail(&e, &h);
		r = snmp_answer(in, n, out, sizeof(out), &c);
		CHECK(r > 0 && snmp_parse(out, r, &sm) == 0);
		CHECK(sm.pdu == SNMP_PDU_RESPONSE && sm.reqid == steps && sm.nvb == 1);
		if (steps == mib_size()) {
			CHECK(sm.vb[0].v.type == SNMP_ENDOFMIBVIEW &&
			      !snmp_oid_cmp(&sm.vb[0].oid, &cur));
			break;
		}
		mib_oid(steps, &a);
		CHECK(!snmp_oid_cmp(&sm.vb[0].oid, &a));
		cur = sm.vb[0].oid;
	}
	CHECK(steps == mib_size());

	/* Get: values and the two exceptions */
	n = req(in, sizeof(in), "public", SNMP_PDU_GET, 0, 0, "1.3.6.1.2.1.1.5.0",
		"1.3.6.1.4.1.1187710599.1.1.1.0", "1.3.6.1.4.1.1187710599.1.1.8.0",
		"1.3.6.1.4.1.1187710599.1.2.5.0", "1.3.6.1.4.1.1187710599.1.1.16.0",
		"1.3.6.1.4.1.1187710599.1.9.0", "1.3.6.1.4.1.1187710599.1.1.1.1",
		"1.3.6.1.4.1.1187710599.1.1.1", "1.3.6.1.2.1.1.2.0",
		"1.3.6.1.4.1.1187710599.1.3.5.0", OIDS_END);
	r = snmp_answer(in, n, out, sizeof(out), &c);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.nvb == 10 && sm.e1 == 0);
	CHECK(sm.vb[0].v.type == SNMP_OCTETS && sm.vb[0].v.len == 10 &&
	      !memcmp(sm.vb[0].v.s, "stick-name", 10));
	CHECK(sm.vb[1].v.type == SNMP_INTEGER && sm.vb[1].v.i == 5);
	CHECK(sm.vb[2].v.type == SNMP_INTEGER && sm.vb[2].v.i == 1); /* SD raised: true */
	CHECK(sm.vb[3].v.type == SNMP_INTEGER && sm.vb[3].v.i == -2000);
	CHECK(sm.vb[4].v.type == SNMP_COUNTER64 && sm.vb[4].v.u == 0x100000000ULL);
	CHECK(sm.vb[5].v.type == SNMP_NOSUCHOBJECT);
	CHECK(sm.vb[6].v.type == SNMP_NOSUCHINSTANCE);
	CHECK(sm.vb[7].v.type == SNMP_NOSUCHINSTANCE);
	CHECK(sm.vb[8].v.type == SNMP_OID);
	{
		struct snmp_oid t;

		CHECK(snmp_oid_dec(sm.vb[8].v.s, sm.vb[8].v.len, &t) == 0 &&
		      oid_is(&t, "1.3.6.1.4.1.1187710599"));
	}
	CHECK(sm.vb[9].v.i == 1); /* running 1, committed 0: a trial */
	/* an unreadable value has no instance, and GetNext skips it */
	tst.optics_rc = -5;
	n = req(in, sizeof(in), "public", SNMP_PDU_GET, 0, 0, "1.3.6.1.4.1.1187710599.1.2.1.0",
		OIDS_END);
	r = snmp_answer(in, n, out, sizeof(out), &c);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.vb[0].v.type == SNMP_NOSUCHINSTANCE);
	n = req(in, sizeof(in), "public", SNMP_PDU_GETNEXT, 0, 0, "1.3.6.1.4.1.1187710599.1.1.18.0",
		OIDS_END);
	r = snmp_answer(in, n, out, sizeof(out), &c);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 &&
	      oid_is(&sm.vb[0].oid, "1.3.6.1.4.1.1187710599.1.3.1.0"));
	tst.optics_rc = 0;

	/* GetBulk, net-snmp's own request: 1 non-repeater, 3 repetitions */
	r = snmp_answer(fx_bulk, sizeof(fx_bulk), out, sizeof(out), &c);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.nvb == 4);
	CHECK(oid_is(&sm.vb[0].oid, "1.3.6.1.2.1.1.3.0") && sm.vb[0].v.u == 12345);
	CHECK(oid_is(&sm.vb[1].oid, "1.3.6.1.4.1.1187710599.1.2.1.0") && sm.vb[1].v.i == 455);
	CHECK(oid_is(&sm.vb[2].oid, "1.3.6.1.4.1.1187710599.1.2.2.0") && sm.vb[2].v.i == 3300);
	CHECK(oid_is(&sm.vb[3].oid, "1.3.6.1.4.1.1187710599.1.2.3.0") && sm.vb[3].v.i == 14000);
	CHECK(sm.reqid == 0x6A486C86);
	/* GetBulk past the end: endOfMibView, and it stops repeating */
	n = req(in, sizeof(in), "public", SNMP_PDU_GETBULK, 0, 10,
		"1.3.6.1.4.1.1187710599.1.3.12.0", OIDS_END);
	r = snmp_answer(in, n, out, sizeof(out), &c);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.nvb == 2);
	CHECK(sm.vb[1].v.type == SNMP_ENDOFMIBVIEW);
	/* a big GetBulk is cut to what fits, still valid */
	n = req(in, sizeof(in), "public", SNMP_PDU_GETBULK, 0, 1000, "1.3.6.1", OIDS_END);
	r = snmp_answer(in, n, out, 300, &c);
	CHECK(r > 0 && r <= 300 && snmp_parse(out, r, &sm) == 0 && sm.nvb > 2 &&
	      sm.nvb < (unsigned)mib_size());
	/* max-repetitions is capped, the response bounded by the buffer */
	n = req(in, sizeof(in), "public", SNMP_PDU_GETBULK, 0, 0x7fffffff, "1.3.6.1", "1.3.6.1",
		OIDS_END);
	r = snmp_answer(in, n, out, sizeof(out), &c);
	CHECK(r > 0 && r <= sizeof(out) && out[0] == 0x30);
	/* Get that does not fit: tooBig, no varbinds */
	n = req(in, sizeof(in), "public", SNMP_PDU_GET, 0, 0, "1.3.6.1.2.1.1.1.0",
		"1.3.6.1.2.1.1.1.0", "1.3.6.1.2.1.1.1.0", OIDS_END);
	r = snmp_answer(in, n, out, 60, &c);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.e1 == SNMP_ERR_TOOBIG && sm.nvb == 0);
	/* Set: refused, varbinds echoed */
	n = req(in, sizeof(in), "public", SNMP_PDU_SET, 0, 0, "1.3.6.1.2.1.1.5.0", OIDS_END);
	r = snmp_answer(in, n, out, sizeof(out), &c);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.e1 == SNMP_ERR_NOACCESS && sm.e2 == 1 &&
	      sm.nvb == 1);
	/* silence: wrong community, empty community, not a request, v1 */
	n = req(in, sizeof(in), "publiC", SNMP_PDU_GET, 0, 0, "1.3.6.1.2.1.1.5.0", OIDS_END);
	CHECK(snmp_answer(in, n, out, sizeof(out), &c) == 0);
	n = req(in, sizeof(in), "publicx", SNMP_PDU_GET, 0, 0, "1.3.6.1.2.1.1.5.0", OIDS_END);
	CHECK(snmp_answer(in, n, out, sizeof(out), &c) == 0);
	n = req(in, sizeof(in), "public", SNMP_PDU_RESPONSE, 0, 0, "1.3.6.1.2.1.1.5.0", OIDS_END);
	CHECK(snmp_answer(in, n, out, sizeof(out), &c) == 0);
	n = req(in, sizeof(in), "public", SNMP_PDU_GET, 0, 0, "1.3.6.1.2.1.1.5.0", OIDS_END);
	in[4] = 0; /* version 0: SNMPv1 */
	CHECK(snmp_answer(in, n, out, sizeof(out), &c) == 0);
	in[4] = 1;
	c.community = "";
	CHECK(snmp_answer(in, n, out, sizeof(out), &c) == 0);
	c.community = "public";
	CHECK(snmp_answer(in, n, out, sizeof(out), &c) > 0);
	/* every truncated request is dropped (and nothing overruns) */
	for (r = 0; r < n; r++)
		CHECK(snmp_answer(in, r, out, sizeof(out), &c) == 0);
}

static void test_trap(void)
{
	static uint8_t out[SNMP_MSG_MAX];
	struct mib_ctx c;
	struct ev ev = { TRAP_ALARM_RAISED, 5, 2 };
	size_t n;

	ctx_init(&c);
	/* byte for byte what net-snmp's snmptrap sends for the same trap */
	n = snmp_trap(out, sizeof(out), &c, &ev, 0x630FE46E);
	CHECK(n == sizeof(fx_trap) && !memcmp(out, fx_trap, sizeof(fx_trap)));
	ev.trap = TRAP_COLDSTART;
	n = snmp_trap(out, sizeof(out), &c, &ev, 1);
	CHECK(n > 0 && snmp_parse(out, n, &sm) == 0 && sm.nvb == 2);
	{
		struct snmp_oid t;

		CHECK(snmp_oid_dec(sm.vb[1].v.s, sm.vb[1].v.len, &t) == 0 &&
		      oid_is(&t, "1.3.6.1.6.3.1.1.5.1"));
	}
	ev.trap = TRAP_GPON_DOWN;
	ev.repeat = 0;
	tst.pon = 1;
	n = snmp_trap(out, sizeof(out), &c, &ev, 2);
	CHECK(n > 0 && snmp_parse(out, n, &sm) == 0 && sm.nvb == 5);
	CHECK(oid_is(&sm.vb[2].oid, "1.3.6.1.4.1.1187710599.1.1.1.0") && sm.vb[2].v.i == 1);
	CHECK(oid_is(&sm.vb[3].oid, "1.3.6.1.4.1.1187710599.1.1.3.0") && sm.vb[3].v.u == 4000);
	CHECK(oid_is(&sm.vb[4].oid, "1.3.6.1.4.1.1187710599.1.4.2.0") && sm.vb[4].v.u == 0);
	/* an unreadable object is still named, as NULL */
	tst.optics_rc = -1;
	ev.trap = TRAP_RX_LOW;
	n = snmp_trap(out, sizeof(out), &c, &ev, 3);
	CHECK(n > 0 && snmp_parse(out, n, &sm) == 0 && sm.vb[2].v.type == SNMP_NULL);
	CHECK(snmp_trap(out, 50, &c, &ev, 3) == 0);
	/* safe mode: odiSafeMode (odiTraps.13) with odiSafeModeActive.0 */
	tst.safe_mode = 1;
	ev.trap = TRAP_SAFE_MODE;
	ev.repeat = 0;
	n = snmp_trap(out, sizeof(out), &c, &ev, 4);
	CHECK(n > 0 && snmp_parse(out, n, &sm) == 0 && sm.nvb == 4);
	{
		struct snmp_oid t;

		CHECK(snmp_oid_dec(sm.vb[1].v.s, sm.vb[1].v.len, &t) == 0 &&
		      oid_is(&t, "1.3.6.1.4.1.1187710599.2.0.13"));
	}
	CHECK(oid_is(&sm.vb[2].oid, "1.3.6.1.4.1.1187710599.1.3.13.0") && sm.vb[2].v.i == 1);
	tst.safe_mode = 0;
	ev.trap = TRAP_N;
	CHECK(snmp_trap(out, sizeof(out), &c, &ev, 3) == 0);
}

/* ---- event detector ---- */

static struct ev evs[EV_MAX];

static int detect(struct ev_det *d, const struct odi_stat *s, const struct ev_cfg *c, long long t)
{
	return ev_detect(d, s, c, t, evs, EV_MAX);
}

static void test_events(void)
{
	struct ev_det d;
	struct odi_stat s;
	struct ev_cfg c = { 300, 0, 0 };
	int n;

	memset(&s, 0, sizeof(s));
	s.pon = 3;
	s.omci_pid = -1;
	ev_init(&d, 1000);
	/* coldStart first and once; no GPON failure during the boot grace */
	n = detect(&d, &s, &c, 1000);
	CHECK(n == 1 && evs[0].trap == TRAP_COLDSTART);
	CHECK(detect(&d, &s, &c, 1000 + EV_BOOT_GRACE - 1) == 0);
	n = detect(&d, &s, &c, 1000 + EV_BOOT_GRACE);
	CHECK(n == 1 && evs[0].trap == TRAP_GPON_DOWN && evs[0].repeat == 0);
	s.pon = 5;
	n = detect(&d, &s, &c, 1200);
	CHECK(n == 1 && evs[0].trap == TRAP_GPON_UP);
	/* once O5 was seen, leaving it is a failure at once */
	s.pon = 1;
	n = detect(&d, &s, &c, 1201);
	CHECK(n == 1 && evs[0].trap == TRAP_GPON_DOWN);
	CHECK(detect(&d, &s, &c, 1201 + 299) == 0);
	n = detect(&d, &s, &c, 1201 + 300);
	CHECK(n == 1 && evs[0].trap == TRAP_GPON_DOWN && evs[0].repeat == 1);
	n = detect(&d, &s, &c, 1201 + 600);
	CHECK(n == 1 && evs[0].repeat == 2);
	/* a failed read changes nothing */
	s.pon_rc = -5;
	s.pon = 5;
	CHECK(detect(&d, &s, &c, 1802) == 0);
	s.pon_rc = 0;
	n = detect(&d, &s, &c, 1803);
	CHECK(n == 1 && evs[0].trap == TRAP_GPON_UP);
	/* alarms: raise, repeat, clear; trap_repeat = 0 never repeats */
	s.alarms = 1u << 1 | 1u << 5;
	n = detect(&d, &s, &c, 2000);
	CHECK(n == 2 && evs[0].trap == TRAP_ALARM_RAISED && evs[0].arg == 1 &&
	      evs[1].trap == TRAP_ALARM_RAISED && evs[1].arg == 5);
	c.repeat = 0;
	CHECK(detect(&d, &s, &c, 9000) == 0);
	c.repeat = 300;
	s.alarms = 1u << 5;
	n = detect(&d, &s, &c, 9001);
	CHECK(n == 2 && evs[0].trap == TRAP_ALARM_CLEARED && evs[0].arg == 1 &&
	      evs[1].trap == TRAP_ALARM_RAISED && evs[1].arg == 5 && evs[1].repeat == 1);
	s.alarm_rc = 3;
	s.alarms = 0;
	CHECK(detect(&d, &s, &c, 9002) == 0);
	s.alarm_rc = 0;
	n = detect(&d, &s, &c, 9003);
	CHECK(n == 1 && evs[0].trap == TRAP_ALARM_CLEARED && evs[0].arg == 5);
	/* omci_app: no new check, gone, back, restarted between checks */
	s.omci_pid = 50;
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 9010) == 0);
	s.omci_pid = 0;
	CHECK(detect(&d, &s, &c, 9011) == 0); /* not a new check */
	s.omci_checks++;
	n = detect(&d, &s, &c, 9015);
	CHECK(n == 1 && evs[0].trap == TRAP_OMCI_DOWN);
	s.omci_pid = 60;
	s.omci_checks++;
	n = detect(&d, &s, &c, 9020);
	CHECK(n == 1 && evs[0].trap == TRAP_OMCI_UP);
	s.omci_pid = 61;
	s.omci_checks++;
	n = detect(&d, &s, &c, 9025);
	CHECK(n == 1 && evs[0].trap == TRAP_OMCI_UP);
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 9030) == 0);
	s.omci_pid = -1; /* no longer supervised */
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 9031) == 0);
	/* config rollbacks, one trap each */
	s.cfg_rollbacks = 2;
	n = detect(&d, &s, &c, 9040);
	CHECK(n == 2 && evs[0].trap == TRAP_CONFIG_ROLLBACK && evs[1].trap == TRAP_CONFIG_ROLLBACK);
	/* RX power below -28 dBm, cleared only 1 dB above it */
	c.rx_low_on = 1;
	c.rx_low = -2800;
	s.rx_cdbm = -2800;
	CHECK(detect(&d, &s, &c, 9050) == 0);
	s.rx_cdbm = -2801;
	n = detect(&d, &s, &c, 9051);
	CHECK(n == 1 && evs[0].trap == TRAP_RX_LOW);
	s.rx_cdbm = -2701;
	CHECK(detect(&d, &s, &c, 9052) == 0);
	s.optics_rc = -1;
	s.rx_cdbm = 0;
	CHECK(detect(&d, &s, &c, 9053) == 0);
	s.optics_rc = 0;
	s.rx_cdbm = -2700;
	n = detect(&d, &s, &c, 9054);
	CHECK(n == 1 && evs[0].trap == TRAP_RX_NORMAL);
	s.rx_cdbm = -3000;
	n = detect(&d, &s, &c, 9055);
	CHECK(n == 1 && evs[0].trap == TRAP_RX_LOW);
	c.rx_low_on = 0; /* switched off: cleared */
	n = detect(&d, &s, &c, 9056);
	CHECK(n == 1 && evs[0].trap == TRAP_RX_NORMAL);
	/* host link: dropped and restored, never repeated */
	s.link_dropped = 1;
	n = detect(&d, &s, &c, 9060);
	CHECK(n == 1 && evs[0].trap == TRAP_LINK_DROPPED);
	CHECK(detect(&d, &s, &c, 99999) == 0);
	s.link_dropped = 0;
	n = detect(&d, &s, &c, 100000);
	CHECK(n == 1 && evs[0].trap == TRAP_LINK_RESTORED);
	/* safe mode: raised once, repeated every trap_repeat, never cleared */
	s.safe_mode = 1;
	n = detect(&d, &s, &c, 100001);
	CHECK(n == 1 && evs[0].trap == TRAP_SAFE_MODE && evs[0].repeat == 0);
	CHECK(detect(&d, &s, &c, 100002) == 0);
	n = detect(&d, &s, &c, 100001 + 300);
	CHECK(n == 1 && evs[0].trap == TRAP_SAFE_MODE && evs[0].repeat == 1);
	s.safe_mode = 0;
	/* the output is bounded */
	{
		struct ev_det d2;
		struct ev few[2];

		ev_init(&d2, 0);
		s.alarms = 0xfe;
		CHECK(ev_detect(&d2, &s, &c, 0, few, 2) == 2);
	}
}

static void test_linkdrop(void)
{
	struct ld l;
	int t;

	memset(&l, 0, sizeof(l));
	/* never in O5 since start: never dropped (a stick with a bad serial,
	 * or one power-cycled during an outage, stays reachable) */
	for (t = 0; t < 1000; t++)
		CHECK(ld_step(&l, 1, 1, 3, t, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 5, 1000, 10, 30) == LD_NONE);
	/* out of O5: dropped after the grace, not before */
	CHECK(ld_step(&l, 1, 1, 1, 1001, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 1, 1010, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 0, 0, 1011, 10, 30) == LD_NONE); /* unreadable */
	CHECK(ld_step(&l, 1, 1, 1, 1011, 10, 30) == LD_DROP);
	CHECK(l.down);
	/* back in O5 within the hold-down: stays down until it passes */
	CHECK(ld_step(&l, 1, 1, 5, 1020, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 5, 1040, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 5, 1041, 10, 30) == LD_RESTORE);
	/* flapping: out again at once, but no drop within the hold-down */
	CHECK(ld_step(&l, 1, 1, 2, 1042, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 2, 1060, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 2, 1070, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 2, 1071, 10, 30) == LD_DROP);
	/* O5 that does not last is not a restore */
	CHECK(ld_step(&l, 1, 1, 5, 1080, 10, 30) == LD_NONE);
	CHECK(ld_step(&l, 1, 1, 3, 1110, 10, 30) == LD_NONE);
	/* switched off while down: up at once */
	CHECK(ld_step(&l, 0, 1, 3, 1111, 10, 30) == LD_RESTORE);
	CHECK(ld_step(&l, 0, 1, 3, 5000, 10, 30) == LD_NONE);
	/* switched on again with GPON still down: dropped (O5 was seen) */
	CHECK(ld_step(&l, 1, 1, 3, 5001, 10, 30) == LD_DROP);
}

static void test_snmp_cfg(void)
{
	char m[160], h[DNS_NAME_MAX + 1];
	uint32_t a, k;
	unsigned p;
	int v;

	CHECK(parse_dbm("-28", &v) == 0 && v == -2800);
	CHECK(parse_dbm("-28.5", &v) == 0 && v == -2850);
	CHECK(parse_dbm("3.1", &v) == 0 && v == 310);
	CHECK(parse_dbm("-50", &v) == 0 && parse_dbm("-50.1", &v) == -1);
	CHECK(parse_dbm("10.1", &v) == -1 && parse_dbm("", &v) == -1 && parse_dbm("-", &v) == -1);
	CHECK(parse_dbm("-28.55", &v) == -1 && parse_dbm("-2a", &v) == -1 &&
	      parse_dbm("-28.", &v) == -1 && parse_dbm("99999999999", &v) == -1);
	CHECK(chk_dbm("", m, sizeof(m)) == 0 && chk_dbm("x", m, sizeof(m)) == -1);
	CHECK(parse_receiver("10.0.2.1", h, sizeof(h), &p) == 0 && !strcmp(h, "10.0.2.1") &&
	      p == 162);
	CHECK(parse_receiver("10.0.2.1:1162", h, sizeof(h), &p) == 0 && p == 1162);
	CHECK(parse_receiver("traps.example.net:1162", h, sizeof(h), &p) == 0 &&
	      !strcmp(h, "traps.example.net") && p == 1162);
	CHECK(parse_receiver("nms", h, sizeof(h), &p) == 0 && !strcmp(h, "nms") && p == 162);
	CHECK(parse_receiver("10.0.2.1:0", h, sizeof(h), &p) == -1 &&
	      parse_receiver("10.0.2.1:65536", h, sizeof(h), &p) == -1 &&
	      parse_receiver("10.0.2.1:", h, sizeof(h), &p) == -1 &&
	      parse_receiver("0.0.0.0", h, sizeof(h), &p) == -1 &&
	      parse_receiver(":162", h, sizeof(h), &p) == -1 &&
	      parse_receiver("bad host", h, sizeof(h), &p) == -1);
	CHECK(chk_receiver("nms.example.net", m, sizeof(m)) == 0 &&
	      chk_receiver("nms example", m, sizeof(m)) == -1);
	CHECK(parse_source("10.0.2.0/24", &a, &k) == 0 && a == 0x0a000200 && k == 0xffffff00u);
	CHECK(parse_source("10.0.2.7/24", &a, &k) == 0 && a == 0x0a000200);
	CHECK(parse_source("10.0.2.7", &a, &k) == 0 && k == 0xffffffffu);
	CHECK(parse_source("0.0.0.0/0", &a, &k) == 0 && k == 0);
	CHECK(parse_source("10.0.2.7/33", &a, &k) == -1 && parse_source("10.0.2.7/", &a, &k) == -1);
	CHECK(chk_community("pub lic", m, sizeof(m)) == -1 &&
	      chk_community("p@ss", m, sizeof(m)) == 0);
	/* registry: snmp keys are live, the community is a secret */
	CHECK(reg_find("snmp.community") >= 0 &&
	      (reg_keys[reg_find("snmp.community")].flags & KF_SECRET));
	CHECK(reg_keys[reg_find("snmp.trap_repeat")].aclass == AC_LIVE);
	CHECK(reg_keys[reg_find("pon.link_drop.enable")].aclass == AC_LIVE);
	CHECK(reg_nkeys <= REG_MAX);
	cfg_init(&c1);
	CHECK(cfg_load_text(&c1, "[snmp]\nenable = true\n", 21, "t", NULL, m, sizeof(m)) == 0);
	CHECK(cfg_validate(&c1, m, sizeof(m)) == -1 && strstr(m, "snmp.community"));
	cfg_init(&c1);
	{
		const char *t = "[snmp]\nenable = true\ncommunity = \"c0mm\"\n"
				"trap_receivers = [\"10.0.2.1\", \"10.0.2.2:1162\"]\n"
				"rx_power_low = \"-28.5\"\n[pon.link_drop]\nenable = true\n";

		CHECK(cfg_load_text(&c1, t, strlen(t), "t", NULL, m, sizeof(m)) == 0);
		CHECK(cfg_validate(&c1, m, sizeof(m)) == 0);
	}
	{
		const char *t = "[snmp]\ntrap_receivers = [\"example.org\", \"10.0.2.1:1162\"]\n";
		const char *bad = "[snmp]\ntrap_receivers = [\"example org\"]\n";

		cfg_init(&c1);
		CHECK(cfg_load_text(&c1, t, strlen(t), "t", NULL, m, sizeof(m)) == 0);
		cfg_init(&c1);
		CHECK(cfg_load_text(&c1, bad, strlen(bad), "t", NULL, m, sizeof(m)) == -1);
	}
	CHECK(ev_power_cdbm(0) == -4000 && ev_power_cdbm(10000) == 0 &&
	      ev_power_cdbm(100) == -2000 && ev_power_cdbm(20000) == 301);
}

/* Events go to the log through odi_log: captured at the sink. */
static struct lrec ev_got[8];
static int ev_ngot;

/* the sink type is not const: the daemon's sink stamps the record */
/* cppcheck-suppress constParameterCallback */
static void ev_sink(struct lrec *r)
{
	if (ev_ngot < 8)
		ev_got[ev_ngot++] = *r;
}

static const struct lrec *ev_find(const char *msgid)
{
	int k;

	for (k = 0; k < ev_ngot; k++)
		if (!strcmp(ev_got[k].msgid, msgid))
			return &ev_got[k];
	return NULL;
}

/* The daemon side on the fake backend: a link left down is restored at
 * start; a drop takes port 0 down after its trap. */
static void test_agent_fake(void)
{
	const struct hw *h = fake_hw();
	static char log[512];
	FILE *o = fmemopen(log, sizeof(log), "w");

	fake_reset();
	cfg_init(&ca);
	fake.port_down = 1;
	agent_start(h, o);
	fclose(o);
	CHECK(strstr(log, "host link was left down") != NULL);
	CHECK(fake.port_down == 0);
	CHECK(fake.nsets == 1 && fake.sets[0].call == RT_PORT_ADMIN_SET);
	CHECK(ev_stat.bank_running == -1 || ev_stat.bank_running >= 0);
	fake_reset();
	memset(log, 0, sizeof(log));
	o = fmemopen(log, sizeof(log), "w");
	ev_ngot = 0;
	odi_log_sink = ev_sink;
	agent_start(h, o);
	CHECK(fake.nsets == 0); /* already up: nothing written */
	agent_pass(h, 1, NULL, 0, o);
	CHECK(ev_stat.pon_known && ev_stat.pon == 5 && ev_stat.optics_rc == 0);
	CHECK(ev_stat.rx_cdbm == -2000 && ev_stat.tx_cdbm == 301 && ev_stat.volt_mv == 3300 &&
	      ev_stat.bias_ua == 14000 && ev_stat.temp_dc == 455);
	CHECK(ev_stat.alarm_rc == 0 && ev_stat.alarms == 1u << 5);
	CHECK(fake.nsets == 0);
	agent_stop(h, o);
	CHECK(fake.nsets == 0);
	fclose(o);
	odi_log_sink = NULL;
	/* events are log lines: MSGID the event's name, SD-ID name@ODI_PEN */
	CHECK(strtoul(LOG_SD_PEN, NULL, 10) == ODI_PEN);
	{
		const struct lrec *r = ev_find("coldStart");

		CHECK(r && r->pri == 3 * 8 + LS_INFO && !strcmp(r->sd, "[coldStart@1187710599]") &&
		      !strcmp(r->msg, "odi daemon started") && !strcmp(r->app, "odi"));
		r = ev_find("alarmRaised");
		CHECK(r && r->pri == 3 * 8 + LS_ERR &&
		      !strcmp(r->sd, "[alarmRaised@1187710599 alarm=\"SD\"]") &&
		      !strcmp(r->msg, "GPON alarm SD raised"));
	}
}

static void test_snmp(void)
{
	test_ber_fixtures();
	test_ber_roundtrip();
	test_ber_malformed();
	test_mib();
	test_trap();
	test_events();
	test_linkdrop();
	test_snmp_cfg();
	test_agent_fake();
}
