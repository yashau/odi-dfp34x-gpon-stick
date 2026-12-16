/* The MIB table and request handling; see snmp_mib.h and ODI-MIB.txt. */
#include "snmp_mib.h"

#include <string.h>

#include "confirm.h"

/* Object ids; the table maps them to OIDs. G_ALARM.. is a range of 7. */
/* NOLINTNEXTLINE(cert-int09-c) */
enum {
	SYS_DESCR = 1,
	SYS_OBJECTID,
	SYS_UPTIME,
	SYS_CONTACT,
	SYS_NAME,
	SYS_LOCATION,
	G_STATE,
	G_DURATION,
	G_LASTCHANGE,
	G_ALARM, /* 7 alarms: G_ALARM + type - 1 */
	G_OLTMODE = G_ALARM + 7,
	G_SERIAL,
	G_SD,
	G_SYNC,
	G_INOCT,
	G_OUTOCT,
	G_RECSTATE,
	G_RECACTIONS,
	O_TEMP,
	O_VOLT,
	O_BIAS,
	O_TX,
	O_RX,
	S_VERSION,
	S_FWVERSION,
	S_RUNBANK,
	S_COMMITBANK,
	S_FWTRIAL,
	S_UPTIME,
	S_OMCIRUN,
	S_OMCIRESTARTS,
	S_CFGSTATE,
	S_CFGEVENT,
	S_CFGEVENTTIME,
	S_LINKDROP,
	S_SAFEMODE,
	E_ALARM,
	E_REPEAT,
	E_ACTION,
	E_ATTEMPT /* accessible-for-notify: in traps only */
};

/* pfx 0: system (1.3.6.1.2.1.1.a.0); 1: odiObjects (PEN.1.a.b.0). */
struct ent {
	uint8_t pfx, a, b, id;
};

static const struct ent tab[] = {
	{ 0, 1, 0, SYS_DESCR },      { 0, 2, 0, SYS_OBJECTID },
	{ 0, 3, 0, SYS_UPTIME },     { 0, 4, 0, SYS_CONTACT },
	{ 0, 5, 0, SYS_NAME },       { 0, 6, 0, SYS_LOCATION },
	{ 1, 1, 1, G_STATE },        { 1, 1, 2, G_DURATION },
	{ 1, 1, 3, G_LASTCHANGE },   { 1, 1, 4, G_ALARM },
	{ 1, 1, 5, G_ALARM + 1 },    { 1, 1, 6, G_ALARM + 2 },
	{ 1, 1, 7, G_ALARM + 3 },    { 1, 1, 8, G_ALARM + 4 },
	{ 1, 1, 9, G_ALARM + 5 },    { 1, 1, 10, G_ALARM + 6 },
	{ 1, 1, 11, G_OLTMODE },     { 1, 1, 12, G_SERIAL },
	{ 1, 1, 13, G_SD },          { 1, 1, 14, G_SYNC },
	{ 1, 1, 15, G_INOCT },       { 1, 1, 16, G_OUTOCT },
	{ 1, 1, 17, G_RECSTATE },    { 1, 1, 18, G_RECACTIONS },
	{ 1, 2, 1, O_TEMP },         { 1, 2, 2, O_VOLT },
	{ 1, 2, 3, O_BIAS },         { 1, 2, 4, O_TX },
	{ 1, 2, 5, O_RX },           { 1, 3, 1, S_VERSION },
	{ 1, 3, 2, S_FWVERSION },    { 1, 3, 3, S_RUNBANK },
	{ 1, 3, 4, S_COMMITBANK },   { 1, 3, 5, S_FWTRIAL },
	{ 1, 3, 6, S_UPTIME },       { 1, 3, 7, S_OMCIRUN },
	{ 1, 3, 8, S_OMCIRESTARTS }, { 1, 3, 9, S_CFGSTATE },
	{ 1, 3, 10, S_CFGEVENT },    { 1, 3, 11, S_CFGEVENTTIME },
	{ 1, 3, 12, S_LINKDROP },    { 1, 3, 13, S_SAFEMODE },
};
#define NTAB ((int)(sizeof(tab) / sizeof(tab[0])))

static const uint32_t sys_pfx[] = { 1, 3, 6, 1, 2, 1, 1 };
static const uint32_t odi_pfx[] = { 1, 3, 6, 1, 4, 1, ODI_PEN };

static void set_oid(struct snmp_oid *o, const uint32_t *p, unsigned n)
{
	memcpy(o->a, p, n * sizeof(*p));
	o->n = n;
}

static void ent_oid(const struct ent *e, struct snmp_oid *o)
{
	if (e->pfx == 0) {
		set_oid(o, sys_pfx, 7);
	} else {
		set_oid(o, odi_pfx, 7);
		o->a[o->n++] = 1;
	}
	o->a[o->n++] = e->a;
	if (e->pfx)
		o->a[o->n++] = e->b;
	o->a[o->n++] = 0;
}

