/* SNMPv2c BER codec; see snmp_ber.h. */
#include "snmp_ber.h"

#include <string.h>

/* ---- decoding ---- */

struct rd {
	const uint8_t *p, *end;
};

/* One TLV header: single-byte tag, definite length of at most 2 bytes
 * that fits what remains. On success r->p is at the content. */
static int tlv(struct rd *r, uint8_t *tag, size_t *len)
{
	size_t n;

	if (r->end - r->p < 2)
		return -1;
	*tag = *r->p++;
	if ((*tag & 0x1f) == 0x1f)
		return -1; /* high tag numbers: never used by SNMP */
	n = *r->p++;
	if (n == 0x81 || n == 0x82) {
		unsigned k = (unsigned)n & 0x7f;

		if ((size_t)(r->end - r->p) < k)
			return -1;
		for (n = 0; k; k--)
			n = n << 8 | *r->p++;
	} else if (n & 0x80) {
		return -1; /* indefinite, or a length we never need */
	}
	if ((size_t)(r->end - r->p) < n)
		return -1;
	*len = n;
	return 0;
}

/* Enter a TLV of the expected tag: sub covers its content, r skips it. */
static int enter(struct rd *r, uint8_t want, struct rd *sub)
{
	uint8_t t;
	size_t n;

	if (tlv(r, &t, &n) || t != want)
		return -1;
	sub->p = r->p;
	sub->end = r->p + n;
	r->p += n;
	return 0;
}

/* Two's complement, 1..max bytes. */
static int dec_int(const uint8_t *p, size_t n, size_t max, int64_t *v)
{
	uint64_t u;
	size_t k;

	if (n < 1 || n > max)
		return -1;
	u = p[0] & 0x80 ? ~(uint64_t)0 : 0;
	for (k = 0; k < n; k++)
		u = u << 8 | p[k];
	*v = (int64_t)u;
	return 0;
}

/* Non-negative, at most bits wide (a leading 0 byte allowed). */
static int dec_uint(const uint8_t *p, size_t n, unsigned bits, uint64_t *v)
{
	uint64_t u = 0;
	size_t k;

	if (n < 1 || n > bits / 8 + 1 || (p[0] & 0x80) || (n == bits / 8 + 1 && p[0]))
		return -1;
	for (k = 0; k < n; k++)
		u = u << 8 | p[k];
	*v = u;
	return 0;
}

static int rd_int32(struct rd *r, int32_t *v)
{
	struct rd s;
	int64_t x;

	if (enter(r, SNMP_INTEGER, &s) || dec_int(s.p, (size_t)(s.end - s.p), 4, &x))
		return -1;
	*v = (int32_t)x;
	return 0;
}

int snmp_oid_dec(const uint8_t *p, size_t len, struct snmp_oid *o)
{
	size_t k = 0;

	o->n = 0;
	if (!len)
		return -1;
	while (k < len) {
		uint32_t v = 0;
		unsigned nb = 0;

		if (p[k] == 0x80)
			return -1; /* non-minimal sub-identifier */
		do {
			nb++;
			if (k >= len || nb > 5 || (nb == 5 && v > 0x1ffffff))
				return -1;
			v = v << 7 | (p[k] & 0x7f);
		} while (p[k++] & 0x80);
		if (o->n == 0) {
			unsigned x = v < 40 ? 0 : v < 80 ? 1 : 2;

			o->a[o->n++] = x;
			v -= 40 * x;
		}
		if (o->n >= SNMP_OID_MAX)
			return -1;
		o->a[o->n++] = v;
	}
	return 0;
}

static int dec_val(uint8_t t, const uint8_t *p, size_t n, struct snmp_val *v)
{
	memset(v, 0, sizeof(*v));
	v->type = t;
	switch (t) {
	case SNMP_INTEGER:
		return dec_int(p, n, 4, &v->i);
	case SNMP_OCTETS:
	case SNMP_OID:
		if (t == SNMP_OID) {
			struct snmp_oid tmp;

			if (snmp_oid_dec(p, n, &tmp))
				return -1;
		}
		v->s = p;
		v->len = (uint16_t)n;
		return 0;
	case SNMP_IPADDR:
		v->s = p;
		v->len = (uint16_t)n;
		return n == 4 ? 0 : -1;
	case SNMP_COUNTER32:
	case SNMP_GAUGE32:
	case SNMP_TIMETICKS:
		return dec_uint(p, n, 32, &v->u);
	case SNMP_COUNTER64:
		return dec_uint(p, n, 64, &v->u);
	case SNMP_NULL:
	case SNMP_NOSUCHOBJECT:
	case SNMP_NOSUCHINSTANCE:
	case SNMP_ENDOFMIBVIEW:
		return n == 0 ? 0 : -1;
	default:
		return -1;
	}
}

