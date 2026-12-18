/* The debug build's management ladder; see ladder.h. Only built with
 * make DEBUG=1 (-DODI_DEBUG). */
#include "ladder.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "boot.h"
#include "dbg.h"
#include "rtdrv.h"
#include "util.h"

/* boot-<n>.log: at most LD_BURST lines at once, then one per
 * LD_REFILL s; what is held back is still in odi's log */
#define LD_BURST 8
#define LD_REFILL 3
#define LD_STATE 192           /* a step's state text */
#define LD_RG_RATE_MAX 1048575u /* the largest share meter rate (reg.c's storm limit) */
#define LD_PVID_LAN_4009 4009u
#define LD_PORT_BIT(p) (1u << (p))

static const char *const step_name[LADDER_STEPS] = { "rg-trap",   "acl-trap",  "vlan-off",
						     "vlan-4009", "pvid-4009", "meters" };
static const char *const storm_name[4] = { "uc", "umc", "mc", "bc" };

/* ---- the encoders of the calls only the ladder makes (rtdrv.c's
 * table has their options and the layouts) ---- */

#define ACL_E 0x30u  /* rtk_acl_ingress_entry_t */
#define ACL_F 0x130u /* rtk_acl_field_t */
enum { ACL_FIELD_DMAC = 1 };
enum { ACL_ACT_TRAP = 3 };

struct acl_entry {
	uint32_t index, active_ports, fwd_enable, fwd_act, fwd_ports, valid;
};

static void acl_enc(uint8_t *b, enum rt_call c, const struct acl_entry *e)
{
	rt_enc(b, c);
	b[ACL_E] = (uint8_t)(e->index >> 8);
	b[ACL_E + 1] = (uint8_t)e->index;
	rt_put32(b + ACL_E + 0x84, e->active_ports);
	rt_put32(b + ACL_E + 0x98, e->fwd_enable);
	rt_put32(b + ACL_E + 0xd0, e->fwd_act);
	rt_put32(b + ACL_E + 0xd4, e->fwd_ports);
	rt_put32(b + ACL_E + 0xfc, e->valid);
}

static void acl_dec(const uint8_t *b, struct acl_entry *e)
{
	e->index = (uint32_t)b[ACL_E] << 8 | b[ACL_E + 1];
	e->active_ports = rt_be32(b + ACL_E + 0x84);
	e->fwd_enable = rt_be32(b + ACL_E + 0x98);
	e->fwd_act = rt_be32(b + ACL_E + 0xd0);
	e->fwd_ports = rt_be32(b + ACL_E + 0xd4);
	e->valid = rt_be32(b + ACL_E + 0xfc);
}

static int acl_get(const struct hw *h, uint32_t idx, struct acl_entry *e)
{
	uint8_t b[RT_BUF_MAX];
	struct acl_entry q;
	int rc;

	memset(e, 0, sizeof(*e));
	memset(&q, 0, sizeof(q));
	q.index = idx;
	acl_enc(b, RT_ACL_ENTRY_GET, &q);
	if ((rc = rt_do_get(&h->rt.ro, RT_ACL_ENTRY_GET, b)))
		return rc;
	acl_dec(b, e);
	return 0;
}

/* port 0's ACL state (rtk_acl_igrState_get): 0 or the error */
static int acl_state(const struct hw *h, uint32_t *st)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	*st = 0;
	rt_enc(b, RT_ACL_STATE_GET);
	rt_put32(b + 0x15c, RT_PORT_LAN);
	if ((rc = rt_do_get(&h->rt.ro, RT_ACL_STATE_GET, b)))
		return rc;
	*st = rt_be32(b + 0x164);
	return 0;
}

static int pvid_get(const struct hw *h, int port, uint32_t *v)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	*v = 0;
	rt_enc_pvid_get(b, port);
	if ((rc = rt_do_get(&h->rt.ro, RT_PVID_GET, b)))
		return rc;
	*v = rt_dec_pvid(b);
	return 0;
}

static int pvid_set(const struct hw *h, int port, uint32_t v)
{
	uint8_t b[RT_BUF_MAX];

	rt_enc(b, RT_PVID_SET);
	rt_put32(b + 0x34, (uint32_t)port);
	rt_put32(b + 0x44, v);
	return rt_do_set(&h->rt, RT_PVID_SET, b);
}

