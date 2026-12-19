/* The management pins; see pin.h. */
#include "pin.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cfg.h"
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

uint32_t pin_svc_vid(const struct cfg *c)
{
	long long v;

	if (!c || strcmp(cfg_str(c, K("vlan.mode")), "pvid"))
		return 0;
	v = cfg_int(c, K("vlan.vid"));
	return v > 0 && v <= 4095 ? (uint32_t)v : 0;
}

uint32_t pin_svc_applied(void)
{
	static struct cfg c;
	char e[160];

	if (cfg_load_file(&c, odi_path(P_APPLIED), NULL, e, sizeof(e)) ||
	    cfg_validate(&c, e, sizeof(e)))
		return 0;
	return pin_svc_vid(&c);
}

/* Whether vids[k] (k 0: 4009, k 1: the LAN PVID) gets pins: a real VLAN,
 * the PVID only when it is not 4009 again and not svc, the VLAN the PON
 * carries in vlan.mode pvid (pf_rg's, never odi's to claim). */
static int pinned(const uint32_t *vids, int k, uint32_t svc)
{
	uint32_t vid = vids[k];

	return vid && vid <= 4095 && !(k && (vid == PIN_LAN_VLAN || vid == svc));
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

int pin_l2(const struct hw *h, uint32_t pvid, uint32_t svc, const char *pfx, FILE *o, char *what,
	   size_t cap)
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
		if (!pinned(vids, k, svc))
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

/* A count kept in a run directory file (which: P_ARPFAIL, P_BRREADD). */
static int count_get(int which)
{
	char b[24];
	FILE *f = fopen(odi_path(which), "r");
	int n = 0;

	if (!f)
		return 0;
	if (fgets(b, sizeof(b), f))
		n = (int)str_num(b, 0, 1000000000);
	fclose(f);
	return n;
}

/* The count one up; the new count. */
static int count_up(int which)
{
	char num[24];
	int n = count_get(which) + 1;
	int k = snprintf(num, sizeof(num), "%d\n", n);

	if (!ensure_dir(odi_path(P_RUNDIR)))
		(void)atomic_write(odi_path(which), num, (size_t)k);
	return n;
}

int pin_arp_fails(void)
{
	return count_get(P_ARPFAIL);
}

static void arp_failed(void)
{
	(void)count_up(P_ARPFAIL);
}

int pin_port_readds(void)
{
	return count_get(P_BRREADD);
}

int pin_port_present(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx)
{
	char b[16];

	return read_file(ctx, "/sys/class/net/br0/brif/" PIN_PORT "/port_no", b, sizeof(b)) > 0;
}

/* eth0.2's interface flags (sysfs, "0x1103"): 0 and *fl, or -1. */
static int port_flags(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		      unsigned long *fl)
{
	char b[24], *end;
	long n = read_file(ctx, "/sys/class/net/" PIN_PORT "/flags", b, sizeof(b) - 1);

	if (n <= 0)
		return -1;
	b[n] = 0;
	*fl = strtoul(b, &end, 16);
	return end == b ? -1 : 0;
}

/* eth0.2's part in br0 in the debug image's field names (debug.sh's
 * 1 s lines: "br0 ports=N eth0.2 brport=yes promisc=yes"): "brport=yes
 * promisc=yes", each no, or ? when the flags are unreadable. */
static void port_fields(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
			char *s, size_t cap)
{
	unsigned long fl;
	int f = port_flags(read_file, ctx, &fl);

	snprintf(s, cap, "brport=%s promisc=%s", pin_port_present(read_file, ctx) ? "yes" : "no",
		 f              ? "?"
		 : (fl & 0x100) ? "yes"
				: "no"); /* 0x100 IFF_PROMISC */
}

static void fmt_mac(const unsigned char m[6], char *s, size_t cap)
{
	snprintf(s, cap, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* Seconds since boot (CLOCK_MONOTONIC: the kernel's uptime on the
 * stick, which has no suspend), as "160.42". */
static void fmt_uptime(char *s, size_t cap)
{
	long long ms = mono_ms();

	snprintf(s, cap, "%lld.%02lld", ms / 1000, ms % 1000 / 10);
}

/* br0's MAC back on eth0.2 when it differs (a line either way). */
static void port_mac(const struct hw *h, const unsigned char br[6], const char *pfx, FILE *o)
{
	unsigned char m[6];
	char s[32], a[24], b[24], e[96];
	long n = h->read_file(h->ctx, "/sys/class/net/" PIN_PORT "/address", s, sizeof(s) - 1);

	if (n < 17)
		return;
	s[17] = 0;
	if (parse_mac(s, m) || !memcmp(m, br, 6))
		return;
	fmt_mac(m, a, sizeof(a));
	fmt_mac(br, b, sizeof(b));
	if (h->set_mac(h->ctx, PIN_PORT, br, e, sizeof(e)))
		fprintf(o, "%s" PIN_PORT "'s MAC %s is not br0's (%s): setting it failed: %s\n",
			pfx, a, b, e);
	else
		fprintf(o, "%s" PIN_PORT "'s MAC %s is not br0's (%s): set to br0's\n", pfx, a, b);
}

int pin_port(const struct hw *h, const char *pfx, FILE *o, int *fails)
{
	unsigned char br[6];
	unsigned long fl;
	char up[32], e[96], st[40];
	int have, n;

	if (pin_port_present(h->read_file, h->ctx))
		return 0;
	fmt_uptime(up, sizeof(up));
	if ((have = !pin_br0_mac(h->read_file, h->ctx, br)))
		port_mac(h, br, pfx, o);
	/* br0's MAC again too: a 2.6.30 bridge may take a port's */
	if (h->bridge(h->ctx, "br0", PIN_PORT, have ? br : NULL, e, sizeof(e))) {
		n = ++*fails;
		if (!(n & (n - 1)))
			fprintf(o,
				"%suptime %s s: " PIN_PORT " is not a port of br0 and could not be "
				"added back: %s (%d failed tr%s)\n",
				pfx, up, e, n, n == 1 ? "y" : "ies");
#ifdef ODI_DEBUG
		dbg_note("daemon: " PIN_PORT " is not a port of br0; adding it back failed: %s", e);
#endif
		return -1;
	}
	*fails = 0;
	n = count_up(P_BRREADD);
	port_fields(h->read_file, h->ctx, st, sizeof(st));
	fprintf(o,
		"%suptime %s s: " PIN_PORT " had left br0 (OMCI set the UNI to bridged?); added it "
		"back (%d since boot): " PIN_PORT " %s\n",
		pfx, up, n, st);
#ifdef ODI_DEBUG
	dbg_note("daemon: " PIN_PORT " had left br0; added it back (%d since boot): " PIN_PORT
		 " %s",
		 n, st);
#endif
	if (!port_flags(h->read_file, h->ctx, &fl) && !(fl & 0x100)) /* IFF_PROMISC */
		fprintf(o, "%s" PIN_PORT " is back in br0 but not promiscuous (flags 0x%lx)\n", pfx,
			fl);
	return 1;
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

void pin_port_status(const struct hw_ro *h, FILE *out)
{
	unsigned long fl;
	char b[32], st[40];
	long n;

	port_fields(h->read_file, h->ctx, st, sizeof(st));
	fprintf(out, "pin br0 port " PIN_PORT ": %s (%s",
		pin_port_present(h->read_file, h->ctx) ? "ok" : "missing", st);
	if (!port_flags(h->read_file, h->ctx, &fl))
		fprintf(out, " flags=0x%lx", fl);
	fprintf(out, ", re-added %d times)\n", pin_port_readds());
	/* omci_app's mib_EthUni.so echoes the mask there and ignores the
	 * result; the 2IY3's kernel RG has no such entry (absent) */
	n = h->read_file(h->ctx, "/proc/rg/hybrid_pptp_portmask", b, sizeof(b) - 1);
	if (n == -ENOENT) {
		fprintf(out, "pin hybrid_pptp_portmask: absent\n");
		return;
	}
	if (n < 0) {
		fprintf(out, "pin hybrid_pptp_portmask: unreadable (%s)\n", strerror((int)-n));
		return;
	}
	b[n] = 0;
	b[strcspn(b, "\r\n")] = 0;
	fprintf(out, "pin hybrid_pptp_portmask: %s\n", b);
}

void pin_status(const struct hw_ro *h, uint32_t svc, FILE *out)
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
			if (!pinned(vids, k, svc))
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
static void summary_l2(const struct hw_ro *h, uint32_t svc, FILE *out)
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
		if (!pinned(vids, k, svc))
			continue;
		if (vlan_fid(&h->rt, vids[k], &fid))
			fid = 0;
		for (ivl = 1; ivl >= 0; ivl--, n++)
			ok += l2_find(&h->rt, mac, vids[k], fid, ivl, &u);
	}
	fprintf(out, "L2 %d of %d in VLAN %d", ok, n, PIN_LAN_VLAN);
	if (pvid && pvid == svc)
		fprintf(out, " (LAN PVID %u is the PON's VLAN: not pinned)", pvid);
	else if (pvid && pvid != PIN_LAN_VLAN && pvid <= 4095)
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

void pin_summary(const struct hw_ro *h, uint32_t svc, FILE *out)
{
	int n = pin_port_readds();

	fprintf(out, "%-12s", "mgmt pins");
	fprintf(out, "br0 port " PIN_PORT " %s",
		pin_port_present(h->read_file, h->ctx) ? "ok" : "missing");
	if (n > 0)
		fprintf(out, " (re-added %d time%s)", n, n == 1 ? "" : "s");
	fprintf(out, ", ");
	summary_l2(h, svc, out);
	summary_arp(h, out);
	fprintf(out, " (unverified)\n");
}