int snmp_parse(const uint8_t *buf, size_t len, struct snmp_msg *m)
{
	struct rd r = { buf, buf + len }, msg, pdu, list, s;
	uint8_t t;
	size_t n;
	int64_t ver;

	memset(m, 0, sizeof(*m));
	if (enter(&r, SNMP_SEQ, &msg) || r.p != r.end)
		return -1;
	if (enter(&msg, SNMP_INTEGER, &s) || dec_int(s.p, (size_t)(s.end - s.p), 4, &ver))
		return -1;
	m->version = (long)ver;
	if (enter(&msg, SNMP_OCTETS, &s))
		return -1;
	m->comm = s.p;
	m->commlen = (size_t)(s.end - s.p);
	if (tlv(&msg, &t, &n) || t < SNMP_PDU_GET || t > SNMP_PDU_REPORT || t == 0xa4)
		return -1;
	m->pdu = t;
	pdu.p = msg.p;
	pdu.end = msg.p + n;
	msg.p += n;
	if (msg.p != msg.end)
		return -1;
	if (rd_int32(&pdu, &m->reqid) || rd_int32(&pdu, &m->e1) || rd_int32(&pdu, &m->e2))
		return -1;
	if (enter(&pdu, SNMP_SEQ, &list) || pdu.p != pdu.end)
		return -1;
	while (list.p < list.end) {
		struct snmp_vb *vb;
		struct rd one;

		if (m->nvb >= SNMP_REQ_VB || enter(&list, SNMP_SEQ, &one))
			return -1;
		vb = &m->vb[m->nvb++];
		if (enter(&one, SNMP_OID, &s) || snmp_oid_dec(s.p, (size_t)(s.end - s.p), &vb->oid))
			return -1;
		if (tlv(&one, &t, &n) || dec_val(t, one.p, n, &vb->v))
			return -1;
		one.p += n;
		if (one.p != one.end)
			return -1;
	}
	return 0;
}

int snmp_oid_cmp(const struct snmp_oid *a, const struct snmp_oid *b)
{
	unsigned k, n = a->n < b->n ? a->n : b->n;

	for (k = 0; k < n; k++)
		if (a->a[k] != b->a[k])
			return a->a[k] < b->a[k] ? -1 : 1;
	return a->n < b->n ? -1 : a->n > b->n;
}

/* ---- encoding ---- */

void snmp_enc_init(struct snmp_enc *e, uint8_t *buf, size_t cap)
{
	e->buf = buf;
	e->cap = cap;
	e->pos = 0;
	e->err = 0;
}

static uint8_t *room(struct snmp_enc *e, size_t n)
{
	uint8_t *p;

	if (e->err || e->cap - e->pos < n) {
		e->err = 1;
		return NULL;
	}
	p = e->buf + e->pos;
	e->pos += n;
	return p;
}

size_t snmp_enc_open(struct snmp_enc *e, uint8_t tag)
{
	size_t start = e->pos;
	uint8_t *p = room(e, 4);

	if (p) {
		p[0] = tag;
		p[1] = 0x82;
	}
	return start;
}

void snmp_enc_close(struct snmp_enc *e, size_t start)
{
	size_t len = e->pos - start - 4, hl;
	uint8_t *p = e->buf + start;

	if (e->err)
		return;
	hl = len < 0x80 ? 1 : len < 0x100 ? 2 : 3;
	if (hl == 1) {
		p[1] = (uint8_t)len;
	} else if (hl == 2) {
		p[1] = 0x81;
		p[2] = (uint8_t)len;
	} else {
		p[2] = (uint8_t)(len >> 8);
		p[3] = (uint8_t)len;
	}
	if (hl < 3) {
		memmove(p + 1 + hl, p + 4, len);
		e->pos -= 3 - hl;
	}
}

static void prim(struct snmp_enc *e, uint8_t tag, const uint8_t *c, size_t n)
{
	size_t hl = n < 0x80 ? 2 : n < 0x100 ? 3 : 4;
	uint8_t *p;

	if (n > 0xffff)
		e->err = 1;
	if (!(p = room(e, hl + n)))
		return;
	p[0] = tag;
	if (hl == 2) {
		p[1] = (uint8_t)n;
	} else if (hl == 3) {
		p[1] = 0x81;
		p[2] = (uint8_t)n;
	} else {
		p[1] = 0x82;
		p[2] = (uint8_t)(n >> 8);
		p[3] = (uint8_t)n;
	}
	if (n)
		memcpy(p + hl, c, n);
}

