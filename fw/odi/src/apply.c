/* Apply planning and the backends; see apply.h. */
#include "apply.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "boot.h"
#include "dbg.h"
#include "extvlan.h"
#include "omci.h"
#include "util.h"

void plan_build(const struct cfg *from, const struct cfg *to, struct plan *p)
{
	int k;

	memset(p, 0, sizeof(*p));
	for (k = 0; k < reg_nkeys; k++) {
		const struct key *kd = &reg_keys[k];

		if (cfg_key_equal(from, to, k))
			continue;
		p->keys[p->n++] = k;
		p->backends |= 1u << kd->backend;
		if (kd->aclass == AC_REBOOT)
			p->reboot = 1;
		if (kd->flags & KF_CONFIRM)
			p->confirm = 1;
		if (!strncmp(kd->path, "identity.mac", 12))
			p->mac = 1;
	}
	p->unknown = !cfg_unknown_equal(from, to);
}

/* Storm types odi manages, in rtk_rate_storm_group_t order. */
static const struct {
	int type;
	const char *key;
} storm_keys[] = {
	{ RT_STORM_UNKNOWN_UC, "switch.storm_control.unknown_unicast" },
	{ RT_STORM_UNKNOWN_MC, "switch.storm_control.unknown_multicast" },
	{ RT_STORM_MC, "switch.storm_control.multicast" },
	{ RT_STORM_BC, "switch.storm_control.broadcast" },
};
#define NSTORM 4

static int rtfail(FILE *out, const char *what, int rc)
{
	char e[48];

	fprintf(out, "  %s failed: %s\n", what, rt_strerr(rc, e, sizeof(e)));
	return -1;
}

static int port_listed(const struct cfg *c, const char *name)
{
	int k = K("switch.storm_control.ports");
	unsigned i;

	for (i = 0; i < cfg_list_n(c, k); i++)
		if (!strcmp(cfg_list_item(c, k, i), name))
			return 1;
	return 0;
}

static const struct {
	int port;
	const char *name;
} storm_ports[] = {
	{ RT_PORT_LAN, "lan" },
	{ RT_PORT_PON, "pon" },
};
#define NSTORMPORT 2

/* The storm plan: per type its rate (0 = off) and meter index, and the
 * distinct rates, one shared meter each, from METER_STORM_TOP down (the
 * meter map, apply.h). -1 if the switch has fewer meters than the map. */
struct storm_plan {
	uint32_t rate[NSTORM], mrate[NSTORM], nmeter;
	int midx[NSTORM], mode;
};

static int storm_plan(const struct cfg *c, uint32_t meters, struct storm_plan *s)
{
	int t, m;

	memset(s, 0, sizeof(*s));
	s->mode = !strcmp(cfg_str(c, K("switch.storm_control.unit")), "pps");
	for (t = 0; t < NSTORM; t++) {
		s->rate[t] = (uint32_t)cfg_int(c, K(storm_keys[t].key));
		s->midx[t] = -1;
		if (!s->rate[t])
			continue;
		for (m = 0; m < (int)s->nmeter && s->mrate[m] != s->rate[t]; m++)
			;
		if (m == (int)s->nmeter)
			s->mrate[s->nmeter++] = s->rate[t];
		s->midx[t] = METER_STORM_TOP - m;
	}
	return meters <= METER_OMCI || meters > 1024 ? -1 : 0;
}

/* As stock libmib RTK_Setup_Storm_Control, generalised to one shared
 * meter per distinct rate (storm_plan): meter mode, then rate (stock's
 * order, 0x2dabc then 0x2dad4, and pf_rg's: the switch's rate set scales
 * the rate by the meter's mode at that moment, rate >> 3 in bit mode, and
 * a mode set never rescales it), then per port the meter index and the
 * enable. Port 1 is left alone. Not the global
 * per-type enable (rtk_rate_stormControlEnable_set) stock also writes:
 * on the RTL9602C it does nothing (the SDK's dal sets nothing and its
 * get reports every type on; RG never calls it on this chip), so only
 * the ports' enables, their meter indexes and the meters count. */
