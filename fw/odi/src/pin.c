/* The management pins; see pin.h. */
#include "pin.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "util.h"

#define PIN_LAN (1u << RT_PORT_LAN)
#define PIN_CPU (1u << RT_PORT_CPU)

int pin_enabled(void)
{
#ifdef ODI_DEBUG
	char p[320];
	struct stat st;

	snprintf(p, sizeof(p), "%s/odi-debug/no-l2pin", odi_path(P_CFGDIR));
	return stat(p, &st) != 0;
#else
	return 1;
#endif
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

int pin_acl_free(const struct rtio *rt, int low)
{
	uint8_t b[RT_BUF_MAX];
	struct rt_acl_entry a;
	int k, best = -1;

	/* every index answers until past the chip's last */
	for (k = 0; k < RT_ACL_MAX; k++) {
		rt_enc_acl_get(b, (uint32_t)k);
		if (rt_do_get(rt, RT_ACL_ENTRY_GET, b))
			break;
		rt_dec_acl(b, &a);
		if (a.valid)
			continue;
		best = k;
		if (low)
			break;
	}
	return best;
}

int pin_acl_add(const struct rtio_rw *rt, const struct rt_acl_entry *a)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	rt_enc_acl(b, RT_ACL_FIELD_ADD, a);
	if ((rc = rt_do_set(rt, RT_ACL_FIELD_ADD, b)))
		return rc;
	return rt_do_set(rt, RT_ACL_ENTRY_ADD, b);
}

/* The ARP copy rule at index idx. */
static void arp_rule(struct rt_acl_entry *a, int idx)
{
	memset(a, 0, sizeof(*a));
	a->index = (uint32_t)idx;
	a->ports = PIN_LAN;
	a->fwd_en = 1;
	a->fwd_act = RT_ACL_FWD_COPY;
	a->fwd_ports = PIN_CPU;
	a->valid = 1;
	a->ftype = RT_ACLF_ETHERTYPE;
	a->fword = 0x0806;
	a->fword_mask = 0xffff;
}

/* The index odi put the rule at (run directory), or -1. */
static int arp_index(void)
{
	char b[16];
	FILE *f = fopen(odi_path(P_ARPACL), "r");
	int idx = -1;

	if (!f)
		return -1;
	if (fgets(b, sizeof(b), f))
		idx = (int)str_num(b, -1, RT_ACL_MAX - 1);
	fclose(f);
	return idx;
}

/* 1 the entry at idx is the ARP copy rule, 0 not (or unreadable); *got
 * what the read answered. */
static int arp_there(const struct rtio *rt, int idx, struct rt_acl_entry *got)
{
	uint8_t b[RT_BUF_MAX];
	struct rt_acl_entry want;

	memset(got, 0, sizeof(*got));
	if (idx < 0)
		return 0;
	rt_enc_acl_get(b, (uint32_t)idx);
	if (rt_do_get(rt, RT_ACL_ENTRY_GET, b))
		return 0;
	rt_dec_acl(b, got);
	arp_rule(&want, idx);
	return got->valid && got->ports == want.ports && got->fwd_en == want.fwd_en &&
	       got->fwd_act == want.fwd_act && got->fwd_ports == want.fwd_ports;
}

int pin_arp(const struct hw *h, const char *pfx, FILE *o)
{
	struct rt_acl_entry a;
	char e[48], num[16];
	int idx = arp_index(), rc, k;

	if (arp_there(&h->rt.ro, idx, &a))
		return 0;
	/* the highest free index, as the 2C3's omci_copyArpToCpu */
	if ((idx = pin_acl_free(&h->rt.ro, 0)) < 0) {
		fprintf(o, "%sARP copy: no free switch ACL entry; failed\n", pfx);
		return -1;
	}
	arp_rule(&a, idx);
	if ((rc = pin_acl_add(&h->rt, &a))) {
		fprintf(o, "%sARP copy: rtk_acl_igrRuleEntry_add %d failed: %s\n", pfx, idx,
			rt_strerr(rc, e, sizeof(e)));
		return -1;
	}
	k = snprintf(num, sizeof(num), "%d\n", idx);
	if (ensure_dir(odi_path(P_RUNDIR)) || atomic_write(odi_path(P_ARPACL), num, (size_t)k) < 0)
		fprintf(o, "%sARP copy: %s: %s\n", pfx, odi_path(P_ARPACL), strerror(errno));
	return 1;
}

void pin_status(const struct hw_ro *h, FILE *out)
{
	uint32_t pvid = 0, vids[2], fid;
	struct rt_l2_ucast u;
	struct rt_acl_entry a;
	unsigned char mac[6];
	int k, ivl, idx;

#ifdef ODI_DEBUG
	if (!pin_enabled())
		fprintf(out, "pin: off (odi-debug/no-l2pin)\n");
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
	idx = arp_index();
	if (idx < 0) {
		fprintf(out, "pin arp: none\n");
	} else {
		int ok = arp_there(&h->rt, idx, &a);

		fprintf(out, "pin arp acl %d: %s (valid=%u ports=0x%x act=%u to=0x%x)\n", idx,
			ok ? "ok" : "gone", a.valid, a.ports, a.fwd_act, a.fwd_ports);
	}
}

void pin_summary(const struct hw_ro *h, FILE *out)
{
	uint32_t pvid = 0, vids[2], fid;
	struct rt_l2_ucast u;
	struct rt_acl_entry a;
	unsigned char mac[6];
	int k, ivl, idx, n = 0, ok = 0;

	fprintf(out, "%-12s", "mgmt pins");
#ifdef ODI_DEBUG
	if (!pin_enabled()) {
		fprintf(out, "off (odi-debug/no-l2pin)\n");
		return;
	}
#endif
	if (pin_br0_mac(h->read_file, h->ctx, mac)) {
		fprintf(out, "L2 ? (br0's MAC unknown)");
	} else {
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
	idx = arp_index();
	if (idx < 0)
		fprintf(out, ", ARP copy none");
	else
		fprintf(out, ", ARP copy ACL %d %s", idx, arp_there(&h->rt, idx, &a) ? "ok" : "gone");
	fprintf(out, " (unverified)\n");
}