void snmp_enc_int(struct snmp_enc *e, uint8_t tag, int64_t v)
{
	uint64_t u = (uint64_t)v; /* two's complement, shifted without sign */
	/* The loop sets all 8 bytes; the initialiser is for GCC's analyzer,
	 * which loses the loop's bound (use-of-uninitialized-value). */
	uint8_t c[8] = { 0 };
	int n = 8;

	for (int k = 7; k >= 0; k--, u >>= 8)
		c[k] = (uint8_t)u;
	/* drop redundant sign bytes */
	while (n > 1 && ((c[8 - n] == 0 && !(c[9 - n] & 0x80)) ||
			 (c[8 - n] == 0xff && (c[9 - n] & 0x80))))
		n--;
	prim(e, tag, c + 8 - n, (size_t)n);
}

void snmp_enc_uint(struct snmp_enc *e, uint8_t tag, uint64_t v)
{
	uint8_t c[9];
	int n = 1;

	c[8] = (uint8_t)v;
	while ((v >>= 8) != 0)
		c[8 - n++] = (uint8_t)v;
	if (c[9 - n] & 0x80)
		c[8 - n++] = 0;
	prim(e, tag, c + 9 - n, (size_t)n);
}

void snmp_enc_bytes(struct snmp_enc *e, uint8_t tag, const void *p, size_t n)
{
	prim(e, tag, p, n);
}

void snmp_enc_oid(struct snmp_enc *e, const struct snmp_oid *o)
{
	uint8_t c[SNMP_OID_MAX * 5];
	size_t n = 0;
	unsigned k;

	for (k = o->n < 2 ? 0 : 1; k < o->n; k++) {
		uint32_t v = k == 1 ? o->a[0] * 40 + o->a[1] : o->a[k];
		int s;

		if (k == 0 && o->n == 1)
			v = o->a[0] * 40;
		for (s = 28; s > 0 && !(v >> s); s -= 7)
			;
		for (; s > 0; s -= 7)
			c[n++] = (uint8_t)(0x80 | (v >> s));
		c[n++] = v & 0x7f;
	}
	if (!o->n)
		c[n++] = 0;
	prim(e, SNMP_OID, c, n);
}

void snmp_enc_val(struct snmp_enc *e, const struct snmp_val *v)
{
	switch (v->type) {
	case SNMP_INTEGER:
		snmp_enc_int(e, v->type, v->i);
		break;
	case SNMP_COUNTER32:
	case SNMP_GAUGE32:
	case SNMP_TIMETICKS:
	case SNMP_COUNTER64:
		snmp_enc_uint(e, v->type, v->u);
		break;
	case SNMP_OID:
		if (v->o)
			snmp_enc_oid(e, v->o);
		else /* parsed: the raw content, already checked */
			snmp_enc_bytes(e, SNMP_OID, v->s, v->len);
		break;
	case SNMP_OCTETS:
	case SNMP_IPADDR:
		snmp_enc_bytes(e, v->type, v->s, v->len);
		break;
	default: /* NULL and the exceptions: empty */
		snmp_enc_bytes(e, v->type, NULL, 0);
		break;
	}
}

int snmp_enc_vb(struct snmp_enc *e, const struct snmp_oid *o, const struct snmp_val *v)
{
	size_t mark = e->pos, s;

	if (e->err)
		return -1;
	s = snmp_enc_open(e, SNMP_SEQ);
	snmp_enc_oid(e, o);
	snmp_enc_val(e, v);
	snmp_enc_close(e, s);
	if (e->err) {
		e->pos = mark;
		e->err = 0;
		return -1;
	}
	return 0;
}

void snmp_enc_head(struct snmp_enc *e, struct snmp_hdr *h, const void *comm, size_t commlen,
		   uint8_t pdu, int32_t reqid, int32_t e1, int32_t e2)
{
	h->msg = snmp_enc_open(e, SNMP_SEQ);
	snmp_enc_int(e, SNMP_INTEGER, SNMP_V2C);
	snmp_enc_bytes(e, SNMP_OCTETS, comm, commlen);
	h->pdu = snmp_enc_open(e, pdu);
	snmp_enc_int(e, SNMP_INTEGER, reqid);
	snmp_enc_int(e, SNMP_INTEGER, e1);
	snmp_enc_int(e, SNMP_INTEGER, e2);
	h->list = snmp_enc_open(e, SNMP_SEQ);
}

size_t snmp_enc_tail(struct snmp_enc *e, const struct snmp_hdr *h)
{
	snmp_enc_close(e, h->list);
	snmp_enc_close(e, h->pdu);
	snmp_enc_close(e, h->msg);
	return e->err ? 0 : e->pos;
}
