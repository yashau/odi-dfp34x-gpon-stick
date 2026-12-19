/* `odi show` and `odi probe`; see show.h. Values that come from an
 * RTDRV call not yet verified on a stick are tagged [unverified]. */
#include "show.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "confirm.h"
#include "ctl.h"
#include "dns.h"
#include "extvlan.h"
#include "l2hint.h"
#include "apply.h"
#include "omci.h"
#include "pin.h"
#include "util.h"

#define UNV(c) (rt_calls[c].verified ? "" : "  [unverified]")

static const char *rterr(int rc)
{
	static char b[48];

	return rt_strerr(rc, b, sizeof(b));
}

static long read_text(const struct hw_ro *h, const char *path, char *buf, unsigned long cap)
{
	long n = h->read_file(h->ctx, path, buf, cap - 1);

	if (n < 0) {
		buf[0] = 0;
		return n;
	}
	buf[n] = 0;
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' '))
		buf[--n] = 0;
	return n;
}

int env_load(const struct hw_ro *h, struct envpair *ep)
{
	static char mtd[2048];
	static const char *const names[2] = { "\"env\"", "\"env2\"" };
	const char *line;
	int k;

	/* cppcheck-suppress ctunullpointerOutOfMemory ; callers pass a static or an mmap() checked
	 * against MAP_FAILED, which cppcheck models as a malloc that may return NULL */
	ep->found[0] = ep->found[1] = 0;
	ep->e[0].hdr = ep->e[1].hdr = 0;
	ep->pick = -1;
	if (read_text(h, "/proc/mtd", mtd, sizeof(mtd)) < 0)
		return -1;
	for (line = mtd; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
		unsigned long size;
		int idx;
		const char *nm;

		if (mtd_line(line, &idx, &size, &nm))
			continue;
		for (k = 0; k < 2; k++) {
			size_t nl = strlen(names[k]);
			char dev[24];
			long n;

			if (strncmp(nm, names[k], nl) || (nm[nl] != '\n' && nm[nl] != 0))
				continue;
			snprintf(dev, sizeof(dev), "/dev/mtd%d", idx);
			if (size > sizeof(ep->buf[k]))
				size = sizeof(ep->buf[k]);
			n = h->read_file(h->ctx, dev, (char *)ep->buf[k], size);
			if (n > 0) {
				ep->found[k] = 1;
				env_check(&ep->e[k], ep->buf[k], (size_t)n);
			}
		}
	}
	if (ep->e[0].hdr || ep->e[1].hdr)
		ep->pick = env_pick(&ep->e[0], &ep->e[1]);
	return 0;
}

static void alarms_line(const struct hw_ro *h, FILE *out)
{
	int t, any = 0, rc = 0;

	fprintf(out, "%-12s", "alarms");
	for (t = 1; t < 8; t++) {
		uint32_t st;

		if ((rc = rt_alarm(&h->rt, t, &st)))
			break;
		if (st) {
			fprintf(out, "%s%s", any ? " " : "", rt_alarm_names[t]);
			any = 1;
		}
	}
	if (rc)
		fprintf(out, "%s(%s)", any ? " " : "", rterr(rc));
	else if (!any)
		fprintf(out, "none");
	fprintf(out, "%s\n", UNV(RT_ALARM));
}

static void pon_lines(const struct hw_ro *h, FILE *out)
{
	uint32_t st, mode, sd, sync;
	char sn[13];
	int rc;

	if ((rc = rt_pon_status(&h->rt, &st)))
		fprintf(out, "%-12s(%s)\n", "pon", rterr(rc));
	else
		fprintf(out, "%-12s%s%s\n", "pon", st < 8 ? rt_pon_state_names[st] : "?",
			UNV(RT_PON_STATUS));
	alarms_line(h, out);
	if ((rc = rt_link(&h->rt, &mode, &sd, &sync)))
		fprintf(out, "%-12s(%s)\n", "pon link", rterr(rc));
	else
		fprintf(out, "%-12ssignal %s, sync %s (pon mode %u)%s\n", "pon link",
			sd ? "yes" : "no", sync ? "yes" : "no", mode, UNV(RT_LINK));
	if ((rc = rt_serial(&h->rt, sn)))
		fprintf(out, "%-12s(%s)\n", "serial", rterr(rc));
	else
		fprintf(out, "%-12s%s%s\n", "serial", sn, UNV(RT_SERIAL));
}

