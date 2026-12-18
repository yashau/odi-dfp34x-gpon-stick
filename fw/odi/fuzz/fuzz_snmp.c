/* Fuzz the SNMP agent's packet handling (snmp_ber.c, snmp_mib.c): the
 * input is one UDP datagram from the network, as serve() hands it on,
 * after two bytes that pick the agent's state: which status reads failed
 * and how much room the response gets.
 * Properties: what snmp_parse() returns points inside the datagram; a
 * response fits its buffer; a response to anything but GetBulk (whose
 * responses may hold more varbinds than a request may) parses back as a
 * Response with the request's request-id. */
#include "fuzz.h"

#include "../src/snmp_ber.h"
#include "../src/snmp_mib.h"

static uint8_t flags;

static int octets(void *ctx, int dir, uint64_t *v)
{
	(void)ctx;
	if (flags & 0x20)
		return -5;
	*v = dir ? 0xffffffffffULL : 42;
	return 0;
}

static void inside(const uint8_t *p, size_t n, const uint8_t *buf, size_t len)
{
	if (n)
		FUZZ_ASSERT(p >= buf && n <= len && p - buf <= (ptrdiff_t)(len - n));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static struct snmp_msg m, back;
	static uint8_t out[SNMP_MSG_MAX];
	static struct odi_stat st;
	struct mib_ctx c;
	size_t cap, r;
	unsigned k;

	if (size < 2)
		return 0;
	flags = data[0];
	/* 0: the full buffer; else a small one, for tooBig and truncated bulk */
	cap = data[1] ? data[1] : sizeof(out);
	data += 2;
	size -= 2;
	if (size > SNMP_MSG_MAX) /* serve() drops longer datagrams */
		return 0;

	if (snmp_parse(data, size, &m) == 0) {
		FUZZ_ASSERT(m.nvb <= SNMP_REQ_VB);
		inside(m.comm, m.commlen, data, size);
		for (k = 0; k < m.nvb; k++) {
			FUZZ_ASSERT(m.vb[k].oid.n <= SNMP_OID_MAX);
			inside(m.vb[k].v.s, m.vb[k].v.len, data, size);
		}
	}

	memset(&st, 0, sizeof(st));
	st.pon = flags & 7;
	st.pon_known = 1;
	st.t = 1000;
	st.pon_since = 10;
	st.alarms = 0xfe;
	st.pon_rc = flags & 0x08 ? -5 : 0;
	st.alarm_rc = flags & 0x08 ? -5 : 0;
	st.link_rc = flags & 0x10 ? -5 : 0;
	st.optics_rc = flags & 0x40 ? -5 : 0;
	st.rx_cdbm = -4000;
	st.bank_running = 1;
	st.bank_committed = flags & 0x80 ? -1 : 0;
	memset(&c, 0, sizeof(c));
	c.community = "public";
	c.st = &st;
	c.ticks = 12345;
	c.descr = "fuzz stick";
	c.name = "";
	c.location = "";
	c.contact = "";
	c.odi_version = "dev";
	c.stock_base = "V2";
	c.gpon_sn = "ABCD00000001";
	c.olt_mode = 1;
	c.octets = octets;

	r = snmp_answer(data, size, out, cap, &c);
	FUZZ_ASSERT(r <= cap);
	if (r && m.pdu != SNMP_PDU_GETBULK) {
		FUZZ_ASSERT(snmp_parse(out, r, &back) == 0);
		FUZZ_ASSERT(back.pdu == SNMP_PDU_RESPONSE && back.reqid == m.reqid);
	}
	return 0;
}