int apply_storm(const struct cfg *c, const struct rtio_rw *rt, FILE *out)
{
	struct storm_plan s;
	uint32_t meters;
	uint8_t buf[RT_BUF_MAX];
	int t, m, p, rc;

	if ((rc = rt_meters(&rt->ro, &meters)))
		return rtfail(out, "reading the meter count", rc);
	if (storm_plan(c, meters, &s)) {
		fprintf(out, "  storm control needs %d shared meters, the switch reports %u\n",
			METER_OMCI + 1, meters);
		return -1;
	}
	for (m = 0; m < (int)s.nmeter; m++) {
		int idx = METER_STORM_TOP - m;

		rt_enc_meter_mode_set(buf, idx, s.mode);
		if ((rc = rt_do_set(rt, RT_METER_MODE_SET, buf)))
			return rtfail(out, "rtk_rate_shareMeterMode_set", rc);
		rt_enc_meter_set(buf, idx, s.mrate[m], 0);
		if ((rc = rt_do_set(rt, RT_METER_SET, buf)))
			return rtfail(out, "rtk_rate_shareMeter_set", rc);
	}
	for (p = 0; p < NSTORMPORT; p++) {
		int listed = port_listed(c, storm_ports[p].name);

		for (t = 0; t < NSTORM; t++) {
			int on = listed && s.rate[t];

			if (on) {
				rt_enc_storm_idx_set(buf, storm_ports[p].port, storm_keys[t].type,
						     s.midx[t]);
				if ((rc = rt_do_set(rt, RT_STORM_IDX_SET, buf)))
					return rtfail(out, "rtk_rate_stormControlMeterIdx_set", rc);
			}
			rt_enc_storm_port_set(buf, storm_ports[p].port, storm_keys[t].type, on);
			if ((rc = rt_do_set(rt, RT_STORM_PORT_SET, buf)))
				return rtfail(out, "rtk_rate_stormControlPortEnable_set", rc);
		}
	}
	fprintf(out, "  storm control set (%u meter%s)\n", s.nmeter, s.nmeter == 1 ? "" : "s");
	return 0;
}

/* What apply_storm wrote and the switch no longer holds: each port/type
 * enable, the meter index of each enabled one, and each meter's rate and
 * mode. A rate in kbps (bit mode) is held in steps of 8 kbps (the switch
 * keeps rate >> 3 and reads back the stored value * 8), so it is compared
 * as the switch holds it. OMCI changes
 * these: Calix's Dot1RateLimiter becomes RG storm control with its own
 * share meter, rate CIR (0 kbps on that OLT), on the LAN port. */
int storm_drift(const struct cfg *c, const struct rtio *ro)
{
	struct storm_plan s;
	uint32_t meters, rate, ifg;
	uint8_t buf[RT_BUF_MAX];
	int p, t, m, n = 0;

	if (rt_meters(ro, &meters) || storm_plan(c, meters, &s))
		return -1;
	for (p = 0; p < NSTORMPORT; p++) {
		int listed = port_listed(c, storm_ports[p].name);

		for (t = 0; t < NSTORM; t++) {
			int on = listed && s.rate[t];

			rt_enc_storm_port_get(buf, storm_ports[p].port, storm_keys[t].type);
			if (rt_do_get(ro, RT_STORM_PORT_GET, buf))
				return -1;
			n += (rt_dec_storm_port(buf) != 0) != on;
			if (!on)
				continue;
			rt_enc_storm_idx_get(buf, storm_ports[p].port, storm_keys[t].type);
			if (rt_do_get(ro, RT_STORM_IDX_GET, buf))
				return -1;
			n += rt_dec_storm_idx(buf) != (uint32_t)s.midx[t];
		}
	}
	for (m = 0; m < (int)s.nmeter; m++) {
		rt_enc_meter_get(buf, METER_STORM_TOP - m);
		if (rt_do_get(ro, RT_METER_GET, buf))
			return -1;
		rt_dec_meter(buf, &rate, &ifg);
		n += rate != (s.mode ? s.mrate[m] : s.mrate[m] & ~7u);
		rt_enc_meter_mode_get(buf, METER_STORM_TOP - m);
		if (rt_do_get(ro, RT_METER_MODE_GET, buf))
			return -1;
		n += rt_dec_meter_mode(buf) != (uint32_t)s.mode;
	}
	return n;
}

