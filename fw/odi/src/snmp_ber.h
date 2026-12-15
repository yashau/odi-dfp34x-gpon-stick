/* A minimal BER codec for SNMPv2c (RFC 3416, RFC 1901): pure functions
 * over caller buffers, no allocation, no I/O. snmp_parse() reads
 * untrusted network input: every length is checked against the bytes
 * that remain, lengths are definite and at most 2 bytes long, integers
 * fit their type, OIDs have at most SNMP_OID_MAX arcs that fit 32 bits,
 * and nothing may follow the message.
 *
 * Encoding writes forward and fixes each constructed length when it is
 * closed (short form when it fits): no length precomputation. */
#ifndef ODI_SNMP_BER_H
#define ODI_SNMP_BER_H

#include <stddef.h>
#include <stdint.h>

#define SNMP_OID_MAX 32  /* arcs; a longer OID makes the packet invalid */
#define SNMP_REQ_VB 16  /* varbinds read from one request */
#define SNMP_MSG_MAX 1472

/* ASN.1 / SMI types (BER tags). */
enum {
	SNMP_INTEGER = 0x02,
	SNMP_OCTETS = 0x04,
	SNMP_NULL = 0x05,
	SNMP_OID = 0x06,
	SNMP_SEQ = 0x30,
	SNMP_IPADDR = 0x40,
	SNMP_COUNTER32 = 0x41,
	SNMP_GAUGE32 = 0x42,
	SNMP_TIMETICKS = 0x43,
	SNMP_COUNTER64 = 0x46,
	SNMP_NOSUCHOBJECT = 0x80,
	SNMP_NOSUCHINSTANCE = 0x81,
	SNMP_ENDOFMIBVIEW = 0x82
};

/* PDU tags. */
enum {
	SNMP_PDU_GET = 0xa0,
	SNMP_PDU_GETNEXT = 0xa1,
	SNMP_PDU_RESPONSE = 0xa2,
	SNMP_PDU_SET = 0xa3,
	SNMP_PDU_GETBULK = 0xa5,
	SNMP_PDU_INFORM = 0xa6,
	SNMP_PDU_TRAP2 = 0xa7,
	SNMP_PDU_REPORT = 0xa8
};

/* error-status values used here. */
enum { SNMP_ERR_NONE = 0, SNMP_ERR_TOOBIG = 1, SNMP_ERR_GENERR = 5, SNMP_ERR_NOACCESS = 6 };

#define SNMP_V2C 1

struct snmp_oid {
	uint32_t a[SNMP_OID_MAX];
	unsigned n;
};

/* A value. Encoding: u/i for numbers, s/len for OCTET STRING, o for an
 * OID. Parsing: u/i for numbers, s/len for OCTET STRING and the raw
 * content of an OID value (snmp_oid_dec), o = NULL. */
struct snmp_val {
	uint8_t type;
	uint16_t len;
	uint64_t u;   /* unsigned types */
	int64_t i;    /* INTEGER */
	const uint8_t *s;
	const struct snmp_oid *o;
};

struct snmp_vb {
	struct snmp_oid oid;
	struct snmp_val v;
};

struct snmp_msg {
	long version;
	const uint8_t *comm;  /* points into the parsed buffer */
	size_t commlen;
	uint8_t pdu;
	int32_t reqid;
	int32_t e1, e2;       /* error-status/index; GetBulk: non-repeaters/max-repetitions */
	unsigned nvb;
	struct snmp_vb vb[SNMP_REQ_VB];
};

/* Parse a whole message. 0, or -1 if it is malformed or exceeds a
 * limit (SNMP_REQ_VB varbinds, SNMP_OID_MAX arcs). */
int snmp_parse(const uint8_t *buf, size_t len, struct snmp_msg *m);

/* Decode BER OID content (len bytes). 0 or -1. */
int snmp_oid_dec(const uint8_t *p, size_t len, struct snmp_oid *o);

/* -1, 0, 1 as a sorts before, equal to, after b (lexicographic). */
int snmp_oid_cmp(const struct snmp_oid *a, const struct snmp_oid *b);

/* The encoder. err is set when something did not fit; pos then stays
 * where the failed element started, so a caller can roll back to a
 * saved pos (snmp_enc_mark/snmp_enc_reset) and carry on. */
struct snmp_enc {
	uint8_t *buf;
	size_t cap, pos;
	int err;
};

void snmp_enc_init(struct snmp_enc *e, uint8_t *buf, size_t cap);
/* Opens a constructed element (tag + reserved length); returns its start. */
size_t snmp_enc_open(struct snmp_enc *e, uint8_t tag);
void snmp_enc_close(struct snmp_enc *e, size_t start);
void snmp_enc_int(struct snmp_enc *e, uint8_t tag, int64_t v);
void snmp_enc_uint(struct snmp_enc *e, uint8_t tag, uint64_t v);
void snmp_enc_bytes(struct snmp_enc *e, uint8_t tag, const void *p, size_t n);
void snmp_enc_oid(struct snmp_enc *e, const struct snmp_oid *o);
void snmp_enc_val(struct snmp_enc *e, const struct snmp_val *v);
/* One varbind: SEQUENCE { oid, value }. 0, or -1 (nothing written). */
int snmp_enc_vb(struct snmp_enc *e, const struct snmp_oid *o, const struct snmp_val *v);

/* Message header up to the varbind list: SEQUENCE { version, community,
 * PDU { reqid, e1, e2, SEQUENCE { ... the caller adds varbinds ... */
struct snmp_hdr {
	size_t msg, pdu, list;
};
void snmp_enc_head(struct snmp_enc *e, struct snmp_hdr *h, const void *comm, size_t commlen,
		   uint8_t pdu, int32_t reqid, int32_t e1, int32_t e2);
/* Closes what snmp_enc_head opened; the message length, or 0 on error. */
size_t snmp_enc_tail(struct snmp_enc *e, const struct snmp_hdr *h);

#endif