#ifdef ODI_FAKE_HW
int mib_size(void)
{
	return NTAB;
}

void mib_oid(int i, struct snmp_oid *o)
{
	ent_oid(&tab[i], o);
}
#endif

static void v_int(struct snmp_val *v, int64_t i)
{
	v->type = SNMP_INTEGER;
	v->i = i;
}

static void v_uint(struct snmp_val *v, uint8_t type, uint64_t u)
{
	v->type = type;
	v->u = u;
}

static void v_str(struct snmp_val *v, const char *s)
{
	v->type = SNMP_OCTETS;
	v->s = (const uint8_t *)(s ? s : "");
	v->len = (uint16_t)strlen((const char *)v->s);
}

/* TruthValue: true(1), false(2). */
static void v_bool(struct snmp_val *v, int b)
{
	v_int(v, b ? 1 : 2);
}

static struct snmp_oid odi_root;

/* The value of object id; 0, or -1 when there is no instance now (the
 * reading failed). */
static int get(int id, const struct mib_ctx *c, struct snmp_val *v)
{
	const struct odi_stat *s = c->st;
	uint64_t u;

	memset(v, 0, sizeof(*v));
	if (id >= G_ALARM && id < G_ALARM + 7) {
		if (s->alarm_rc)
			return -1;
		v_bool(v, (s->alarms >> (id - G_ALARM + 1) & 1) != 0);
		return 0;
	}
	switch (id) {
	case SYS_DESCR: v_str(v, c->descr); break;
	case SYS_OBJECTID:
		set_oid(&odi_root, odi_pfx, 7);
		v->type = SNMP_OID;
		v->o = &odi_root;
		break;
	case SYS_UPTIME:
	case S_UPTIME: v_uint(v, SNMP_TIMETICKS, c->ticks); break;
	case SYS_CONTACT: v_str(v, c->contact); break;
	case SYS_NAME: v_str(v, c->name); break;
	case SYS_LOCATION: v_str(v, c->location); break;
	case G_STATE:
		if (s->pon_rc || !s->pon_known)
			return -1;
		v_int(v, s->pon);
		break;
	case G_DURATION:
		if (!s->pon_known)
			return -1;
		v_uint(v, SNMP_GAUGE32, (uint64_t)(s->t - s->pon_since) & 0xffffffffu);
		break;
	case G_LASTCHANGE: v_uint(v, SNMP_TIMETICKS, s->pon_change); break;
	case G_RECSTATE:
		if (!s->rec_state)
			return -1;
		v_int(v, s->rec_state);
		break;
	case G_RECACTIONS: v_uint(v, SNMP_COUNTER32, s->rec_actions); break;
	case G_OLTMODE: v_int(v, c->olt_mode); break;
	case G_SERIAL: v_str(v, c->gpon_sn); break;
	case G_SD:
	case G_SYNC:
		if (s->link_rc)
			return -1;
		v_bool(v, (id == G_SD ? s->sd : s->sync) != 0);
		break;
	case G_INOCT:
	case G_OUTOCT:
		if (!c->octets || c->octets(c->octx, id == G_OUTOCT, &u))
			return -1;
		v_uint(v, SNMP_COUNTER64, u);
		break;
	case O_TEMP:
	case O_VOLT:
	case O_BIAS:
	case O_TX:
	case O_RX:
		if (s->optics_rc)
			return -1;
		v_int(v, id == O_TEMP   ? s->temp_dc
			 : id == O_VOLT ? s->volt_mv
			 : id == O_BIAS ? s->bias_ua
			 : id == O_TX   ? s->tx_cdbm
					: s->rx_cdbm);
		break;
	case S_VERSION: v_str(v, c->odi_version); break;
	case S_FWVERSION: v_str(v, c->fw_version); break;
	case S_RUNBANK: v_int(v, s->bank_running); break;
	case S_COMMITBANK: v_int(v, s->bank_committed); break;
	case S_FWTRIAL:
		if (s->bank_running < 0 || s->bank_committed < 0)
			return -1;
		v_bool(v, s->bank_running != s->bank_committed);
		break;
	case S_OMCIRUN:
		if (s->omci_pid < 0)
			return -1;
		v_bool(v, s->omci_pid > 0);
		break;
	case S_OMCIRESTARTS: v_uint(v, SNMP_COUNTER32, s->omci_restarts); break;
	case S_CFGSTATE: v_int(v, s->cfg_state); break;
	case S_CFGEVENT: v_int(v, s->cfg_event); break;
	case S_CFGEVENTTIME: v_uint(v, SNMP_TIMETICKS, s->cfg_event_ticks); break;
	case S_LINKDROP: v_bool(v, s->link_dropped); break;
	case S_SAFEMODE: v_bool(v, s->safe_mode); break;
	default: return -1;
	}
	return 0;
}