static int vlan_en_get(const struct hw *h, uint32_t *v)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	*v = 0;
	rt_enc(b, RT_VLAN_EN_GET);
	if ((rc = rt_do_get(&h->rt.ro, RT_VLAN_EN_GET, b)))
		return rc;
	*v = rt_be32(b + 0x2c);
	return 0;
}

static int vlan_en_set(const struct hw *h, uint32_t v)
{
	uint8_t b[RT_BUF_MAX];

	rt_enc(b, RT_VLAN_EN_SET);
	rt_put32(b + 0x2c, v);
	return rt_do_set(&h->rt, RT_VLAN_EN_SET, b);
}

static int vlan_get(const struct hw *h, uint32_t vid, uint32_t *member, uint32_t *untag)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	*member = *untag = 0;
	rt_enc(b, RT_VLAN_PORT_GET);
	rt_put32(b, vid);
	if ((rc = rt_do_get(&h->rt.ro, RT_VLAN_PORT_GET, b)))
		return rc;
	*member = rt_be32(b + 0x10);
	*untag = rt_be32(b + 0x14);
	return 0;
}

static int vlan_set(const struct hw *h, uint32_t vid, uint32_t member, uint32_t untag)
{
	uint8_t b[RT_BUF_MAX];

	rt_enc(b, RT_VLAN_PORT_SET);
	rt_put32(b, vid);
	rt_put32(b + 0x18, member);
	rt_put32(b + 0x1c, untag);
	return rt_do_set(&h->rt, RT_VLAN_PORT_SET, b);
}

static int storm_get(const struct hw *h, int type, uint32_t *en)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	*en = 0;
	rt_enc_storm_port_get(b, RT_PORT_LAN, type);
	if ((rc = rt_do_get(&h->rt.ro, RT_STORM_PORT_GET, b)))
		return rc;
	*en = rt_dec_storm_port(b);
	return 0;
}

static int storm_set(const struct hw *h, int type, uint32_t en)
{
	uint8_t b[RT_BUF_MAX];

	rt_enc_storm_port_set(b, RT_PORT_LAN, type, (int)en);
	return rt_do_set(&h->rt, RT_STORM_PORT_SET, b);
}

static int rg_meter_get(const struct hw *h, uint32_t idx, uint32_t *rate, uint32_t *ifg)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	*rate = *ifg = 0;
	rt_enc(b, RT_RG_METER_GET);
	rt_put32(b, idx);
	if ((rc = rt_do_get(&h->rt.ro, RT_RG_METER_GET, b)))
		return rc;
	*rate = rt_be32(b + 4);
	*ifg = rt_be32(b + 8);
	return 0;
}

static int rg_meter_set(const struct hw *h, uint32_t idx, uint32_t rate, uint32_t ifg)
{
	uint8_t b[RT_BUF_MAX];

	rt_enc_rg_meter(b, idx, rate, ifg);
	return rt_do_set(&h->rt, RT_RG_METER_SET, b);
}

/* ---- lines ---- */

static const char *rterr(int rc)
{
	static char b[48];

	return rt_strerr(rc, b, sizeof(b));
}