/* w: the label column's width */
static void optic_value(const struct hw_ro *h, int type, const char *label, int w, FILE *out)
{
	static const char *const unit[RT_TRCV_NTYPES] = { "", "", "C", "V", "mA", "dBm", "dBm" };
	uint8_t raw[24];
	double v;
	int rc;

	if ((rc = rt_trcv(&h->rt, type, raw))) {
		fprintf(out, "%-*s(%s)\n", w, label, rterr(rc));
		return;
	}
	if (type <= RT_TRCV_PART) {
		char s[25];
		int k;

		for (k = 0; k < 24; k++)
			s[k] = (char)(raw[k] >= 0x20 && raw[k] < 0x7f ? raw[k] : 0); /* ASCII */
		s[24] = 0;
		for (k = (int)strlen(s); k > 0 && s[k - 1] == ' '; k--)
			s[k - 1] = 0;
		fprintf(out, "%-*s%s%s\n", w, label, s, UNV(RT_TRCV));
		return;
	}
	if (type >= RT_TRCV_NTYPES || rt_trcv_value(type, raw, &v)) {
		fprintf(out, "%-*s(no scaling for type %d)\n", w, label, type);
		return;
	}
	fprintf(out, "%-*s%.2f %s  (raw %02x%02x)%s\n", w, label, v, unit[type], raw[0], raw[1],
		UNV(RT_TRCV));
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

size_t sfp_a0_parse(const char *s, size_t n, uint8_t *a0, size_t cap)
{
	size_t i, got = 0;

	for (i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];

		if ((c < 0x20 && c != '\t' && c != '\r' && c != '\n') || c >= 0x7f) {
			got = n < cap ? n : cap; /* not text: the bytes themselves */
			memcpy(a0, s, got);
			return got;
		}
	}
	for (i = 0; i < n && got < cap;) {
		size_t e = i, w;
		const char *c;

		while (e < n && s[e] != '\n')
			e++;
		if ((c = memchr(s + i, ':', e - i)))
			i = (size_t)(c - s) + 1;
		while (i < e && got < cap) {
			while (i < e && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r'))
				i++;
			for (w = i; w < e && s[w] != ' ' && s[w] != '\t' && s[w] != '\r'; w++)
				;
			if (w - i == 4 && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X'))
				i += 2;
			if (w - i != 2 || hexval(s[i]) < 0 || hexval(s[i + 1]) < 0)
				break;
			a0[got++] = (uint8_t)(hexval(s[i]) << 4 | hexval(s[i + 1]));
			i = w;
		}
		i = e + 1;
	}
	return got;
}

/* The vendor name (A0 bytes 20..35) and part number (40..55) the host
 * reads from the stick. */
static void host_a0_lines(const struct hw_ro *h, int w, FILE *out)
{
	static char buf[4096];
	static const struct {
		const char *label;
		int off;
	} f[] = { { "vendor", 20 }, { "part", 40 } };
	static const char unknown[] = "(/proc/lan_sds/eeprom: format not recognised)";
	uint8_t a0[96];
	char why[96], v[2][17];
	long n = h->read_file(h->ctx, "/proc/lan_sds/eeprom", buf, sizeof(buf));
	int k, i, bad = 1;

	snprintf(why, sizeof(why), "%s", unknown);
	if (n == 0) {
		/* a read gives nothing back: the driver printed the page to
		 * the kernel log, which odi daemon kept (l2hint.h) */
		FILE *lf = fopen(odi_path(P_EEPROMLOG), "r");

		snprintf(why, sizeof(why), "%s",
			 lf ? "(/proc/lan_sds/eeprom empty; the kernel log's copy: format not "
			      "recognised)"
			    : "(/proc/lan_sds/eeprom empty; odi daemon has not read the kernel "
			      "log's copy yet)");
		if (lf) {
			n = (long)fread(buf, 1, sizeof(buf), lf);
			fclose(lf);
		}
	}
	if (n < 0) {
		snprintf(why, sizeof(why), "(/proc/lan_sds/eeprom not readable: %s)",
			 strerror((int)-n));
	} else if (sfp_a0_parse(buf, (size_t)n, a0, sizeof(a0)) >= 56) {
		/* both fields printable ASCII, else the format is not this */
		bad = 0;
		for (k = 0; k < 2; k++) {
			for (i = 0; i < 16; i++) {
				uint8_t c = a0[f[k].off + i];

				if (c < 0x20 || c >= 0x7f)
					bad = 1;
				v[k][i] = (char)c;
			}
			v[k][16] = 0;
			for (i = 16; i > 0 && v[k][i - 1] == ' '; i--)
				v[k][i - 1] = 0;
		}
	}
	for (k = 0; k < 2; k++)
		fprintf(out, "%-*s%s\n", w, f[k].label, bad ? why : v[k]);
}

/* odi daemon's hold on the kernel's user app 5 (daemon.c pass_sfp_app);
 * nothing while the daemon has not run. */
static void sfp_app_line(FILE *out)
{
	FILE *f = fopen(odi_path(P_SFPAPP), "r");
	char line[64], *e;
	const char *p;
	long long count = 0, last = -1, err = 0;
	int ok = 0;

	if (!f)
		return;
	if (fgets(line, sizeof(line), f)) { /* "<count> <last> <errno>" */
		errno = 0;
		count = strtoll(line, &e, 10);
		ok = e != line;
		last = strtoll(p = e, &e, 10);
		ok = ok && e != p;
		err = strtoll(p = e, &e, 10);
		ok = ok && e != p && !errno && count >= 0 && err >= 0 && err < 4096;
	}
	fclose(f);
	if (!ok)
		fprintf(out, "%-12s(%s unreadable)\n", "sfp app", odi_path(P_SFPAPP));
	else if (err)
		fprintf(out, "%-12snot registered: %s\n", "sfp app", strerror((int)err));
	else if (!count)
		fprintf(out, "%-12sregistered, nothing from the kernel yet\n", "sfp app");
	else
		fprintf(out, "%-12s%lld message%s for stock sfpapp dropped (last command %lld)\n",
			"sfp app", count, count == 1 ? "" : "s", last);
}

static void banks_line(const struct hw_ro *h, FILE *out)
{
	static struct envpair ep;
	const struct envblob *e;
	const char *v;
	static const char *const keys[] = { "sw_active",   "sw_commit",   "sw_tryactive",
					    "sw_version0", "sw_version1", NULL };
	int k;

	if (env_load(h, &ep) || ep.pick < 0) {
		fprintf(out, "%-12s(U-Boot environment not readable)\n", "banks");
		return;
	}
	e = &ep.e[ep.pick];
	fprintf(out, "%-12s", "banks");
	for (k = 0; keys[k]; k++) {
		v = env_get(e, keys[k]);
		fprintf(out, "%s%s=%s", k ? " " : "", keys[k], v ? v : "-");
	}
	fprintf(out, "  [env layout unverified]\n");
}

static void confirm_line(FILE *out)
{
	char buf[256];
	FILE *f = fopen(odi_path(P_STATE), "r");
	long long deadline = 0;
	int armed = 0;

	if (!f)
		f = fopen(odi_path(P_MARKER), "r");
	if (!f)
		return;
	while (fgets(buf, sizeof(buf), f)) {
		if (!strncmp(buf, "state=", 6) && strncmp(buf + 6, "idle", 4))
			armed = buf[6] == 'a' ? 1 : 2;
		if (!strncmp(buf, "deadline=", 9))
			deadline = str_num(buf + 9, LLONG_MIN, LLONG_MAX);
	}
	fclose(f);
	if (!armed)
		return;
	fprintf(out, "%-12s%s, %lld s left: odi config confirm, or it rolls back\n", "confirm",
		armed == 1 ? "armed" : "trial boot", deadline - mono_now());
}

void show_reboot_line(FILE *out)
{
	int keys[REG_MAX], n = reboot_pending(keys), i;

	if (n <= 0)
		return;
	fprintf(out, "%-12sneeded for: ", "reboot");
	for (i = 0; i < n; i++)
		fprintf(out, "%s ", reg_keys[keys[i]].path);
	fprintf(out, "\n");
}

/* MAC table: ageing, the LAN port's learning limit, flush on link down.
 * A limit at the chip maximum is how the chip (and OMCI) says none. */
static void mac_table_line(const struct hw_ro *h, FILE *out)
{
	static uint8_t b[RT_BUF_MAX];
	uint32_t max = 0, lim;
	int rc;

	fprintf(out, "%-12s", "mac table");
	rt_enc(b, RT_L2_AGING_GET);
	if ((rc = rt_do_get(&h->rt, RT_L2_AGING_GET, b)))
		fprintf(out, "ageing %s", rterr(rc));
	else
		fprintf(out, "ageing %u.%u s", rt_dec_l2_aging(b) / 10, rt_dec_l2_aging(b) % 10);
	rt_enc(b, RT_DEVINFO);
	if (!rt_do_get(&h->rt, RT_DEVINFO, b))
		max = rt_dec_devinfo_learn_max(b);
	rt_enc_l2_limit_get(b, RT_L2_LIMIT_GET, RT_PORT_LAN);
	if ((rc = rt_do_get(&h->rt, RT_L2_LIMIT_GET, b)))
		fprintf(out, ", learning limit %s", rterr(rc));
	else if ((lim = rt_dec_l2_limit(b)) == max)
		fprintf(out, ", learning limit none");
	else {
		fprintf(out, ", learning limit %u", lim);
		rt_enc_l2_limit_get(b, RT_L2_LIMACT_GET, RT_PORT_LAN);
		if (!rt_do_get(&h->rt, RT_L2_LIMACT_GET, b))
			fprintf(out, " then %s",
				rt_dec_l2_limact(b) < 3 ? en_limit_action[rt_dec_l2_limact(b)]
							: "copy");
	}
	rt_enc(b, RT_L2_FLUSH_GET);
	if ((rc = rt_do_get(&h->rt, RT_L2_FLUSH_GET, b)))
		fprintf(out, ", flush on link down %s", rterr(rc));
	else
		fprintf(out, ", flush on link down %s", rt_dec_l2_flush(b) ? "on" : "off");
	fprintf(out, "%s\n", UNV(RT_L2_AGING_GET));
}

/* The host port MAC: forced or not, and the forced ability. */
static void host_port_line(const struct hw_ro *h, FILE *out)
{
	static const char *const speed[] = { "10", "100", "1000", "500", "10000", "2500" };
	uint8_t b[RT_BUF_MAX];
	struct rt_macab m;
	int rc;

	rt_enc_macforce_st_get(b, RT_PORT_LAN);
	if ((rc = rt_do_get(&h->rt, RT_MACFORCE_ST_GET, b))) {
		fprintf(out, "%-12s(%s)\n", "host port", rterr(rc));
		return;
	}
	if (!rt_dec_macforce_st(b)) {
		fprintf(out, "%-12snot forced%s\n", "host port", UNV(RT_MACFORCE_ST_GET));
		return;
	}
	rt_enc_macforce_get(b, RT_PORT_LAN);
	if ((rc = rt_do_get(&h->rt, RT_MACFORCE_GET, b))) {
		fprintf(out, "%-12sforced (%s)\n", "host port", rterr(rc));
		return;
	}
	rt_dec_macforce(b, &m);
	fprintf(out, "%-12sforced %s Mb/s %s duplex, pause tx %s rx %s, link %s%s\n", "host port",
		m.w[RT_MA_SPEED] < 6 ? speed[m.w[RT_MA_SPEED]] : "?",
		m.w[RT_MA_DUPLEX] ? "full" : "half", m.w[RT_MA_TXFC] ? "on" : "off",
		m.w[RT_MA_RXFC] ? "on" : "off", m.w[RT_MA_LINK] ? "up" : "down",
		UNV(RT_MACFORCE_GET));
}

int show_status(const struct hw_ro *h, const struct cfg *applied, FILE *out)
{
	char buf[128];
	int pid;

	pon_lines(h, out);
	optic_value(h, RT_TRCV_RXPWR, "rx power", 12, out);
	optic_value(h, RT_TRCV_TXPWR, "tx power", 12, out);
	if (read_text(h, "/proc/lan_sds/lan_sds_cfg", buf, sizeof(buf)) < 0)
		snprintf(buf, sizeof(buf), "(not readable)");
	fprintf(out, "%-12s%s (configured %s)\n", "host serdes", buf,
		cfg_str(applied, K("host.sds_mode")));
	host_port_line(h, out);
	fprintf(out, "%-12s%s", "management", cfg_str(applied, K("management.address")));
	if (cfg_int(applied, K("management.vlan")))
		fprintf(out, " on br0.%lld\n", cfg_int(applied, K("management.vlan")));
	else
		fprintf(out, " on br0\n");
	mac_table_line(h, out);
	pin_summary(h, pin_svc_vid(applied), out);
	snprintf(buf, sizeof(buf), "%-12s%s: ", "vlan", cfg_str(applied, K("vlan.mode")));
	l2_hint(buf, out);
	fprintf(out, "%-12sattach: ", "ext-vlan");
	ev_state(h, applied, out);
	fprintf(out, "%-12s", "rate-limit");
	rl_state(h, out);
	fprintf(out, "%-12s", "pf_rg");
	rg_state(h, out);
	sfp_app_line(out);
	pid = h->find_pid(h->ctx, "omci_app");
	if (pid)
		fprintf(out, "%-12srunning (pid %d)\n", "omci_app", pid);
	else
		fprintf(out, "%-12snot running\n", "omci_app");
	banks_line(h, out);
	confirm_line(out);
	show_reboot_line(out);
	return 0;
}

int show_identity(const struct hw_ro *h, const struct cfg *c, FILE *out)
{
	static const char *const keys[] = { "identity.gpon_sn",
					    "identity.vendor_id",
					    "identity.ploam_password",
					    "identity.loid",
					    "identity.loid_password",
					    "identity.hw_serial",
					    "identity.onu_model",
					    "identity.hw_version",
					    "identity.vendor_product_code",
					    "identity.manufacturer",
					    "identity.mac",
					    "identity.mac_key",
					    NULL };
	char v[160], sn[13];
	int k, rc;

	for (k = 0; keys[k]; k++) {
		cfg_fmt(c, K(keys[k]), 0, v, sizeof(v));
		fprintf(out, "%-30s%s\n", keys[k] + 9, v);
	}
	if ((rc = rt_serial(&h->rt, sn)))
		fprintf(out, "%-30s(%s)\n", "serial in the PON MAC", rterr(rc));
	else
		fprintf(out, "%-30s%s%s\n", "serial in the PON MAC", sn, UNV(RT_SERIAL));
	return 0;
}

/* odi daemon's PON stall recovery (daemon.c writes the file). */
/* The value after " key=" (or "key=" at the start) in a rec_publish()
 * line; NULL if missing. */
static const char *rec_field(const char *line, const char *key)
{
	size_t n = strlen(key);
	const char *p = line;

	while ((p = strstr(p, key))) {
		if ((p == line || p[-1] == ' ') && p[n] == '=')
			return p + n + 1;
		p += n;
	}
	return NULL;
}

/* A word value into buf (at most cap - 1 bytes); 0 if missing or empty. */
static int rec_word(const char *line, const char *key, char *buf, size_t cap)
{
	const char *v = rec_field(line, key);
	size_t n = 0;

	if (!v)
		return 0;
	while (v[n] && v[n] != ' ' && v[n] != '\n' && n + 1 < cap) {
		buf[n] = v[n];
		n++;
	}
	buf[n] = 0;
	return n > 0;
}

/* A decimal value; 0 if missing or not a number. */
static int rec_num(const char *line, const char *key, long long *out)
{
	const char *v = rec_field(line, key);
	char *end;

	if (!v)
		return 0;
	errno = 0;
	*out = strtoll(v, &end, 10);
	return end != v && !errno && (*end == ' ' || *end == '\n' || !*end);
}

static void recovery_line(FILE *out)
{
	char st[16], last[16], line[160] = "";
	long long attempt, actions, since, next, now = mono_now();
	FILE *f = fopen(odi_path(P_RECOVERY), "r");

	if (f) {
		if (!fgets(line, sizeof(line), f))
			line[0] = 0;
		fclose(f);
	}
	if (!rec_word(line, "state", st, sizeof(st)) || !rec_num(line, "attempt", &attempt) ||
	    !rec_num(line, "actions", &actions) || !rec_word(line, "last", last, sizeof(last)) ||
	    !rec_num(line, "since", &since) || !rec_num(line, "next", &next)) {
		fprintf(out, "%-12s(odi daemon not running)\n", "recovery");
		return;
	}
	fprintf(out, "%-12s%s", "recovery", st);
	if (since >= 0)
		fprintf(out, ", in O2..O4 for %lld s", now - since);
	if (attempt)
		fprintf(out, ", attempt %lld (%s), next in %lld s", attempt, last,
			next > now ? next - now : 0);
	fprintf(out, "; %lld action%s since odi daemon started\n", actions, actions == 1 ? "" : "s");
}

int show_pon(const struct hw_ro *h, FILE *out)
{
	pon_lines(h, out);
	recovery_line(out);
	return 0;
}

int show_optics(const struct hw_ro *h, FILE *out)
{
	/* vendor and part: what the host reads; optics-*: the optics' own
	 * EEPROM through the driver (DFP-34X-2C2 on a 2IY3) */
	static const char *const label[] = { "optics-vendor", "optics-part", "temperature",
					     "voltage",       "bias",        "tx power",
					     "rx power" };
	int t;

	host_a0_lines(h, 14, out);
	for (t = 0; t < RT_TRCV_NTYPES; t++)
		optic_value(h, t, label[t], 14, out);
	return 0;
}

int show_counters(const struct hw_ro *h, unsigned ports, int all, FILE *out)
{
	/* in-discards, FCS, too long, undersize: the counters the chip
	 * keeps for them (dot1dTpPortInDiscards, etherStatsCRCAlignErrors,
	 * etherStatsRx{Oversize,Undersize}Pkts; rt_mib_supported) */
	static const int brief[] = { 0, 1, 2, 3, 11, 5, 6, 7, 8, 9, 35, 26, 57, 59, -1 };
	static const struct {
		int port;
		const char *name;
	} pt[] = {
		{ RT_PORT_LAN, "lan" },
		{ RT_PORT_PON, "pon" },
	};
	int p, i, rc = 0;

	fprintf(out, "%-34s", "counter");
	for (p = 0; p < 2; p++)
		if (ports & (1u << p))
			fprintf(out, "%20s", pt[p].name);
	fprintf(out, "%s\n", UNV(RT_STAT_GET));
	for (i = 0; all ? i < RT_MIB_NCOUNTERS : brief[i] >= 0; i++) {
		int idx = all ? i : brief[i];

		if (!rt_mib_supported(idx))
			continue;
		fprintf(out, "%-34s", rt_mib_names[idx]);
		for (p = 0; p < 2; p++) {
			uint64_t v;

			if (!(ports & (1u << p)))
				continue;
			if ((rc = rt_stat(&h->rt, pt[p].port, idx, &v)))
				fprintf(out, "%20s", rterr(rc));
			else
				fprintf(out, "%20llu", (unsigned long long)v);
		}
		fprintf(out, "\n");
	}
	return 0;
}

int show_omci(const struct hw_ro *h, const struct cfg *c, FILE *out)
{
	struct omci_argv a;
	char err[160];
	int pid = h->find_pid(h->ctx, "omci_app"), i;

	fprintf(out, "%-12s%s", "omci_app", pid ? "running" : "not running");
	if (pid)
		fprintf(out, " (pid %d)", pid);
	fprintf(out, "\n");
	if (omci_build_argv(c, &a, err, sizeof(err))) {
		fprintf(out, "%-12s%s\n", "command", err);
		return 0;
	}
	fprintf(out, "%-12s", "command");
	for (i = 0; i < a.argc; i++) {
		int secret = i > 0 &&
			     (!strcmp(a.argv[i - 1], "-p") || !strcmp(a.argv[i - 1], "-w"));

		fprintf(out, "%s%s", i ? " " : "", secret ? "***" : a.argv[i]);
	}
	fprintf(out, "\n");
	fprintf(out, "%-12s", "features");
	for (i = 0; i < (int)cfg_list_n(c, K("omci.feature_options")); i++)
		fprintf(out, "%s%s", i ? " " : "",
			cfg_list_item(c, K("omci.feature_options"), (unsigned)i));
	fprintf(out, "%s\n", i ? "" : "none");
	fprintf(out, "%-12s%u line%s added to omci_mib.cfg\n", "mib cfg",
		cfg_list_n(c, K("omci.mib_cfg")), cfg_list_n(c, K("omci.mib_cfg")) == 1 ? "" : "s");
	fprintf(out, "%-12squeues %lld, port remapping %s, fake ok %lld\n", "flash",
		cfg_int(c, K("omci.wan_qos_queues")), cfg_str(c, K("omci.port_remapping")),
		cfg_int(c, K("omci.fake_ok")));
	return 0;
}

/* ---- probe ---- */

static void hexwords(const uint8_t *b, unsigned len, FILE *out)
{
	unsigned o;
	int any = 0;

	for (o = 0; o + 4 <= len; o += 4) {
		if (!b[o] && !b[o + 1] && !b[o + 2] && !b[o + 3])
			continue;
		fprintf(out, "%s@0x%x=%02x%02x%02x%02x", any ? " " : "", o, b[o], b[o + 1],
			b[o + 2], b[o + 3]);
		any = 1;
	}
	if (!any)
		fprintf(out, "all zero");
}

static void dump(const uint8_t *b, unsigned len, FILE *out)
{
	unsigned o, k;

	for (o = 0; o < len; o += 16) {
		fprintf(out, "      %04x ", o);
		for (k = o; k < o + 16 && k < len; k++)
			fprintf(out, " %02x", b[k]);
		fprintf(out, "\n");
	}
}

/* One get: print call, compare-with command, nonzero words, decoded. */
static int pcall(const struct hw_ro *h, enum rt_call c, uint8_t *b, const char *args,
		 const char *diag, int verbose, FILE *out)
{
	int rc = rt_do_get(&h->rt, c, b);

	fprintf(out, "%s(%s)  get opt %u len %u: ", rt_calls[c].name, args, rt_calls[c].opt,
		rt_calls[c].len);
	if (rc) {
		fprintf(out, "%s\n", rterr(rc));
		return rc;
	}
	fprintf(out, "ok\n    raw   ");
	hexwords(b, rt_calls[c].len, out);
	fprintf(out, "\n");
	if (verbose)
		dump(b, rt_calls[c].len, out);
	if (diag)
		fprintf(out, "    diag  %s\n", diag);
	return 0;
}

int probe_run(const struct hw_ro *h, int verbose, FILE *out)
{
	static uint8_t b[RT_BUF_MAX];
	static struct envpair ep;
	static const char *const tname[] = { "vendor", "part", "temp", "volt", "bias", "tx", "rx" };
	static const char *const tdiag[] = { "vendor-name", "part-number",  "temperature",
					     "voltage",     "bias-current", "tx-power",
					     "rx-power" };
	uint32_t mode = 0, u, v;
	char args[48], diag[96];
	int t, p, rc;

	fprintf(out, "odi probe: read-only RTDRV gets; compare each decoded value with the diag "
		     "command shown.\n\n");
	rt_enc(b, RT_PON_STATUS);
	if (!pcall(h, RT_PON_STATUS, b, "", "diag gpon get onu-state", verbose, out)) {
		u = rt_dec_pon_status(b);
		fprintf(out, "    value state=%u (%s)\n", u, u < 8 ? rt_pon_state_names[u] : "?");
	}
	for (t = 1; t < 8; t++) {
		snprintf(args, sizeof(args), "type %d %s", t, rt_alarm_names[t]);
		rt_enc_alarm(b, t);
		if (!pcall(h, RT_ALARM, b, args, t == 1 ? "diag gpon get alarm-status" : NULL,
			   verbose, out))
			fprintf(out, "    value status=%u\n", rt_dec_alarm(b));
	}
	rt_enc(b, RT_SERIAL);
	if (!pcall(h, RT_SERIAL, b, "", "diag gpon get serial-number", verbose, out)) {
		char sn[13];

		rt_dec_serial(b, sn);
		fprintf(out, "    value %s\n", sn);
	}
	rt_enc(b, RT_PON_MODE);
	if (!pcall(h, RT_PON_MODE, b, "", NULL, verbose, out))
		fprintf(out, "    value mode=%u (@0x40)\n", mode = rt_dec_pon_mode(b));
	snprintf(args, sizeof(args), "mode %u", mode);
	rt_enc_link(b, (int)mode);
	if (!pcall(h, RT_LINK, b, args, NULL, verbose, out)) {
		rt_dec_link(b, &u, &v);
		fprintf(out, "    value sd=%u (@0x44) sync=%u (@0x48)\n", u, v);
	}
	for (t = 0; t < RT_TRCV_NTYPES; t++) {
		double val;

		snprintf(args, sizeof(args), "type %d %s", t, tname[t]);
		snprintf(diag, sizeof(diag), "diag pon get transceiver %s", tdiag[t]);
		rt_enc_trcv(b, t);
		if (pcall(h, RT_TRCV, b, args, diag, verbose, out))
			continue;
		fprintf(out, "    value @0x28: ");
		hexwords(rt_dec_trcv(b), 24, out);
		if (!rt_trcv_value(t, rt_dec_trcv(b), &val))
			fprintf(out, " -> %.3f", val);
		fprintf(out, "\n");
	}
	for (p = 0; p < 2; p++) {
		int port = p ? RT_PORT_PON : RT_PORT_LAN;

		for (t = 0; t < 2; t++) {
			snprintf(args, sizeof(args), "port %d, %s", port, rt_mib_names[t]);
			snprintf(diag, sizeof(diag), "diag mib dump counter port %d", port);
			rt_enc_stat_get(b, port, t);
			if (!pcall(h, RT_STAT_GET, b, args, diag, verbose, out))
				fprintf(out, "    value %llu (@0x10 u64)\n",
					(unsigned long long)rt_dec_stat(b));
		}
		snprintf(args, sizeof(args), "port %d", port);
		snprintf(diag, sizeof(diag), "diag vlan get pvid port %d", port);
		rt_enc_pvid_get(b, port);
		if (!pcall(h, RT_PVID_GET, b, args, diag, verbose, out))
			fprintf(out, "    value pvid=%u (@0x44)\n", rt_dec_pvid(b));
		rt_enc_maxpkt_get(b, port);
		snprintf(diag, sizeof(diag), "diag switch get max-pkt-len port %d", port);
		if (!pcall(h, RT_MAXPKT_GET, b, args, diag, verbose, out))
			fprintf(out, "    value len=%u (@0x24c)\n", rt_dec_maxpkt(b));
	}
	rt_enc_macforce_st_get(b, RT_PORT_LAN);
	if (!pcall(h, RT_MACFORCE_ST_GET, b, "port 0",
		   "diag port get mac-force port 0 (2C3: Force)", verbose, out))
		fprintf(out, "    value state=%u (@0x18)\n", rt_dec_macforce_st(b));
	rt_enc_macforce_get(b, RT_PORT_LAN);
	if (!pcall(h, RT_MACFORCE_GET, b, "port 0", "diag port get mac-force port 0 (2C3)", verbose,
		   out)) {
		struct rt_macab m;

		rt_dec_macforce(b, &m);
		fprintf(out,
			"    value speed=%u duplex=%u fiber=%u link=%u txfc=%u rxfc=%u nway=%u "
			"(@0xcc..)\n",
			m.w[RT_MA_SPEED], m.w[RT_MA_DUPLEX], m.w[RT_MA_FIBER], m.w[RT_MA_LINK],
			m.w[RT_MA_TXFC], m.w[RT_MA_RXFC], m.w[RT_MA_NWAY]);
	}
	rt_enc(b, RT_DEVINFO);
	if (!pcall(h, RT_DEVINFO, b, "", NULL, verbose, out))
		fprintf(out, "    value shared meters=%u (@0xb4) learning max=%u (@0x160)\n",
			rt_dec_devinfo_meters(b), rt_dec_devinfo_learn_max(b));
	rt_enc(b, RT_L2_AGING_GET);
	if (!pcall(h, RT_L2_AGING_GET, b, "", "diag l2-table get aging-time", verbose, out))
		fprintf(out, "    value aging=%u (@0x38, 0.1 s)\n", rt_dec_l2_aging(b));
	rt_enc_l2_limit_get(b, RT_L2_LIMIT_GET, RT_PORT_LAN);
	if (!pcall(h, RT_L2_LIMIT_GET, b, "port 0", "diag l2-table get limit-learning port 0 count",
		   verbose, out))
		fprintf(out, "    value count=%u (@0x2c)\n", rt_dec_l2_limit(b));
	rt_enc_l2_limit_get(b, RT_L2_LIMACT_GET, RT_PORT_LAN);
	if (!pcall(h, RT_L2_LIMACT_GET, b, "port 0",
		   "diag l2-table get limit-learning port 0 action", verbose, out))
		fprintf(out, "    value action=%u (@0x30; 0 forward, 1 drop, 2 trap, 3 copy)\n",
			rt_dec_l2_limact(b));
	rt_enc(b, RT_L2_FLUSH_GET);
	if (!pcall(h, RT_L2_FLUSH_GET, b, "", "diag l2-table get link-down-flush state", verbose, out))
		fprintf(out, "    value enable=%u (@0x0)\n", rt_dec_l2_flush(b));
	/* Storm control as the switch holds it: each port and type's enable
	 * and meter index, then the rate and mode of each meter an enabled
	 * one names, and of odi's first storm meter (apply.h). Not the
	 * global per-type enable: it does nothing on this chip
	 * (apply_storm). */
	{
		static const char *const sname[] = { "uc", "umc", "mc", "bc" };
		uint32_t used[2 * 4 + 1], e, m;
		unsigned nused = 0, k;

		for (p = 0; p < 2; p++) {
			int port = p ? RT_PORT_PON : RT_PORT_LAN;

			for (t = 0; t < 4; t++) {
				snprintf(args, sizeof(args), "port %d, type %d %s", port, t,
					 sname[t]);
				snprintf(diag, sizeof(diag),
					 "diag storm-control get <type> port %d", port);
				rt_enc_storm_port_get(b, port, t);
				if (pcall(h, RT_STORM_PORT_GET, b, args, diag, verbose, out))
					continue;
				e = rt_dec_storm_port(b);
				fprintf(out, "    value storm %s port %d enable=%u (@0xc)\n",
					sname[t], port, e);
				rt_enc_storm_idx_get(b, port, t);
				if (pcall(h, RT_STORM_IDX_GET, b, args, NULL, verbose, out))
					continue;
				m = rt_dec_storm_idx(b);
				fprintf(out, "    value storm %s port %d meter=%u (@0x1c)\n",
					sname[t], port, m);
				for (k = 0; k < nused && used[k] != m; k++)
					;
				if (e && k == nused)
					used[nused++] = m;
			}
		}
		for (k = 0; k < nused && used[k] != METER_STORM_TOP; k++)
			;
		if (k == nused)
			used[nused++] = METER_STORM_TOP;
		for (k = 0; k < nused; k++) {
			snprintf(args, sizeof(args), "meter %u", used[k]);
			snprintf(diag, sizeof(diag), "diag meter get entry %u", used[k]);
			rt_enc_meter_get(b, (int)used[k]);
			if (!pcall(h, RT_METER_GET, b, args, diag, verbose, out)) {
				rt_dec_meter(b, &u, &v);
				fprintf(out, "    value meter %u rate=%u (@0x4) ifg=%u (@0x8)\n",
					used[k], u, v);
			}
			rt_enc_meter_mode_get(b, (int)used[k]);
			if (!pcall(h, RT_METER_MODE_GET, b, args, NULL, verbose, out))
				fprintf(out,
					"    value meter %u mode=%u (@0x34; 0 bits, 1 packets)\n",
					used[k], rt_dec_meter_mode(b));
		}
	}
	/* The bridge-mode capture's calls, raw (the layouts are from diag
	 * disassembly), then the summary probe_bridge makes of them. */
	for (p = 0; p < 2; p++) {
		int port = p ? RT_PORT_CPU : RT_PORT_LAN;

		snprintf(args, sizeof(args), "port %d", port);
		rt_enc(b, RT_RG_PVID_GET);
		rt_put32(b, (uint32_t)port);
		pcall(h, RT_RG_PVID_GET, b, args, "pvid @0x4", verbose, out);
	}
	rt_enc(b, RT_VLAN_PORT_GET);
	rt_put32(b, 4009);
	pcall(h, RT_VLAN_PORT_GET, b, "vid 4009", "member @0x10, untag @0x14", verbose, out);
	rt_enc(b, RT_VLAN_FID_GET);
	rt_put32(b, 4009);
	pcall(h, RT_VLAN_FID_GET, b, "vid 4009", "fid @0x8", verbose, out);
	rt_enc(b, RT_VLAN_EN_GET);
	pcall(h, RT_VLAN_EN_GET, b, "", "enable @0x2c", verbose, out);
	rt_enc(b, RT_RG_CVLAN_GET);
	rt_put32(b, 4009);
	pcall(h, RT_RG_CVLAN_GET, b, "vid 4009",
	      "ivl @0x4, member @0x8, untag @0xc, customer @0x18", verbose, out);
	rt_enc(b, RT_RG_STORM_FIND);
	if (!pcall(h, RT_RG_STORM_FIND, b, "index 0 @0x10", NULL, verbose, out))
		fprintf(out,
			"    value rg storm index=%u valid=%u (@0x0) port=%u (@0x4) type=%u (@0x8) "
			"meter=%u (@0xc)\n",
			rt_be32(b + 0x10), rt_be32(b), rt_be32(b + 4), rt_be32(b + 8),
			rt_be32(b + 0xc));
	rt_enc(b, RT_RG_METER_GET);
	if (!pcall(h, RT_RG_METER_GET, b, "meter 0", NULL, verbose, out))
		fprintf(out, "    value rg meter 0 rate=%u (@0x4, kbps) ifg=%u (@0x8)\n",
			rt_be32(b + 4), rt_be32(b + 8));
	rt_enc(b, RT_RG_ACL_FIND);
	pcall(h, RT_RG_ACL_FIND, b, "index 0 @0x1a0", NULL, 1, out);
	pin_port_status(h, out);
	fprintf(out, "bridge capture (odi debug-probe switch prints the same):\n");
	probe_bridge(h, out);
	switch_acls(&h->rt, out);
	/* RG: what odi init's rtk_rg_initParam_set and
	 * rtk_rg_lanInterface_add left (boot.c). The same lines on a stock
	 * boot show what stock's Init_rg_api and Init_RG_ELan set. */
	rt_enc(b, RT_RG_INIT_GET);
	if (!pcall(h, RT_RG_INIT_GET, b, "", "stock: Init_rg_api; odi: odi init", 1, out)) {
		struct rt_rg_init ri;

		rt_dec_rg_init(b, &ri);
		fprintf(out,
			"    value igmp_snooping=%u mac_based_tag=%u wan_gpon_mode=%u "
			"ivl_multicast=%u (@0x0)\n"
			"    value fwd_vlan cpu=%u cpu_svlan=%u proto_block=%u bind_internet=%u "
			"bind_other=%u (@0x4..0x14)\n",
			ri.igmp_snooping, ri.mac_based_tag, ri.wan_gpon_mode, ri.ivl_multicast,
			ri.fwd_vlan_cpu, ri.fwd_vlan_cpu_svlan, ri.fwd_vlan_proto_block,
			ri.fwd_vlan_bind_internet, ri.fwd_vlan_bind_other);
	}
	/* each interface from index 0 on: the call answers the index it
	 * found @0x188; stop at an error or an index that does not move on */
	for (t = 0, p = 0; t < RT_RG_MAX_INTF; t++) {
		struct rt_rg_lan l;
		char a[16], m[16];
		int32_t got;

		snprintf(args, sizeof(args), "index %d @0x188", p);
		rt_enc_rg_intf_find(b, p);
		if (pcall(h, RT_RG_INTF_FIND, b, args, "stock: Init_RG_ELan; odi: odi init", 1, out))
			break;
		got = rt_dec_rg_intf_idx(b);
		if (rt_dec_rg_intf_is_wan(b)) {
			uint32_t wt;
			uint8_t wm[6];

			rt_dec_rg_wan(b, &wt, wm);
			fprintf(out,
				"    value index=%d is a WAN interface (is_wan @0x20): wan_type=%u "
				"(%s) mac=%02x:%02x:%02x:%02x:%02x:%02x (@0x24, @0x28)\n",
				got, wt, wt < 8 ? rt_wan_type_names[wt] : "?", wm[0], wm[1], wm[2],
				wm[3], wm[4], wm[5]);
		} else {
			rt_dec_rg_lan(b + RT_RG_INTF_LANCONF, &l);
			fmt_ipv4(l.ip, a, sizeof(a));
			fmt_ipv4(l.mask, m, sizeof(m));
			fprintf(out,
				"    value index=%d as a LAN interface (@0x24..): ip_version=%u "
				"mac=%02x:%02x:%02x:%02x:%02x:%02x ip=%s mask=%s\n"
				"    value ports=0x%x untagged=0x%x vlan=%u pri_enable=%u pri=%d "
				"mtu=%u ivl=%u\n",
				got, l.ip_version, l.gmac[0], l.gmac[1], l.gmac[2], l.gmac[3],
				l.gmac[4], l.gmac[5], a, m, l.port_mask, l.untag_mask, l.vlan,
				l.vlan_pri_enable, l.vlan_pri, l.mtu, l.ivl);
		}
		if (got < p || got >= RT_RG_MAX_INTF || !rt_walk_next(got, &p))
			break;
	}
	rc = env_load(h, &ep);
	fprintf(out, "U-Boot environment (/proc/mtd \"env\", \"env2\"):\n");
	for (t = 0; t < 2 && !rc; t++) {
		const struct envblob *e = &ep.e[t];

		if (!ep.found[t]) {
			fprintf(out, "    %s: not found\n", t ? "env2" : "env");
			continue;
		}
		fprintf(out, "    %s: %s", t ? "env2" : "env",
			e->hdr
			    ? (e->hdr == 5 ? "redundant layout (crc + flags)" : "single layout (crc)")
			    : "no CRC match");
		if (e->hdr)
			fprintf(out, ", crc %s-endian, flags %u, sw_active=%s sw_commit=%s",
				e->big_endian ? "big" : "little", e->flags,
				env_get(e, "sw_active") ? env_get(e, "sw_active") : "-",
				env_get(e, "sw_commit") ? env_get(e, "sw_commit") : "-");
		fprintf(out, "\n");
	}
	if (rc)
		fprintf(out, "    /proc/mtd not readable\n");
	fprintf(out, "    compare: nv getenv sw_active; nv getenv sw_commit\n");
	return 0;
}

/* ---- the bridge-mode capture (probe_bridge, odi probe) ---- */

static uint32_t fnv32(const uint8_t *b, unsigned n)
{
	uint32_t h = 2166136261u;
	unsigned k;

	for (k = 0; k < n; k++)
		h = (h ^ b[k]) * 16777619u;
	return h;
}

/* A get with one word set first; 0 or the error. */
static int get_at(const struct hw_ro *h, enum rt_call c, uint8_t *b, unsigned off, uint32_t v)
{
	rt_enc(b, c);
	rt_put32(b + off, v);
	return rt_do_get(&h->rt, c, b);
}

/* "<v>" or "?" */
static const char *u32s(int rc, uint32_t v, char *s, size_t cap)
{
	if (rc)
		snprintf(s, cap, "?");
	else
		snprintf(s, cap, "%u", v);
	return s;
}

/* br0's MAC from sysfs ("aa:bb:cc:dd:ee:ff"): 0 and m set, or -1. */
static int br0_mac(const struct hw_ro *h, uint8_t m[6])
{
	char t[32], *end;
	const char *p = t;
	unsigned long v;
	int k;

	if (read_text(h, "/sys/class/net/br0/address", t, sizeof(t)) != 17)
		return -1;
	for (k = 0; k < 6; k++, p = end + 1) {
		errno = 0;
		v = strtoul(p, &end, 16);
		if (errno || end != p + 2 || v > 0xff || *end != (k < 5 ? ':' : 0))
			return -1;
		m[k] = (uint8_t)v;
	}
	return 0;
}

/* The RG ACLs (#51's decoders), from index 0: the call answers the rule
 * at the index asked or the next one, and an error past the last. The
 * management trap is the one with fields 0x81 (ingress port, DMAC) and
 * br0's MAC. The checksum covers the whole entry, for what is not
 * decoded. */
static void rg_acls(const struct hw_ro *h, FILE *out)
{
	uint8_t b[RT_BUF_MAX];
	struct rt_rg_acl a;
	int32_t idx = 0, got;
	int n, rc = 0, last = 0;

	/* n counts the entries printed, the last one too */
	for (n = 0; n < 64 && !last; n++) {
		rt_enc_rg_acl_find(b, idx);
		if ((rc = rt_do_get(&h->rt, RT_RG_ACL_FIND, b)))
			break;
		if ((got = rt_dec_rg_acl_idx(b)) < idx)
			break;
		rt_dec_rg_acl(b, &a);
		fprintf(out,
			"rg-acl %d weight=%u fields=0x%x/0x%x ports=0x%x ethertype=0x%x "
			"dmac=%02x:%02x:%02x:%02x:%02x:%02x action=%u qos=0x%x meter=%u "
			"sum=%08x\n",
			got, a.weight, a.fields_hi, a.fields_lo, a.port_mask, a.ethertype,
			a.dmac[0], a.dmac[1], a.dmac[2], a.dmac[3], a.dmac[4], a.dmac[5], a.action,
			a.qos_actions, a.share_meter, fnv32(b, RT_RG_ACL_IDX));
		last = !rt_walk_next(got, &idx);
	}
	if (!n)
		fprintf(out, "rg-acl none (%s)\n", rc ? rterr(rc) : "-");
}

void switch_acls(const struct rtio *rt, FILE *out)
{
	uint8_t b[RT_BUF_MAX];
	struct rt_acl_entry a;
	unsigned k, n = 0;

	for (k = 0; k < RT_ACL_MAX; k++) {
		rt_enc_acl_get(b, k);
		if (rt_do_get(rt, RT_ACL_ENTRY_GET, b))
			break;
		rt_dec_acl(b, &a);
		if (!a.valid)
			continue;
		n++;
		fprintf(out, "acl %u template=%u ports=0x%x fwd=%u act=%u to=0x%x\n", a.index,
			a.tmpl, a.ports, a.fwd_en, a.fwd_act, a.fwd_ports);
	}
	fprintf(out, "acl entries in use: %u of %u read\n", n, k);
}

/* Each port's VLAN ingress (accepted frame types, ingress filtering)
 * and whether its switch ACLs apply. */
static void ports_ingress(const struct hw_ro *h, FILE *out)
{
	static const struct {
		int port;
		const char *name;
	} pt[] = { { RT_PORT_LAN, "lan" }, { 1, "p1" }, { RT_PORT_PON, "pon" }, { RT_PORT_CPU, "cpu" } };
	uint8_t b[RT_BUF_MAX];
	char s[16];
	unsigned p;
	int rc;

	for (p = 0; p < sizeof(pt) / sizeof(pt[0]); p++) {
		rt_enc_vlan_port_word(b, RT_VLAN_ACCEPT_GET, pt[p].port);
		rc = rt_do_get(&h->rt, RT_VLAN_ACCEPT_GET, b);
		fprintf(out, "port %s accept=%s", pt[p].name,
			u32s(rc, rt_dec_vlan_accept(b), s, sizeof(s)));
		rt_enc_vlan_port_word(b, RT_VLAN_IGRFLT_GET, pt[p].port);
		rc = rt_do_get(&h->rt, RT_VLAN_IGRFLT_GET, b);
		fprintf(out, " igr-filter=%s", u32s(rc, rt_dec_vlan_igrflt(b), s, sizeof(s)));
		rt_enc_acl_state_get(b, pt[p].port);
		rc = rt_do_get(&h->rt, RT_ACL_STATE_GET, b);
		fprintf(out, " acl=%s\n", u32s(rc, rt_dec_acl_state(b), s, sizeof(s)));
	}
}

void probe_bridge(const struct hw_ro *h, FILE *out)
{
	static const int ports[] = { RT_PORT_LAN, RT_PORT_CPU };
	uint8_t b[RT_BUF_MAX], mac[6];
	uint32_t vids[4] = { 4009, 4001, 66, 0 }, meters[64], lanpvid = 0;
	unsigned nv = 3, nm = 0, k, j, p;
	char s[4][16];
	int rc, r2;

	fprintf(out, "pvid");
	for (p = 0; p < 2; p++) {
		rc = get_at(h, RT_PVID_GET, b, 0x34, (uint32_t)ports[p]);
		if (!rc && !p)
			lanpvid = rt_dec_pvid(b);
		fprintf(out, " %s=%s", p ? "cpu" : "lan",
			u32s(rc, rt_dec_pvid(b), s[0], sizeof(s[0])));
	}
	for (p = 0; p < 2; p++) {
		rc = get_at(h, RT_RG_PVID_GET, b, 0, (uint32_t)ports[p]);
		fprintf(out, " rg-%s=%s", p ? "cpu" : "lan",
			u32s(rc, rt_be32(b + 4), s[0], sizeof(s[0])));
	}
	rt_enc(b, RT_VLAN_EN_GET);
	rc = rt_do_get(&h->rt, RT_VLAN_EN_GET, b);
	fprintf(out, " vlan-function=%s\n", u32s(rc, rt_be32(b + 0x2c), s[0], sizeof(s[0])));
	for (k = 0; k < nv && lanpvid && vids[k] != lanpvid; k++)
		;
	if (lanpvid && k == nv)
		vids[nv++] = lanpvid;
	for (k = 0; k < nv; k++) {
		rc = get_at(h, RT_VLAN_PORT_GET, b, 0, vids[k]);
		fprintf(out, "vlan %u member=%s untag=%s", vids[k],
			u32s(rc, rt_be32(b + 0x10), s[0], sizeof(s[0])),
			u32s(rc, rt_be32(b + 0x14), s[1], sizeof(s[1])));
		rc = get_at(h, RT_VLAN_FID_GET, b, 0, vids[k]);
		fprintf(out, " fid=%s", u32s(rc, rt_be32(b + 8), s[0], sizeof(s[0])));
		rc = get_at(h, RT_RG_CVLAN_GET, b, 0, vids[k]);
		fprintf(out, " rg ivl=%s member=%s untag=%s customer=%s\n",
			u32s(rc, rt_be32(b + 4), s[0], sizeof(s[0])),
			u32s(rc, rt_be32(b + 8), s[1], sizeof(s[1])),
			u32s(rc, rt_be32(b + 12), s[2], sizeof(s[2])),
			u32s(rc, rt_be32(b + 24), s[3], sizeof(s[3])));
	}
	if (br0_mac(h, mac)) {
		fprintf(out, "l2 br0: no MAC\n");
	} else {
		for (k = 0; k < 2; k++) {
			uint32_t vid = k ? 4009 : lanpvid;

			if (!vid || (k && vid == lanpvid))
				continue;
			rt_enc(b, RT_L2_ADDR_GET);
			rt_put32(b + 0x140, vid);
			memcpy(b + 0x144, mac, 6);
			rt_put32(b + 0x15c, 0x40); /* IVL lookup, as diag asks */
			if ((rc = rt_do_get(&h->rt, RT_L2_ADDR_GET, b)))
				fprintf(out, "l2 br0 vid %u: miss (%s)\n", vid, rterr(rc));
			else
				/* no checksum: the entry's age would change it */
				fprintf(out, "l2 br0 vid %u: fid=%u port=%u flags=0x%x index=%u\n",
					vid, rt_be32(b + RT_L2_UCAST + 0xc),
					rt_be32(b + RT_L2_UCAST + 0x14),
					rt_be32(b + RT_L2_UCAST + 0x1c),
					rt_be32(b + RT_L2_UCAST + 0x2c));
		}
	}
	/* RG storm control, then the share meters it names */
	{
		int32_t idx = 0, got;
		int n, last = 0;

		rc = 0;
		for (n = 0; n < 64 && !last; n++) {
			if ((rc = get_at(h, RT_RG_STORM_FIND, b, 0x10, (uint32_t)idx)))
				break;
			if ((got = (int32_t)rt_be32(b + 0x10)) < idx)
				break;
			fprintf(out, "rg-storm %d valid=%u port=%u type=%u meter=%u\n", got,
				rt_be32(b), rt_be32(b + 4), rt_be32(b + 8), rt_be32(b + 0xc));
			for (j = 0; j < nm && meters[j] != rt_be32(b + 0xc); j++)
				;
			if (j == nm)
				meters[nm++] = rt_be32(b + 0xc);
			last = !rt_walk_next(got, &idx);
		}
		if (!n)
			fprintf(out, "rg-storm none (%s)\n", rc ? rterr(rc) : "-");
	}
	for (j = 0; j < nm; j++) {
		r2 = get_at(h, RT_RG_METER_GET, b, 0, meters[j]);
		fprintf(out, "rg-meter %u rate=%s ifg=%s\n", meters[j],
			u32s(r2, rt_be32(b + 4), s[0], sizeof(s[0])),
			u32s(r2, rt_be32(b + 8), s[1], sizeof(s[1])));
	}
	rg_acls(h, out);
	ports_ingress(h, out);
	/* the RG interfaces: LAN ones decoded (#50), WAN ones (is_wan) named */
	{
		int32_t idx = 0, got;
		int n, last = 0;

		rc = 0;
		for (n = 0; n < RT_RG_MAX_INTF && !last; n++) {
			struct rt_rg_lan l;
			char a[16], m[16];

			rt_enc_rg_intf_find(b, idx);
			if ((rc = rt_do_get(&h->rt, RT_RG_INTF_FIND, b)))
				break;
			if ((got = rt_dec_rg_intf_idx(b)) < idx)
				break;
			if (rt_dec_rg_intf_is_wan(b)) {
				uint32_t wt;
				uint8_t wm[6];

				rt_dec_rg_wan(b, &wt, wm);
				fprintf(out, "rg-intf %d wan type=%s mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
					got, wt < 8 ? rt_wan_type_names[wt] : "?", wm[0], wm[1],
					wm[2], wm[3], wm[4], wm[5]);
			} else {
				rt_dec_rg_lan(b + RT_RG_INTF_LANCONF, &l);
				fmt_ipv4(l.ip, a, sizeof(a));
				fmt_ipv4(l.mask, m, sizeof(m));
				fprintf(out,
					"rg-intf %d vlan=%u ports=0x%x untag=0x%x ivl=%u ip=%s/%s "
					"mtu=%u\n",
					got, l.vlan, l.port_mask, l.untag_mask, l.ivl, a, m, l.mtu);
			}
			last = !rt_walk_next(got, &idx);
		}
		if (!n)
			fprintf(out, "rg-intf none (%s)\n", rc ? rterr(rc) : "-");
	}
	pin_status(h, pin_svc_applied(), out);
	l2_hint("vlan: ", out);
	fprintf(out, "omci ext-vlan attach: ");
	ev_state(h, NULL, out);
	fprintf(out, "omci rate-limiter: ");
	rl_state(h, out);
	fprintf(out, "pf_rg: ");
	rg_state(h, out);
}
