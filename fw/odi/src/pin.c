/* The management pins; see pin.h. */
#include "pin.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "util.h"
#ifdef ODI_DEBUG
#include "dbg.h"
#endif

#define PIN_LAN (1u << RT_PORT_LAN)

#ifdef ODI_DEBUG
static int dbg_file_absent(const char *name)
{
	char p[320];
	struct stat st;

	snprintf(p, sizeof(p), "%s/odi-debug/%s", odi_path(P_CFGDIR), name);
	return stat(p, &st) != 0;
}
#endif

int pin_enabled(void)
{
#ifdef ODI_DEBUG
	return dbg_file_absent("no-l2pin");
#else
	return 1;
#endif
}

const char *pin_arp_off(void)
{
#ifdef ODI_DEBUG
	if (!dbg_file_absent("no-arp-copy"))
		return "odi-debug/no-arp-copy";
	if (dbg_skip_rg())
		return "odi-debug/skip-rg";
#endif
	return NULL;
}

int pin_br0_mac(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		unsigned char mac[6])
{
	char s[32];
	long n = read_file(ctx, "/sys/class/net/br0/address", s, sizeof(s) - 1);

	if (n < 17)
		return -1;
	s[17] = 0;
	return parse_mac(s, mac) ? -1 : 0;
}

int pin_lan_pvid(const struct rtio *rt, uint32_t *pvid)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	rt_enc_pvid_get(b, RT_PORT_LAN);
	if (!(rc = rt_do_get(rt, RT_PVID_GET, b)))
		*pvid = rt_dec_pvid(b);
	return rc;
}

/* The VLAN's FID (rtk_vlan_fid_get): 0 and *fid, or the error. */
static int vlan_fid(const struct rtio *rt, uint32_t vid, uint32_t *fid)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	rt_enc(b, RT_VLAN_FID_GET);
	rt_put32(b, vid);
	if (!(rc = rt_do_get(rt, RT_VLAN_FID_GET, b)))
		*fid = rt_be32(b + 8);
	return rc;
}

/* One pin's lookup: ivl by VLAN, else by FID. 1 it is there as a
 * static entry on the CPU port (*u what was found), 0 not. */
static int l2_find(const struct rtio *rt, const unsigned char mac[6], uint32_t vid, uint32_t fid,
		   int ivl, struct rt_l2_ucast *u)
{
	uint8_t b[RT_BUF_MAX];

	memset(u, 0, sizeof(*u));
	u->vid = vid;
	u->fid = fid;
	memcpy(u->mac, mac, 6);
	u->flags = ivl ? RT_L2_IVL : 0;
	rt_enc_l2_addr(b, RT_L2_ADDR_GET, u);
	if (rt_do_get(rt, RT_L2_ADDR_GET, b)) {
		memset(u, 0, sizeof(*u));
		return 0;
	}
	rt_dec_l2_addr(b, u);
	return u->port == RT_PORT_CPU && (u->flags & RT_L2_STATIC);
}

static int l2_add(const struct hw *h, const unsigned char mac[6], uint32_t vid, uint32_t fid, int ivl)
{
	struct rt_l2_ucast u;
	uint8_t b[RT_BUF_MAX];

	memset(&u, 0, sizeof(u));
	u.vid = vid;
	u.fid = fid;
	memcpy(u.mac, mac, 6);
	u.port = RT_PORT_CPU;
	u.flags = RT_L2_STATIC | (ivl ? RT_L2_IVL : 0);
	rt_enc_l2_addr(b, RT_L2_ADDR_ADD, &u);
	return rt_do_set(&h->rt, RT_L2_ADDR_ADD, b);
}