/* Entry with exactly this OID, or -1. */
static int find(const struct snmp_oid *o)
{
	struct snmp_oid e;
	int k;

	for (k = 0; k < NTAB; k++) {
		ent_oid(&tab[k], &e);
		if (!snmp_oid_cmp(&e, o))
			return k;
	}
	return -1;
}

/* GetNext: the first readable entry after o; 0 with *out set, else -1. */
static int next(const struct snmp_oid *o, const struct mib_ctx *c, struct snmp_oid *out,
		struct snmp_val *v)
{
	int k;

	for (k = 0; k < NTAB; k++) {
		ent_oid(&tab[k], out);
		if (snmp_oid_cmp(out, o) > 0 && !get(tab[k].id, c, v))
			return 0;
	}
	return -1;
}

static void exact(const struct snmp_oid *o, const struct mib_ctx *c, struct snmp_val *v)
{
	int k = find(o);

	if (k >= 0 && !get(tab[k].id, c, v))
		return;
	memset(v, 0, sizeof(*v));
	v->type = SNMP_NOSUCHOBJECT;
	if (k >= 0) {
		v->type = SNMP_NOSUCHINSTANCE;
		return;
	}
	/* An object we have, with another instance: noSuchInstance. */
	for (k = 0; k < NTAB; k++) {
		struct snmp_oid e;

		ent_oid(&tab[k], &e);
		e.n--;
		if (o->n >= e.n && !memcmp(o->a, e.a, e.n * sizeof(e.a[0]))) {
			v->type = SNMP_NOSUCHINSTANCE;
			return;
		}
	}
}

static struct snmp_msg req;

size_t snmp_answer(const uint8_t *in, size_t len, uint8_t *out, size_t cap, const struct mib_ctx *c)
{
	struct snmp_enc e;
	struct snmp_hdr h;
	struct snmp_val v;
	struct snmp_oid o;
	unsigned k, nonrep = 0;
	int r, err = 0, maxrep = 0;

	if (snmp_parse(in, len, &req) || req.version != SNMP_V2C || !c->community || !*c->community ||
	    req.commlen != strlen(c->community) || memcmp(req.comm, c->community, req.commlen))
		return 0;
	if (req.pdu != SNMP_PDU_GET && req.pdu != SNMP_PDU_GETNEXT && req.pdu != SNMP_PDU_GETBULK &&
	    req.pdu != SNMP_PDU_SET)
		return 0;
	snmp_enc_init(&e, out, cap);
	if (req.pdu == SNMP_PDU_SET) {
		/* read-only: every Set is refused, the varbinds echoed */
		snmp_enc_head(&e, &h, req.comm, req.commlen, SNMP_PDU_RESPONSE, req.reqid,
			      SNMP_ERR_NOACCESS, req.nvb ? 1 : 0);
		for (k = 0; k < req.nvb; k++)
			if (snmp_enc_vb(&e, &req.vb[k].oid, &req.vb[k].v))
				return 0;
		return snmp_enc_tail(&e, &h);
	}
	snmp_enc_head(&e, &h, req.comm, req.commlen, SNMP_PDU_RESPONSE, req.reqid, 0, 0);
	if (req.pdu == SNMP_PDU_GETBULK) {
		nonrep = req.e1 < 0 ? 0 : (unsigned)req.e1;
		if (nonrep > req.nvb)
			nonrep = req.nvb;
		maxrep = req.e2 < 0 ? 0 : req.e2 > SNMP_BULK_MAX ? SNMP_BULK_MAX : req.e2;
	} else {
		nonrep = req.nvb;
	}
	for (k = 0; k < nonrep && !err; k++) {
		if (req.pdu == SNMP_PDU_GET) {
			exact(&req.vb[k].oid, c, &v);
			err = snmp_enc_vb(&e, &req.vb[k].oid, &v);
			continue;
		}
		if (next(&req.vb[k].oid, c, &o, &v)) {
			memset(&v, 0, sizeof(v));
			v.type = SNMP_ENDOFMIBVIEW;
			o = req.vb[k].oid;
		}
		err = snmp_enc_vb(&e, &o, &v);
	}
	if (err && req.pdu != SNMP_PDU_GETBULK) {
		/* tooBig: the same response with no varbinds */
		snmp_enc_init(&e, out, cap);
		snmp_enc_head(&e, &h, req.comm, req.commlen, SNMP_PDU_RESPONSE, req.reqid,
			      SNMP_ERR_TOOBIG, 0);
		return snmp_enc_tail(&e, &h);
	}
	/* GetBulk repeaters: each advances from its own last OID; the
	 * response is cut at the last varbind that fits. */
	for (r = 0; r < maxrep && !err; r++) {
		int live = 0;

		for (k = nonrep; k < req.nvb && !err; k++) {
			struct snmp_oid *last = &req.vb[k].oid;

			if (next(last, c, &o, &v)) {
				memset(&v, 0, sizeof(v));
				v.type = SNMP_ENDOFMIBVIEW;
				o = *last;
			} else {
				live = 1;
			}
			if (!(err = snmp_enc_vb(&e, &o, &v)))
				*last = o;
		}
		if (!live)
			break;
	}
	return snmp_enc_tail(&e, &h);
}