/* rtk_switch_maxPktLenByPort_set once per length profile: the 9602C
 * has two, one for the PON port and one every other port shares (LAN,
 * port 1 and the CPU port), so the set on the LAN port is the length of
 * all three (dal_rtl9602c_switch_maxPktLenByPort_set: stock librtk's
 * copy, 4528c, writes the port's profile and points the port at it;
 * _maxPktLen_swap, 45074, flips every port's choice at once, so the
 * split stays PON against the rest). The
 * design named maxPktLenLinkSpeed_set, but diag answers "Not support"
 * for the link-speed form on this chip and uses ByPort. */
int apply_maxframe(const struct cfg *c, const struct rtio_rw *rt, FILE *out)
{
	uint32_t len = (uint32_t)cfg_int(c, K("switch.max_frame"));
	uint8_t buf[RT_BUF_MAX];
	int rc;

	rt_enc_maxpkt_set(buf, RT_PORT_LAN, len);
	if ((rc = rt_do_set(rt, RT_MAXPKT_SET, buf)))
		return rtfail(out, "rtk_switch_maxPktLenByPort_set (lan: the non-PON profile)", rc);
	rt_enc_maxpkt_set(buf, RT_PORT_PON, len);
	if ((rc = rt_do_set(rt, RT_MAXPKT_SET, buf)))
		return rtfail(out, "rtk_switch_maxPktLenByPort_set (pon: the PON profile)", rc);
	fprintf(out, "  max frame %u: the PON profile and the one lan, port 1 and cpu share\n", len);
	return 0;
}

static int l2_differs(const struct cfg *from, const struct cfg *to, const char *key)
{
	return !from || !cfg_key_equal(from, to, K(key));
}

/* The chip's own ageing (0.1 s) and flush enable, from P_L2CHIP. */
static int l2_chip(uint32_t *aging, uint32_t *flush, FILE *out)
{
	FILE *f = fopen(odi_path(P_L2CHIP), "r");
	char line[32], *p = NULL, *e = NULL;
	int n = 0;

	if (f) {
		if (fgets(line, sizeof(line), f)) {
			*aging = (uint32_t)strtoul(line, &p, 10);
			*flush = (uint32_t)strtoul(p, &e, 10);
			n = p != line && e != p && *e == '\n' ? 2 : 0;
		}
		fclose(f);
	}
	if (n != 2)
		fprintf(out,
			"  the chip's own MAC table values were not read at boot (%s); "
			"a reboot returns to them\n",
			odi_path(P_L2CHIP));
	return n == 2 ? 0 : -1;
}