int pin_l2(const struct hw *h, uint32_t pvid, const char *pfx, FILE *o, char *what, size_t cap)
{
	const uint32_t vids[2] = { PIN_LAN_VLAN, pvid };
	uint32_t fid;
	unsigned char mac[6];
	struct rt_l2_ucast u;
	char e[48];
	size_t w = 0;
	int k, ivl, rc, added = 0, failed = 0;

	if (what && cap)
		what[0] = 0;
	if (pin_br0_mac(h->read_file, h->ctx, mac)) {
		fprintf(o, "%smanagement pin: br0's MAC unknown; failed\n", pfx);
		return -1;
	}
	for (k = 0; k < 2; k++) {
		uint32_t vid = vids[k];

		/* VLAN 0 is no VLAN (the VLAN function off, or forward all) */
		if (!vid || vid > 4095 || (k && vid == PIN_LAN_VLAN))
			continue;
		if (vlan_fid(&h->rt.ro, vid, &fid))
			fid = 0;
		if (what && w < cap)
			w += (size_t)snprintf(what + w, cap - w, "%s%u/fid %u", w ? ", " : "", vid,
					      fid);
		for (ivl = 1; ivl >= 0; ivl--) {
			if (l2_find(&h->rt.ro, mac, vid, fid, ivl, &u))
				continue;
			if ((rc = l2_add(h, mac, vid, fid, ivl))) {
				fprintf(o, "%smanagement pin: rtk_l2_addr_add VLAN %u %s %u failed: %s\n",
					pfx, vid, ivl ? "(IVL)" : "FID", ivl ? vid : fid,
					rt_strerr(rc, e, sizeof(e)));
				failed++;
				continue;
			}
			added++;
		}
	}
	if (what && w >= cap && cap)
		what[cap - 1] = 0;
	return failed ? -1 : added;
}

int32_t pin_rg_find(const struct rtio *rt, const struct rt_rg_acl *want)
{
	uint8_t buf[RT_BUF_MAX];
	struct rt_rg_acl a;
	int32_t idx = 0, got;
	int n;

	for (n = 0; n < PIN_RG_WALK; n++) {
		rt_enc_rg_acl_find(buf, idx);
		if (rt_do_get(rt, RT_RG_ACL_FIND, buf))
			return -1;
		if ((got = rt_dec_rg_acl_idx(buf)) < idx)
			return -1;
		rt_dec_rg_acl(buf, &a);
		if ((a.fields_lo & want->fields_lo) == want->fields_lo &&
		    a.port_mask == want->port_mask && a.action == want->action &&
		    (!(want->fields_lo & RT_ACL_F_ETHERTYPE) || a.ethertype == want->ethertype) &&
		    (!(want->fields_lo & RT_ACL_F_DMAC) || !memcmp(a.dmac, want->dmac, 6)))
			return got;
		if (!rt_walk_next(got, &idx))
			return -1;
	}
	return -1;
}

void pin_arp_rule(struct rt_rg_acl *a)
{
	memset(a, 0, sizeof(*a));
	a->fields_lo = RT_ACL_F_INGRESS_PORT | RT_ACL_F_ETHERTYPE;
	a->weight = PIN_ARP_WEIGHT;
	a->port_mask = PIN_LAN;
	a->ethertype = 0x0806;
	a->ethertype_mask = 0xffff;
	a->action = RT_ACL_TRAP_TO_PS;
}

int pin_arp_fails(void)
{
	char b[24];
	FILE *f = fopen(odi_path(P_ARPFAIL), "r");
	int n = 0;

	if (!f)
		return 0;
	if (fgets(b, sizeof(b), f))
		n = (int)str_num(b, 0, 1000000000);
	fclose(f);
	return n;
}

static void arp_failed(void)
{
	char num[24];
	int k = snprintf(num, sizeof(num), "%d\n", pin_arp_fails() + 1);

	if (!ensure_dir(odi_path(P_RUNDIR)))
		(void)atomic_write(odi_path(P_ARPFAIL), num, (size_t)k);
}

int pin_arp(const struct hw *h, int force, const char *pfx, FILE *o)
{
	uint8_t buf[RT_BUF_MAX];
	struct rt_rg_acl a;
	char e[48];
	int rc;

	pin_arp_rule(&a);
	if (!force && pin_rg_find(&h->rt.ro, &a) >= 0)
		return 0;
	rt_enc_rg_acl(buf, &a);
	if (!(rc = rt_do_rg(&h->rt, RT_RG_ACL_ADD, buf)))
		return 1;
	arp_failed();
	if (o)
		fprintf(o, "%sARP copy: rtk_rg_aclFilterAndQos_add failed: %s\n", pfx,
			rt_strerr(rc, e, sizeof(e)));
	return -1;
}