/* A ladder line: odi's log, and boot-<n>.log within the rate limit. */
static void say(struct ladder *l, FILE *o, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void say(struct ladder *l, FILE *o, const char *fmt, ...)
{
	char line[480];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	fprintf(o, "odi daemon: ladder: %s\n", line);
	while (l->tokens < LD_BURST && l->now - l->t_token >= LD_REFILL) {
		l->tokens++;
		l->t_token += LD_REFILL;
	}
	if (l->tokens >= LD_BURST)
		l->t_token = l->now;
	if (!l->tokens) {
		l->held++;
		return;
	}
	l->tokens--;
	if (l->held)
		dbg_note("ladder: %s (%u ladder line%s before it only in odi's log)", line, l->held,
			 l->held == 1 ? "" : "s");
	else
		dbg_note("ladder: %s", line);
	l->held = 0;
}

/* "<v>" or "?" */
static const char *num(long long v, char *b, size_t cap)
{
	if (v < 0)
		snprintf(b, cap, "?");
	else
		snprintf(b, cap, "%lld", v);
	return b;
}

static const char *u32s(int rc, uint32_t v, char *b, size_t cap)
{
	return num(rc ? -1 : (long long)v, b, cap);
}

/* ---- counters: /proc/net/snmp's ICMP echoes, eth0.2's packets ---- */

/* A value of the Icmp lines of /proc/net/snmp (a header line, then a
 * value line), -1 when unreadable. */
static long long icmp_field(const char *snmp, const char *name)
{
	const char *hdr = strstr(snmp, "Icmp: "), *val, *p, *q;
	size_t len = strlen(name);
	int col = 0, k;

	if (!hdr || !(val = strstr(hdr + 6, "Icmp: ")))
		return -1;
	for (p = hdr + 6; *p && *p != '\n'; col++) {
		while (*p == ' ')
			p++;
		q = p;
		while (*q && *q != ' ' && *q != '\n')
			q++;
		if ((size_t)(q - p) == len && !strncmp(p, name, len))
			break;
		p = q;
	}
	if (!*p || *p == '\n')
		return -1;
	for (p = val + 6, k = 0; k < col && *p && *p != '\n'; k++) {
		while (*p == ' ')
			p++;
		while (*p && *p != ' ' && *p != '\n')
			p++;
	}
	while (*p == ' ')
		p++;
	if (*p < '0' || *p > '9')
		return -1;
	return str_num(p, 0, 1LL << 62);
}

static long long file_num(const struct hw *h, const char *path)
{
	char b[32];
	long n = h->read_file(h->ctx, path, b, sizeof(b) - 1);

	if (n <= 0)
		return -1;
	b[n] = 0;
	if (b[0] < '0' || b[0] > '9')
		return -1;
	return str_num(b, 0, 1LL << 62);
}

static void counters(const struct hw *h, long long *echos, long long *replies, long long *rx,
		     long long *tx)
{
	static char snmp[4096];
	long n = h->read_file(h->ctx, "/proc/net/snmp", snmp, sizeof(snmp) - 1);

	snmp[n > 0 ? n : 0] = 0;
	*echos = icmp_field(snmp, "InEchos");
	*replies = icmp_field(snmp, "OutEchoReps");
	*rx = file_num(h, "/sys/class/net/eth0.2/statistics/rx_packets");
	*tx = file_num(h, "/sys/class/net/eth0.2/statistics/tx_packets");
}

/* ---- the steps: apply (1 changed, 0 nothing to change, -1 failed:
 * nothing changed, or it is undone) and undo; each describes the state
 * it touches into s ---- */

struct ctx {
	const struct hw *h;
	struct ladder *l;
	FILE *o;
	int skip_rg;
};

static void st_trap(const struct ctx *c, char *s, size_t cap)
{
	int p = mgmt_trap_present(c->h);

	snprintf(s, cap, "rg trap %s", p > 0 ? "present" : p ? "off or br0's MAC unknown" : "gone");
}

static int ap_trap(const struct ctx *c, char *before, char *after, size_t cap)
{
	int r;

	if (c->skip_rg) {
		snprintf(before, cap, "skip-rg: no RG");
		return 0;
	}
	st_trap(c, before, cap);
	if (mgmt_trap_present(c->h) != 0)
		return 0;
	r = mgmt_trap_check(c->h, c->o);
	st_trap(c, after, cap);
	c->l->sv.trap_added = r > 0;
	return r > 0 ? 1 : -1;
}

/* odi init's own rule: what it was meant to be; kept */
static void un_trap(const struct ctx *c, char *before, char *after, size_t cap)
{
	st_trap(c, before, cap);
	snprintf(after, cap, "kept (odi init's own rule)");
}

static void st_acl(const struct ctx *c, int32_t idx, char *s, size_t cap)
{
	struct acl_entry e;
	uint32_t st = 0;
	char a[16];
	int rc = acl_state(c->h, &st);

	if (idx < 0)
		snprintf(s, cap, "acl none; lan acl-state %s", u32s(rc, st, a, sizeof(a)));
	else if (acl_get(c->h, (uint32_t)idx, &e))
		snprintf(s, cap, "acl %d ?; lan acl-state %s", (int)idx, u32s(rc, st, a, sizeof(a)));
	else
		snprintf(s, cap, "acl %d valid=%u ports=0x%x fwd=%u act=%u to=0x%x; lan acl-state %s",
			 (int)idx, e.valid, e.active_ports, e.fwd_enable, e.fwd_act, e.fwd_ports,
			 u32s(rc, st, a, sizeof(a)));
}

static int ap_acl(const struct ctx *c, char *before, char *after, size_t cap)
{
	uint8_t b[RT_BUF_MAX];
	struct acl_entry e;
	uint32_t i;
	int rc = 0, used = 0;

	c->l->sv.acl_idx = -1;
	for (i = 0; i < LADDER_ACL_MAX; i++) {
		if ((rc = acl_get(c->h, i, &e)))
			break;
		if (!e.valid)
			break;
		used++;
	}
	if (rc || i == LADDER_ACL_MAX) {
		snprintf(before, cap, "%s", rc ? "acl unreadable" : "no free acl entry");
		snprintf(after, cap, "%s", rc ? rterr(rc) : "nothing added");
		return -1;
	}
	st_acl(c, (int32_t)i, before, cap);
	memset(&e, 0, sizeof(e));
	e.index = i;
	e.active_ports = LD_PORT_BIT(RT_PORT_LAN);
	e.fwd_enable = 1;
	e.fwd_act = ACL_ACT_TRAP;
	e.fwd_ports = LD_PORT_BIT(RT_PORT_CPU);
	e.valid = 1;
	/* the field, then the entry, in one buffer: the entry the field
	 * belongs to @0x30, the field @0x130 */
	acl_enc(b, RT_ACL_FIELD_ADD, &e);
	rt_put32(b + ACL_F, ACL_FIELD_DMAC);
	memcpy(b + ACL_F + 4, c->l->mac, 6);
	memset(b + ACL_F + 10, 0xff, 6);
	if (!(rc = rt_do_set(&c->h->rt, RT_ACL_FIELD_ADD, b))) {
		acl_enc(b, RT_ACL_ENTRY_ADD, &e);
		rt_put32(b + ACL_F, ACL_FIELD_DMAC);
		memcpy(b + ACL_F + 4, c->l->mac, 6);
		memset(b + ACL_F + 10, 0xff, 6);
		rc = rt_do_set(&c->h->rt, RT_ACL_ENTRY_ADD, b);
	}
	if (rc) {
		snprintf(after, cap, "%s, %d entries before it in use", rterr(rc), used);
		return -1;
	}
	c->l->sv.acl_idx = (int32_t)i;
	st_acl(c, (int32_t)i, after, cap);
	return 1;
}

static void un_acl(const struct ctx *c, char *before, char *after, size_t cap)
{
	uint8_t b[RT_BUF_MAX];
	int32_t idx = c->l->sv.acl_idx;
	int rc;

	st_acl(c, idx, before, cap);
	if (idx < 0)
		return;
	rt_enc(b, RT_ACL_ENTRY_DEL);
	rt_put32(b + 0x158, (uint32_t)idx);
	if ((rc = rt_do_set(&c->h->rt, RT_ACL_ENTRY_DEL, b)))
		snprintf(after, cap, "delete failed: %s", rterr(rc));
	else
		st_acl(c, idx, after, cap);
	c->l->sv.acl_idx = -1;
}

static int st_vlanoff(const struct ctx *c, char *s, size_t cap, uint32_t *en, uint32_t *lan,
		      uint32_t *cpu)
{
	char a[16], b[16], d[16];
	int r1 = vlan_en_get(c->h, en), r2 = pvid_get(c->h, RT_PORT_LAN, lan),
	    r3 = pvid_get(c->h, RT_PORT_CPU, cpu);

	snprintf(s, cap, "vlan-function=%s pvid lan=%s cpu=%s", u32s(r1, *en, a, sizeof(a)),
		 u32s(r2, *lan, b, sizeof(b)), u32s(r3, *cpu, d, sizeof(d)));
	return r1 || r2 || r3;
}

static int ap_vlanoff(const struct ctx *c, char *before, char *after, size_t cap)
{
	struct ld_save *v = &c->l->sv;
	uint32_t en, lan, cpu;
	int rc;

	if (st_vlanoff(c, before, cap, &v->vlan_en, &v->pvid_lan, &v->pvid_cpu))
		return -1;
	if (!v->vlan_en && !v->pvid_lan && !v->pvid_cpu)
		return 0;
	/* off first: PVID 0 with the VLAN function on is a lockout */
	rc = vlan_en_set(c->h, 0);
	if (!rc)
		rc = pvid_set(c->h, RT_PORT_LAN, 0);
	if (!rc)
		rc = pvid_set(c->h, RT_PORT_CPU, 0);
	(void)st_vlanoff(c, after, cap, &en, &lan, &cpu);
	return rc ? -1 : 1;
}

static void un_vlanoff(const struct ctx *c, char *before, char *after, size_t cap)
{
	const struct ld_save *v = &c->l->sv;
	uint32_t en, lan, cpu;

	(void)st_vlanoff(c, before, cap, &en, &lan, &cpu);
	/* the PVIDs back before the VLAN function goes on */
	(void)pvid_set(c->h, RT_PORT_LAN, v->pvid_lan);
	(void)pvid_set(c->h, RT_PORT_CPU, v->pvid_cpu);
	(void)vlan_en_set(c->h, v->vlan_en);
	(void)st_vlanoff(c, after, cap, &en, &lan, &cpu);
}

static int st_4009(const struct ctx *c, char *s, size_t cap, uint32_t *member, uint32_t *untag)
{
	int rc = vlan_get(c->h, 4009, member, untag);

	if (rc)
		snprintf(s, cap, "vlan 4009 ?(%s)", rterr(rc));
	else
		snprintf(s, cap, "vlan 4009 member=0x%x untag=0x%x", *member, *untag);
	return rc;
}

static int ap_4009(const struct ctx *c, char *before, char *after, size_t cap)
{
	struct ld_save *v = &c->l->sv;
	uint32_t m, u, want_m, want_u;
	int rc;

	if (st_4009(c, before, cap, &v->member, &v->untag))
		return -1;
	want_m = v->member | LD_PORT_BIT(RT_PORT_LAN) | LD_PORT_BIT(RT_PORT_CPU);
	want_u = v->untag | LD_PORT_BIT(RT_PORT_LAN);
	if (want_m == v->member && want_u == v->untag)
		return 0;
	rc = vlan_set(c->h, 4009, want_m, want_u);
	(void)st_4009(c, after, cap, &m, &u);
	return rc ? -1 : 1;
}

static void un_4009(const struct ctx *c, char *before, char *after, size_t cap)
{
	uint32_t m, u;

	(void)st_4009(c, before, cap, &m, &u);
	(void)vlan_set(c->h, 4009, c->l->sv.member, c->l->sv.untag);
	(void)st_4009(c, after, cap, &m, &u);
}

static int st_pvid(const struct ctx *c, char *s, size_t cap, uint32_t *lan)
{
	char a[16];
	int rc = pvid_get(c->h, RT_PORT_LAN, lan);

	snprintf(s, cap, "pvid lan=%s", u32s(rc, *lan, a, sizeof(a)));
	return rc;
}

static int ap_pvid(const struct ctx *c, char *before, char *after, size_t cap)
{
	uint32_t lan;
	int rc;

	if (st_pvid(c, before, cap, &c->l->sv.pvid_lan))
		return -1;
	if (c->l->sv.pvid_lan == LD_PVID_LAN_4009)
		return 0;
	rc = pvid_set(c->h, RT_PORT_LAN, LD_PVID_LAN_4009);
	(void)st_pvid(c, after, cap, &lan);
	return rc ? -1 : 1;
}

static void un_pvid(const struct ctx *c, char *before, char *after, size_t cap)
{
	uint32_t lan;

	(void)st_pvid(c, before, cap, &lan);
	(void)pvid_set(c->h, RT_PORT_LAN, c->l->sv.pvid_lan);
	(void)st_pvid(c, after, cap, &lan);
}

/* "storm lan uc=1 umc=1 mc=0 bc=1; rg meters at 0: 15 30" (or "none");
 * with v, port 0's enables and the meters at rate 0 go there. */
static int st_meters(const struct ctx *c, char *s, size_t cap, struct ld_save *v)
{
	uint32_t en, rate, ifg, i;
	size_t o;
	int t, bad = 0, rc, k;

	o = (size_t)snprintf(s, cap, "storm lan");
	for (t = 0; t < 4; t++) {
		char a[16];

		rc = storm_get(c->h, t, &en);
		bad |= rc != 0;
		if (v)
			v->storm[t] = rc ? 0 : en;
		if (o < cap)
			o += (size_t)snprintf(s + o, cap - o, " %s=%s", storm_name[t],
					      u32s(rc, en, a, sizeof(a)));
	}
	if (v)
		v->nmeters = 0;
	if (c->skip_rg) {
		if (o < cap)
			snprintf(s + o, cap - o, "; rg meters: skip-rg");
		return bad;
	}
	if (o < cap)
		o += (size_t)snprintf(s + o, cap - o, "; rg meters at 0:");
	for (i = 0, k = 0; i < LADDER_RG_METERS; i++) {
		if (rg_meter_get(c->h, i, &rate, &ifg) || rate)
			continue;
		k++;
		if (v) {
			v->meter[v->nmeters] = i;
			v->ifg[v->nmeters++] = ifg;
		}
		if (o < cap)
			o += (size_t)snprintf(s + o, cap - o, " %u", i);
	}
	if (!k && o < cap)
		snprintf(s + o, cap - o, " none");
	return bad;
}

static int ap_meters(const struct ctx *c, char *before, char *after, size_t cap)
{
	struct ld_save *v = &c->l->sv;
	unsigned k;
	int t, rc = 0, any = 0;

	if (st_meters(c, before, cap, v))
		return -1;
	for (t = 0; t < 4; t++)
		if (v->storm[t]) {
			any = 1;
			rc |= storm_set(c->h, t, 0);
		}
	for (k = 0; k < v->nmeters; k++) {
		any = 1;
		rc |= rg_meter_set(c->h, v->meter[k], LD_RG_RATE_MAX, v->ifg[k]);
	}
	if (!any)
		return 0;
	(void)st_meters(c, after, cap, NULL);
	return rc ? -1 : 1;
}

static void un_meters(const struct ctx *c, char *before, char *after, size_t cap)
{
	const struct ld_save *v = &c->l->sv;
	unsigned k;
	int t;

	(void)st_meters(c, before, cap, NULL);
	for (t = 0; t < 4; t++)
		if (v->storm[t])
			(void)storm_set(c->h, t, v->storm[t]);
	for (k = 0; k < v->nmeters; k++)
		(void)rg_meter_set(c->h, v->meter[k], 0, v->ifg[k]);
	(void)st_meters(c, after, cap, NULL);
}

static int (*const apply[LADDER_STEPS])(const struct ctx *, char *, char *,
					size_t) = { ap_trap, ap_acl,  ap_vlanoff,
						    ap_4009, ap_pvid, ap_meters };
static void (*const undo[LADDER_STEPS])(const struct ctx *, char *, char *,
					size_t) = { un_trap, un_acl,  un_vlanoff,
						    un_4009, un_pvid, un_meters };

/* ---- the ladder ---- */

void ladder_init(struct ladder *l)
{
	memset(l, 0, sizeof(*l));
	l->st = LD_WAIT_O5;
	l->tokens = LD_BURST;
	l->last_echos = -1;
	l->sv.acl_idx = -1;
}

static int no_ladder(void)
{
	char p[512];
	struct stat st;

	snprintf(p, sizeof(p), "%s/" DBG_DIR "/no-ladder", odi_path(P_CFGDIR));
	return stat(p, &st) == 0;
}

/* br0's frames since the last pass: unicast to its MAC counted, the rest
 * as other; a br0 that cannot be read is said once. */
static unsigned frames(const struct hw *h, struct ladder *l, FILE *o)
{
	unsigned char f[14];
	unsigned n = 0;
	long r;
	int k, host;

	if (!l->have_mac) {
		char s[32];

		r = h->read_file(h->ctx, "/sys/class/net/br0/address", s, sizeof(s) - 1);
		if (r < 17)
			return 0;
		s[17] = 0;
		if (parse_mac(s, l->mac))
			return 0;
		l->have_mac = 1;
	}
	for (k = 0; k < 256; k++) {
		host = 0;
		r = h->frame_recv(h->ctx, "br0", f, sizeof(f), &host);
		if (r < 0 && !l->br0_err) {
			l->br0_err = 1;
			say(l, o, "br0 unreadable (%s): only ICMP echo requests count",
			    strerror((int)-r));
		}
		if (r <= 0)
			break;
		if (host && r >= 6 && !memcmp(f, l->mac, 6))
			n++;
		else
			l->other++;
	}
	return n;
}

/* Put steps in place from l->step on, until one changes something (and
 * is then given LADDER_WAIT s) or none is left. */
static void next_step(const struct ctx *c)
{
	struct ladder *l = c->l;
	char before[LD_STATE], after[LD_STATE];
	int r;

	for (; l->step < LADDER_STEPS; l->step++) {
		before[0] = after[0] = 0;
		r = apply[l->step](c, before, after, sizeof(before));
		if (r == 0) {
			say(l, c->o, "step %d %s: %s, nothing to change", l->step + 1,
			    step_name[l->step], before);
			continue;
		}
		if (r < 0) {
			say(l, c->o, "step %d %s failed: before %s; after %s", l->step + 1,
			    step_name[l->step], before, after);
			continue;
		}
		say(l, c->o, "step %d %s: before %s; after %s", l->step + 1, step_name[l->step],
		    before, after);
		l->st = LD_STEP;
		l->t_step = l->now;
		l->uni = 0;
		counters(c->h, &l->echos, &l->replies, &l->rx, &l->tx);
		return;
	}
	say(l, c->o, "no step restored management; each was undone");
	l->st = LD_DONE;
}

static void undo_step(const struct ctx *c)
{
	char before[LD_STATE], after[LD_STATE];

	before[0] = after[0] = 0;
	undo[c->l->step](c, before, after, sizeof(before));
	say(c->l, c->o, "step %d %s undone: before %s; after %s", c->l->step + 1,
	    step_name[c->l->step], before, after);
}

/* The step in place has had its LADDER_WAIT s. */
static void judge(const struct ctx *c)
{
	struct ladder *l = c->l;
	long long e, r, rx, tx;
	char a[8][24];
	int ok;

	counters(c->h, &e, &r, &rx, &tx);
	ok = l->uni > 0 || (l->echos >= 0 && e > l->echos);
	say(l, c->o,
	    "step %d %s: %u unicast to br0 in %d s (%s); icmp InEchos %s->%s OutEchoReps "
	    "%s->%s; eth0.2 rx %s->%s tx %s->%s",
	    l->step + 1, step_name[l->step], l->uni, l->now - l->t_step, ok ? "resumed" : "none",
	    num(l->echos, a[0], 24), num(e, a[1], 24), num(l->replies, a[2], 24), num(r, a[3], 24),
	    num(l->rx, a[4], 24), num(rx, a[5], 24), num(l->tx, a[6], 24), num(tx, a[7], 24));
	if (ok) {
		say(l, c->o, "step %d restored management", l->step + 1);
		l->st = LD_DONE;
		return;
	}
	undo_step(c);
	l->step++;
	l->st = LD_WATCH; /* next_step sets LD_STEP again */
	next_step(c);
}

void ladder_pass(const struct hw *h, struct ladder *l, int locked, FILE *o)
{
	struct ctx c;
	long long e, r, rx, tx;
	uint32_t pon;
	unsigned got;

	l->now++;
	if (l->st == LD_DONE || l->st == LD_OFF)
		return;
	c.h = h;
	c.l = l;
	c.o = o;
	c.skip_rg = dbg_skip_rg();
	if (no_ladder()) {
		if (l->st == LD_STEP) {
			if (!locked)
				return;
			undo_step(&c);
		}
		say(l, o, "off (odi-debug/no-ladder)");
		l->st = LD_OFF;
		return;
	}
	got = frames(h, l, o);
	/* an echo request that reached the stack is unicast that got
	 * through, even if br0's small receive queue lost the frame */
	counters(h, &e, &r, &rx, &tx);
	if (e >= 0 && l->last_echos >= 0 && e > l->last_echos)
		got++;
	if (e >= 0)
		l->last_echos = e;
	if (got) {
		l->last_uni = l->now;
		l->seen = 1;
		if (l->st == LD_STEP)
			l->uni += got;
	}
	if (!locked)
		return;
	switch (l->st) {
	case LD_WAIT_O5:
		if (rt_pon_status(&h->rt.ro, &pon) || pon != 5)
			break;
		l->t5 = l->now;
		l->st = LD_WATCH;
		say(l, o, "O5; watching unicast to br0 from O5+%d s (%s so far)", LADDER_AFTER_O5,
		    l->seen ? "seen" : "none");
		break;
	case LD_WATCH:
		if (l->now - l->t5 < LADDER_AFTER_O5 || !l->seen ||
		    l->now - l->last_uni < LADDER_QUIET)
			break;
		say(l, o,
		    "management lost at O5+%d s: no unicast to br0 for %d s (%lu other frame%s); "
		    "trying the steps",
		    l->now - l->t5, l->now - l->last_uni, l->other, l->other == 1 ? "" : "s");
		l->other = 0;
		l->step = 0;
		next_step(&c);
		break;
	case LD_STEP:
		if (l->now - l->t_step >= LADDER_WAIT)
			judge(&c);
		break;
	default: break;
	}
}