/* Each notification's objects (besides sysUpTime.0 and snmpTrapOID.0;
 * odiEventRepeat ends every one of ours). */
static const uint8_t trap_objs[TRAP_N][2] = {
	[TRAP_GPON_DOWN] = { G_STATE, G_LASTCHANGE },
	[TRAP_GPON_UP] = { G_STATE, G_LASTCHANGE },
	[TRAP_ALARM_RAISED] = { E_ALARM, 0 },
	[TRAP_ALARM_CLEARED] = { E_ALARM, 0 },
	[TRAP_OMCI_DOWN] = { S_OMCIRESTARTS, 0 },
	[TRAP_OMCI_UP] = { S_OMCIRESTARTS, 0 },
	[TRAP_CONFIG_ROLLBACK] = { S_CFGSTATE, 0 },
	[TRAP_RX_LOW] = { O_RX, 0 },
	[TRAP_RX_NORMAL] = { O_RX, 0 },
	[TRAP_LINK_DROPPED] = { G_STATE, 0 },
	[TRAP_LINK_RESTORED] = { G_STATE, 0 },
	[TRAP_PON_RECOVERY] = { E_ACTION, E_ATTEMPT }, /* ev->repeat is the attempt */
	[TRAP_SAFE_MODE] = { S_SAFEMODE, 0 },
};

static void obj_oid(int id, struct snmp_oid *o)
{
	int k;

	if (id >= E_ALARM) {
		set_oid(o, odi_pfx, 7);
		o->a[o->n++] = 1;
		o->a[o->n++] = 4;
		o->a[o->n++] = (uint32_t)(id - E_ALARM + 1);
		o->a[o->n++] = 0;
		return;
	}
	for (k = 0; k < NTAB && tab[k].id != id; k++)
		;
	ent_oid(&tab[k < NTAB ? k : 0], o);
}

size_t snmp_trap(uint8_t *out, size_t cap, const struct mib_ctx *c, const struct ev *ev, int32_t reqid)
{
	static const uint32_t uptime0[] = { 1, 3, 6, 1, 2, 1, 1, 3, 0 };
	static const uint32_t trapoid0[] = { 1, 3, 6, 1, 6, 3, 1, 1, 4, 1, 0 };
	static const uint32_t coldstart[] = { 1, 3, 6, 1, 6, 3, 1, 1, 5, 1 };
	struct snmp_enc e;
	struct snmp_hdr h;
	struct snmp_oid o, t;
	struct snmp_val v;
	int k, bad;

	if (ev->trap >= TRAP_N)
		return 0;
	snmp_enc_init(&e, out, cap);
	snmp_enc_head(&e, &h, c->community, c->community ? strlen(c->community) : 0, SNMP_PDU_TRAP2,
		      reqid, 0, 0);
	set_oid(&o, uptime0, 9);
	memset(&v, 0, sizeof(v));
	v_uint(&v, SNMP_TIMETICKS, c->ticks);
	bad = snmp_enc_vb(&e, &o, &v);
	if (ev->trap == TRAP_COLDSTART) {
		set_oid(&t, coldstart, 10);
	} else {
		set_oid(&t, odi_pfx, 7);
		t.a[t.n++] = 2;
		t.a[t.n++] = 0;
		t.a[t.n++] = ev->trap;
	}
	set_oid(&o, trapoid0, 11);
	v.type = SNMP_OID;
	v.o = &t;
	bad |= snmp_enc_vb(&e, &o, &v);
	if (ev->trap != TRAP_COLDSTART) {
		for (k = 0; k < 3; k++) {
			int id = k < 2 ? trap_objs[ev->trap][k] : E_REPEAT;

			if (!id)
				continue;
			obj_oid(id, &o);
			if (id == E_ALARM || id == E_ACTION)
				v_int(&v, ev->arg);
			else if (id == E_ATTEMPT)
				v_uint(&v, SNMP_GAUGE32, ev->repeat);
			else if (id == E_REPEAT)
				v_uint(&v, SNMP_GAUGE32,
				       ev->trap == TRAP_PON_RECOVERY ? 0 : ev->repeat);
			else if (get(id, c, &v))
				v.type = SNMP_NULL; /* unreadable now: still say which */
			bad |= snmp_enc_vb(&e, &o, &v);
		}
	}
	return bad ? 0 : snmp_enc_tail(&e, &h);
}