int apply_l2(const struct cfg *from, const struct cfg *to, const struct rtio_rw *rt, FILE *out)
{
	long long age = cfg_int(to, K("switch.aging"));
	long long lim = cfg_int(to, K("switch.learning_limit"));
	int act = enum_index(en_limit_action, cfg_str(to, K("switch.learning_limit_action")));
	int fl = enum_index(en_chip_onoff, cfg_str(to, K("switch.flush_on_link_down")));
	uint8_t buf[RT_BUF_MAX];
	uint32_t chip_age = 0, chip_flush = 0, max;
	char rec[32];
	int rc, n;

	if (!from) {
		rt_enc(buf, RT_L2_AGING_GET);
		if ((rc = rt_do_get(&rt->ro, RT_L2_AGING_GET, buf)))
			return rtfail(out, "rtk_l2_aging_get", rc);
		chip_age = rt_dec_l2_aging(buf);
		rt_enc(buf, RT_L2_FLUSH_GET);
		if ((rc = rt_do_get(&rt->ro, RT_L2_FLUSH_GET, buf)))
			return rtfail(out, "rtk_l2_flushLinkDownPortAddrEnable_get", rc);
		chip_flush = rt_dec_l2_flush(buf);
		n = snprintf(rec, sizeof(rec), "%u %u\n", chip_age, chip_flush);
		if (atomic_write(odi_path(P_L2CHIP), rec, (size_t)n) < 0) {
			fprintf(out, "  %s: %s\n", odi_path(P_L2CHIP), strerror(errno));
			return -1;
		}
	}
	if (l2_differs(from, to, "switch.aging") && (from || age)) {
		if (!age && l2_chip(&chip_age, &chip_flush, out))
			return -1;
		rt_enc_l2_aging_set(buf, age ? (uint32_t)age * 10 : chip_age);
		if ((rc = rt_do_set(rt, RT_L2_AGING_SET, buf)))
			return rtfail(out, "rtk_l2_aging_set", rc);
		if (age)
			fprintf(out, "  MAC ageing %lld s\n", age);
		else
			fprintf(out, "  MAC ageing back to the chip's own\n");
	}
	/* the action matters only under a limit */
	if ((l2_differs(from, to, "switch.learning_limit") ||
	     (lim && l2_differs(from, to, "switch.learning_limit_action"))) &&
	    (from || lim)) {
		max = (uint32_t)lim;
		if (!lim) { /* unlimited, as OMCI sets it: the chip maximum, forward */
			rt_enc(buf, RT_DEVINFO);
			if ((rc = rt_do_get(&rt->ro, RT_DEVINFO, buf)))
				return rtfail(out, "rtk_switch_deviceInfo_get", rc);
			max = rt_dec_devinfo_learn_max(buf);
			if (!max || max > 65535) {
				fprintf(out,
					"  the chip's learning maximum reads %u: "
					"learning limit left as it is\n",
					max);
				return -1;
			}
			act = RT_LIMACT_FORWARD;
		}
		rt_enc_l2_limit_set(buf, RT_PORT_LAN, max);
		if ((rc = rt_do_set(rt, RT_L2_LIMIT_SET, buf)))
			return rtfail(out, "rtk_l2_portLimitLearningCnt_set", rc);
		rt_enc_l2_limact_set(buf, RT_PORT_LAN, act);
		if ((rc = rt_do_set(rt, RT_L2_LIMACT_SET, buf)))
			return rtfail(out, "rtk_l2_portLimitLearningCntAction_set", rc);
		if (lim)
			fprintf(out, "  learning limit %lld on lan, then %s\n", lim,
				en_limit_action[act]);
		else
			fprintf(out, "  learning limit off on lan (chip maximum %u)\n", max);
	}
	if (l2_differs(from, to, "switch.flush_on_link_down") && (from || fl)) {
		if (!fl && l2_chip(&chip_age, &chip_flush, out))
			return -1;
		rt_enc_l2_flush_set(buf, fl ? fl == 1 : (int)chip_flush);
		if ((rc = rt_do_set(rt, RT_L2_FLUSH_SET, buf)))
			return rtfail(out, "rtk_l2_flushLinkDownPortAddrEnable_set", rc);
		fprintf(out, "  flush on link down %s\n",
			cfg_str(to, K("switch.flush_on_link_down")));
	}
	return 0;
}

int port_forced(const struct cfg *c)
{
	return strcmp(cfg_str(c, K("host.speed")), "auto") ||
	       strcmp(cfg_str(c, K("host.duplex")), "auto") ||
	       strcmp(cfg_str(c, K("host.flow_control")), "auto");
}

/* host.speed/duplex/flow_control: all auto = the MAC is not forced
 * (stock never forces it); otherwise read-modify-write of the forced
 * ability (as the 2C3 diag's `port set mac-force` does), link up and
 * no N-way, then force on. */