void pin_status(const struct hw_ro *h, FILE *out)
{
	uint32_t pvid = 0, vids[2], fid;
	struct rt_l2_ucast u;
	struct rt_rg_acl a;
	unsigned char mac[6];
	int k, ivl;
	int32_t idx;

#ifdef ODI_DEBUG
	const char *off = pin_arp_off();

	if (!pin_enabled())
		fprintf(out, "pin: off (odi-debug/no-l2pin)\n");
	if (off)
		fprintf(out, "pin arp: off (%s)\n", off);
#endif
	if (pin_br0_mac(h->read_file, h->ctx, mac)) {
		fprintf(out, "pin l2: br0's MAC unknown\n");
	} else {
		(void)pin_lan_pvid(&h->rt, &pvid);
		vids[0] = PIN_LAN_VLAN;
		vids[1] = pvid;
		for (k = 0; k < 2; k++) {
			if (!vids[k] || vids[k] > 4095 || (k && vids[k] == PIN_LAN_VLAN))
				continue;
			if (vlan_fid(&h->rt, vids[k], &fid))
				fid = 0;
			for (ivl = 1; ivl >= 0; ivl--) {
				int ok = l2_find(&h->rt, mac, vids[k], fid, ivl, &u);

				fprintf(out, "pin l2 vlan %u %s %u: %s", vids[k], ivl ? "ivl" : "fid",
					ivl ? vids[k] : fid, ok ? "ok" : "missing");
				if (u.port || u.flags || u.index)
					fprintf(out, " (port=%u flags=0x%x index=%u)", u.port,
						u.flags, u.index);
				fprintf(out, "\n");
			}
		}
	}
	pin_arp_rule(&a);
	idx = pin_rg_find(&h->rt, &a);
	if (idx < 0)
		fprintf(out, "pin arp: missing (%d failed adds)\n", pin_arp_fails());
	else
		fprintf(out, "pin arp rg-acl %d: ok (ports=0x%x ethertype=0x%x action=%u)\n",
			(int)idx, a.port_mask, a.ethertype, a.action);
}

/* pin_summary's L2 part */
static void summary_l2(const struct hw_ro *h, FILE *out)
{
	uint32_t pvid = 0, vids[2], fid;
	struct rt_l2_ucast u;
	unsigned char mac[6];
	int k, ivl, n = 0, ok = 0;

#ifdef ODI_DEBUG
	if (!pin_enabled()) {
		fprintf(out, "L2 off (odi-debug/no-l2pin)");
		return;
	}
#endif
	if (pin_br0_mac(h->read_file, h->ctx, mac)) {
		fprintf(out, "L2 ? (br0's MAC unknown)");
		return;
	}
	(void)pin_lan_pvid(&h->rt, &pvid);
	vids[0] = PIN_LAN_VLAN;
	vids[1] = pvid;
	for (k = 0; k < 2; k++) {
		if (!vids[k] || vids[k] > 4095 || (k && vids[k] == PIN_LAN_VLAN))
			continue;
		if (vlan_fid(&h->rt, vids[k], &fid))
			fid = 0;
		for (ivl = 1; ivl >= 0; ivl--, n++)
			ok += l2_find(&h->rt, mac, vids[k], fid, ivl, &u);
	}
	fprintf(out, "L2 %d of %d in VLAN %d", ok, n, PIN_LAN_VLAN);
	if (pvid && pvid != PIN_LAN_VLAN && pvid <= 4095)
		fprintf(out, " and %u (LAN PVID)", pvid);
}

/* pin_summary's ARP copy part */
static void summary_arp(const struct hw_ro *h, FILE *out)
{
	struct rt_rg_acl a;
	int32_t idx;
	int fails;

#ifdef ODI_DEBUG
	const char *off = pin_arp_off();

	if (off) {
		fprintf(out, ", ARP copy off (%s)", off);
		return;
	}
#endif
	pin_arp_rule(&a);
	if ((idx = pin_rg_find(&h->rt, &a)) < 0)
		fprintf(out, ", ARP copy missing");
	else
		fprintf(out, ", ARP copy RG ACL %d ok", (int)idx);
	if ((fails = pin_arp_fails()) > 0)
		fprintf(out, " (%d failed add%s)", fails, fails == 1 ? "" : "s");
}

void pin_summary(const struct hw_ro *h, FILE *out)
{
	fprintf(out, "%-12s", "mgmt pins");
	summary_l2(h, out);
	summary_arp(h, out);
	fprintf(out, " (unverified)\n");
}