int apply_port(const struct cfg *c, const struct rtio_rw *rt, FILE *out)
{
	static const uint32_t speeds[] = { RT_SPEED_1000, RT_SPEED_1000, RT_SPEED_100, RT_SPEED_10 };
	const char *fc = cfg_str(c, K("host.flow_control"));
	uint8_t buf[RT_BUF_MAX];
	struct rt_macab m;
	int rc, sp;

	if (!port_forced(c)) {
		rt_enc_macforce_st_set(buf, RT_PORT_LAN, 0);
		if ((rc = rt_do_set(rt, RT_MACFORCE_ST_SET, buf)))
			return rtfail(out, "rtk_port_macForceAbilityState_set", rc);
		fprintf(out, "  host port not forced (auto)\n");
		return 0;
	}
	rt_enc_macforce_get(buf, RT_PORT_LAN);
	if ((rc = rt_do_get(&rt->ro, RT_MACFORCE_GET, buf)))
		return rtfail(out, "rtk_port_macForceAbility_get", rc);
	rt_dec_macforce(buf, &m);
	sp = enum_index(en_host_speed, cfg_str(c, K("host.speed")));
	m.w[RT_MA_SPEED] = speeds[sp < 0 ? 0 : sp];
	m.w[RT_MA_DUPLEX] = strcmp(cfg_str(c, K("host.duplex")), "half") != 0;
	if (strcmp(fc, "auto"))
		m.w[RT_MA_TXFC] = m.w[RT_MA_RXFC] = !strcmp(fc, "on");
	m.w[RT_MA_LINK] = 1;
	m.w[RT_MA_NWAY] = 0;
	rt_enc_macforce_set(buf, RT_PORT_LAN, &m);
	if ((rc = rt_do_set(rt, RT_MACFORCE_SET, buf)))
		return rtfail(out, "rtk_port_macForceAbility_set", rc);
	rt_enc_macforce_st_set(buf, RT_PORT_LAN, 1);
	if ((rc = rt_do_set(rt, RT_MACFORCE_ST_SET, buf)))
		return rtfail(out, "rtk_port_macForceAbilityState_set", rc);
	fprintf(out, "  host port forced: %s Mb/s %s duplex, pause %s (ABI unverified)\n",
		sp <= 1 ? "1000" : en_host_speed[sp], m.w[RT_MA_DUPLEX] ? "full" : "half",
		m.w[RT_MA_TXFC] ? "on" : "off");
	return 0;
}

int l2_drift(const struct cfg *c, const struct rtio *ro)
{
	long long age = cfg_int(c, K("switch.aging"));
	long long lim = cfg_int(c, K("switch.learning_limit"));
	int act = enum_index(en_limit_action, cfg_str(c, K("switch.learning_limit_action")));
	int fl = enum_index(en_chip_onoff, cfg_str(c, K("switch.flush_on_link_down")));
	uint8_t buf[RT_BUF_MAX];
	int n = 0;

	if (age) {
		rt_enc(buf, RT_L2_AGING_GET);
		if (rt_do_get(ro, RT_L2_AGING_GET, buf))
			return -1;
		n += rt_dec_l2_aging(buf) != (uint32_t)age * 10;
	}
	if (lim) {
		rt_enc_l2_limit_get(buf, RT_L2_LIMIT_GET, RT_PORT_LAN);
		if (rt_do_get(ro, RT_L2_LIMIT_GET, buf))
			return -1;
		n += rt_dec_l2_limit(buf) != (uint32_t)lim;
		rt_enc_l2_limit_get(buf, RT_L2_LIMACT_GET, RT_PORT_LAN);
		if (rt_do_get(ro, RT_L2_LIMACT_GET, buf))
			return -1;
		n += rt_dec_l2_limact(buf) != (uint32_t)act;
	}
	if (fl) {
		rt_enc(buf, RT_L2_FLUSH_GET);
		if (rt_do_get(ro, RT_L2_FLUSH_GET, buf))
			return -1;
		n += rt_dec_l2_flush(buf) != (uint32_t)(fl == 1);
	}
	return n;
}

/* management.extra_addresses: untagged aliases br0:0..3, like stock's
 * second LAN address (LAN_IP_ADDR2). The old ones go first, then every
 * new one is set again: mgmt_set may have cleared br0's addresses. */
static int apply_extra_addrs(const struct cfg *from, const struct cfg *to, const struct hw *hw,
			     FILE *out)
{
	int k = K("management.extra_addresses");
	char ifn[16], err[160];
	unsigned long a;
	unsigned i;
	int p;

	for (i = 0; i < cfg_list_n(from, k); i++) {
		snprintf(ifn, sizeof(ifn), "br0:%u", i);
		if (hw->addr_alias(hw->ctx, ifn, 0, 0, err, sizeof(err))) {
			fprintf(out, "  management: %s\n", err);
			return -1;
		}
	}
	for (i = 0; i < cfg_list_n(to, k); i++) {
		snprintf(ifn, sizeof(ifn), "br0:%u", i);
		if (parse_cidr(cfg_list_item(to, k, i), &a, &p)) {
			fprintf(out, "  management.extra_addresses is invalid\n");
			return -1;
		}
		if (hw->addr_alias(hw->ctx, ifn, a, p, err, sizeof(err))) {
			fprintf(out, "  management: %s\n", err);
			return -1;
		}
		fprintf(out, "  extra address %s on %s\n", cfg_list_item(to, k, i), ifn);
	}
	return 0;
}

int apply_mgmt(const struct cfg *from, const struct cfg *to, const struct hw *hw, FILE *out)
{
	struct mgmt m;
	char err[160];

	memset(&m, 0, sizeof(m));
	m.ifname = "br0";
	m.vlan = (int)cfg_int(to, K("management.vlan"));
	m.old_vlan = (int)cfg_int(from, K("management.vlan"));
	if (parse_cidr(cfg_str(to, K("management.address")), &m.addr, &m.prefix)) {
		fprintf(out, "  management.address is invalid\n");
		return -1;
	}
	if (*cfg_str(to, K("management.gateway")))
		parse_ipv4(cfg_str(to, K("management.gateway")), &m.gateway);
	if (hw->mgmt_set(hw->ctx, &m, err, sizeof(err))) {
		fprintf(out, "  management: %s\n", err);
		return -1;
	}
	fprintf(out, "  management %s on br0%s%.0d\n", cfg_str(to, K("management.address")),
		m.vlan ? "." : "", m.vlan);
	return apply_extra_addrs(from, to, hw, out) ? -1 : 0;
}

int apply_sshkeys(const struct cfg *c, FILE *out)
{
	static char buf[CFG_POOL + 4096];
	int k = K("ssh.authorized_keys");
	size_t o = 0, j;
	unsigned i, keys, baked = 0;
	FILE *f;

	if ((f = fopen(odi_path(P_BAKED_KEYS), "r"))) {
		o = fread(buf, 1, 4096, f);
		fclose(f);
		if (o && buf[o - 1] != '\n')
			buf[o++] = '\n';
	}
	/* a baked key is a line that is neither blank nor a comment */
	for (j = 0; j < o; j++)
		if ((j == 0 || buf[j - 1] == '\n') && buf[j] != '\n' && buf[j] != '#')
			baked++;
	for (i = 0; i < cfg_list_n(c, k); i++) {
		const char *s = cfg_list_item(c, k, i);
		size_t n = strlen(s);

		if (o + n + 1 > sizeof(buf)) {
			fprintf(out, "  authorized_keys too large\n");
			return -1;
		}
		memcpy(buf + o, s, n);
		o += n;
		buf[o++] = '\n';
	}
	if (ensure_dir(odi_path(P_RUNDIR)) || atomic_write(odi_path(P_AUTHKEYS), buf, o) < 0) {
		fprintf(out, "  %s: %s\n", odi_path(P_AUTHKEYS), strerror(errno));
		return -1;
	}
	keys = baked + cfg_list_n(c, k);
	fprintf(out, "  %u authorized key%s written (%u baked, %u from ssh.authorized_keys)\n",
		keys, keys == 1 ? "" : "s", baked, cfg_list_n(c, k));
	return 0;
}

/* A copy someone marked "# DEBUG_MODE=<non-zero>" is kept, as stock
 * runomci.sh does. */
static int debug_copy(int which)
{
	char line[128];
	const char *p;
	FILE *f = fopen(odi_path(which), "r");
	int keep = 0;

	if (!f)
		return 0;
	while (!keep && fgets(line, sizeof(line), f))
		if ((p = strstr(line, "DEBUG_MODE=")))
			keep = p[11] && p[11] != '0' && p[11] != '\n';
	fclose(f);
	return keep;
}

/* write 0: only check that the rendered file fits */
static int put_file(int which, const char *data, size_t n, int write, FILE *out)
{
	if (write && debug_copy(which)) {
		fprintf(out, "  %s has DEBUG_MODE set: kept\n", odi_path(which));
		return 0;
	}
	if (n == (size_t)-1) {
		fprintf(out, "  %s: too large\n", odi_path(which));
		return -1;
	}
	if (write && atomic_write(odi_path(which), data, n) < 0) {
		fprintf(out, "  %s: %s\n", odi_path(which), strerror(errno));
		return -1;
	}
	return 0;
}

static int omci_files(const struct cfg *c, const struct hw *hw, int write, FILE *out)
{
	/* the image's file (8 KB on stock) plus up to 32 lines of 160 */
	static char buf[12288 + 32 * 168];
	enum { IMG_MAX = 12288 };
	int bad = put_file(P_OMCI_OPT, buf, omci_render_opt(c, buf, sizeof(buf)), write, out) != 0;
	long n = hw->read_file(hw->ctx, ODI_OMCI_MIB_IMAGE, buf, IMG_MAX);

	if (n < 0 || n == IMG_MAX) {
		fprintf(out, "  %s: %s\n", ODI_OMCI_MIB_IMAGE,
			n < 0 ? strerror((int)-n) : "too large");
		return -1;
	}
	bad += put_file(P_OMCI_MIB, buf, omci_render_mib(c, buf, (size_t)n, sizeof(buf)), write,
			out) != 0;
	return bad ? -1 : 0;
}

int apply_omci_files(const struct cfg *c, const struct hw *hw, FILE *out)
{
	return omci_files(c, hw, 1, out);
}

int apply_omci(const struct cfg *c, const struct hw *hw, FILE *out)
{
	struct omci_argv a;
	char err[160];
	int bad;

	if (apply_omci_files(c, hw, out))
		return -1;
	if (omci_build_argv(c, &a, err, sizeof(err))) {
		fprintf(out, "  omci_app: %s\n", err);
		return -1;
	}
	/* a failure is said; omci_app still restarts */
	bad = (ev_sync(c, hw, "  ", out) != 0) + (rl_sync(hw, "  ", out) != 0);
	if (hw->omci_restart(hw->ctx, a.argv, err, sizeof(err))) {
		fprintf(out, "  omci_app restart failed: %s\n", err);
		return -1;
	}
	fprintf(out, "  omci_app restarted\n");
	return bad ? -1 : 0;
}

int apply_omci_next_boot(const struct cfg *c, const struct hw *hw, FILE *out)
{
	struct omci_argv a;
	char err[160];

	if (omci_files(c, hw, 0, out))
		return -1;
	if (omci_build_argv(c, &a, err, sizeof(err))) {
		fprintf(out, "  omci_app: %s\n", err);
		return -1;
	}
	fprintf(out, "  omci_app: takes effect at the next boot\n");
	return 0;
}

int apply_run(const struct plan *p, const struct cfg *from, const struct cfg *to,
	      const struct hw *hw, FILE *out)
{
	int bad = 0;

#define HAS(b) (p->backends & (1u << (b)))
	if (HAS(BK_STORM))
		bad += apply_storm(to, &hw->rt, out) != 0;
	if (HAS(BK_MAXFRAME))
		bad += apply_maxframe(to, &hw->rt, out) != 0;
	if (HAS(BK_L2))
		bad += apply_l2(from, to, &hw->rt, out) != 0;
	if (HAS(BK_PORT))
		bad += apply_port(to, &hw->rt, out) != 0;
	if (HAS(BK_SSHKEYS))
		bad += apply_sshkeys(to, out) != 0;
	if (HAS(BK_MGMT)) {
		/* the RG LAN interfaces, then br0, as odi init orders them;
		 * not for management.gateway alone. br0's MAC (identity.mac)
		 * changes only at a boot, so the management trap stays. */
		if (!cfg_key_equal(from, to, K("management.address")) ||
		    !cfg_key_equal(from, to, K("management.vlan")) ||
		    !cfg_key_equal(from, to, K("management.extra_addresses"))) {
#ifdef ODI_DEBUG
			/* skip-rg: odi init made no RG calls (boot.c) */
			if (dbg_skip_rg())
				fprintf(out,
					"  debug: skip-rg: the RG LAN interfaces left alone\n");
			else
#endif
				bad += rg_lan_set(hw, to, NULL, "  ", out) != 0;
		}
		bad += apply_mgmt(from, to, hw, out) != 0;
	}
	/* a check only: stock never restarts omci_app and reads its
	 * settings at boot; odi init writes the files then */
	if (HAS(BK_OMCI))
		bad += apply_omci_next_boot(to, hw, out) != 0;
	if (HAS(BK_DAEMON))
		fprintf(out, "  odi daemon picks up the change on its next pass\n");
	if (HAS(BK_BOOT))
		fprintf(out, "  takes effect at the next boot\n");
#undef HAS
	return bad;
}
