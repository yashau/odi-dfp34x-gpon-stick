/* Stock settings import; see import.h. */
#include "import.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "omci.h"

const char *const xml_names[X_NVALS] = {
	[X_GPON_SN] = "GPON_SN",
	[X_PLOAM] = "GPON_PLOAM_PASSWD",
	[X_LOID] = "LOID",
	[X_LOID_PW] = "LOID_PASSWD",
	[X_LOID_OLD] = "LOID_OLD",
	[X_LOID_PW_OLD] = "LOID_PASSWD_OLD",
	[X_VENDOR_ID] = "PON_VENDOR_ID",
	[X_HW_SERIAL] = "HW_SERIAL_NO",
	[X_ONU_MODEL] = "GPON_ONU_MODEL",
	[X_HWVER] = "HW_HWVER",
	[X_PRODUCT_CODE] = "OMCI_VENDOR_PRODUCT_CODE",
	[X_MAC] = "ELAN_MAC_ADDR",
	[X_MAC_KEY] = "MAC_KEY",
	[X_OLT_MODE] = "OMCI_OLT_MODE",
	[X_SW_VER1] = "OMCI_SW_VER1",
	[X_SW_VER2] = "OMCI_SW_VER2",
	[X_OMCC_VER] = "OMCC_VER",
	[X_TM_OPT] = "OMCI_TM_OPT",
	[X_BDP] = "OMCI_CUSTOM_BDP",
	[X_RDP] = "OMCI_CUSTOM_RDP",
	[X_MCAST] = "OMCI_CUSTOM_MCAST",
	[X_ME] = "OMCI_CUSTOM_ME",
	[X_VEIP] = "OMCI_VEIP_SLOT_ID",
	[X_LOGFILE] = "OMCI_LOGFILE",
	[X_LOGMASK] = "OMCI_LOGFILE_MASK",
	[X_DBGLVL] = "OMCI_DBGLVL",
	[X_VLAN_TYPE] = "VLAN_CFG_TYPE",
	[X_VLAN_MODE] = "VLAN_MANU_MODE",
	[X_VLAN_VID] = "VLAN_MANU_TAG_VID",
	[X_VLAN_PRI] = "VLAN_MANU_TAG_PRI",
	[X_SDS_MODE] = "LAN_SDS_MODE",
	[X_LAN_IP] = "LAN_IP_ADDR",
	[X_LAN_MASK] = "LAN_SUBNET",
};

/* attr="value" after the tag name: copies the raw (escaped) value. */
static const char *attr(const char *s, const char *name, char *out, size_t cap)
{
	size_t nl = strlen(name), o = 0;
	const char *p;

	for (p = s; (p = strstr(p, name)); p += nl) {
		if (p > s && !isspace((unsigned char)p[-1]))
			continue;
		if (p[nl] != '=' || p[nl + 1] != '"')
			continue;
		p += nl + 2;
		while (*p && *p != '"') {
			if (o + 1 >= cap)
				return NULL;
			out[o++] = *p++;
		}
		if (*p != '"')
			return NULL;
		out[o] = 0;
		return p + 1;
	}
	return NULL;
}

/* In-place XML entity decoding (&amp; &lt; &gt; &quot; &apos; &#n;). */
static int unescape(char *s)
{
	static const struct {
		const char *e;
		char c;
	} ents[] = {
		{ "&amp;", '&' },  { "&lt;", '<' },    { "&gt;", '>' },
		{ "&quot;", '"' }, { "&apos;", '\'' },
	};
	char *r = s, *w = s;
	unsigned k;

	while (*r) {
		if (*r != '&') {
			*w++ = *r++;
			continue;
		}
		for (k = 0; k < sizeof(ents) / sizeof(ents[0]); k++)
			if (!strncmp(r, ents[k].e, strlen(ents[k].e)))
				break;
		if (k < sizeof(ents) / sizeof(ents[0])) {
			*w++ = ents[k].c;
			r += strlen(ents[k].e);
		} else if (r[1] == '#') {
			char *end;
			int hex = r[2] == 'x';
			long v = strtol(r + 2 + hex, &end, hex ? 16 : 10);

			if (end == r + 2 + hex || *end != ';' || v < 1 || v > 255)
				return -1;
			*w++ = (char)v;
			r = end + 1;
		} else {
			return -1;
		}
	}
	*w = 0;
	return 0;
}

int xml_line(struct xmlscan *st, const char *line, struct xmlvals *out, char *err, size_t cap)
{
	const char *p = line;
	char name[48], val[160];
	int k;

	st->lineno++;
	while (isspace((unsigned char)*p))
		p++;
	if (!*p)
		return 0;
	if (*p != '<') {
		snprintf(err, cap, "line %d: not the stock XML format (encrypted?)", st->lineno);
		return -1;
	}
	if (!strncmp(p, "</Dir>", 6)) {
		if (st->depth > 0)
			st->depth--;
		if (st->depth < st->in_table)
			st->in_table = 0;
		return 0;
	}
	if (!strncmp(p, "<Dir ", 5)) {
		st->depth++;
		if (attr(p + 4, "Name", name, sizeof(name)) &&
		    (!strcmp(name, "MIB_TABLE") || !strcmp(name, "HW_MIB_TABLE")))
			st->in_table = st->depth;
		/* A Dir nested in a table is a chain: depth != in_table
		 * keeps its values out. */
		return 0;
	}
	if (strncmp(p, "<Value ", 7) || !st->in_table || st->depth != st->in_table)
		return 0;
	if (!attr(p + 6, "Name", name, sizeof(name))) {
		snprintf(err, cap, "line %d: unreadable Value element", st->lineno);
		return -1;
	}
	/* Only the names odi imports are read: the others (ACS URLs,
	 * certificates ...) may be longer than val and don't matter. */
	for (k = 0; k < X_NVALS; k++)
		if (!strcmp(name, xml_names[k]))
			break;
	if (k == X_NVALS)
		return 0;
	if (!attr(p + 6, "Value", val, sizeof(val))) {
		snprintf(err, cap, "line %d: unreadable value of %s", st->lineno, name);
		return -1;
	}
	if (unescape(val)) {
		snprintf(err, cap, "line %d: bad XML entity in %s", st->lineno, name);
		return -1;
	}
	if (strlen(val) >= sizeof(out->v[k])) {
		snprintf(err, cap, "line %d: %s is too long", st->lineno, name);
		return -1;
	}
	memcpy(out->v[k], val, strlen(val) + 1);
	out->found[k] = 1;
	return 0;
}

int xml_read_file(const char *path, struct xmlvals *out, char *err, size_t cap)
{
	char line[512], e[160];
	struct xmlscan st;
	FILE *f = fopen(path, "r");

	if (!f)
		return 1;
	memset(&st, 0, sizeof(st));
	while (fgets(line, sizeof(line), f)) {
		if (!strchr(line, '\n') && !feof(f)) {
			snprintf(err, cap, "%s:%d: line too long", path, st.lineno + 1);
			fclose(f);
			return -1;
		}
		if (xml_line(&st, line, out, e, sizeof(e))) {
			snprintf(err, cap, "%s: %s", path, e);
			fclose(f);
			return -1;
		}
	}
	fclose(f);
	return 0;
}

int mac_from_hex12(const char *hex, char *out, size_t cap)
{
	size_t k;

	if (strlen(hex) != 12 || cap < 18)
		return -1;
	for (k = 0; k < 12; k++)
		if (!isxdigit((unsigned char)hex[k]))
			return -1;
	for (k = 0; k < 6; k++) {
		out[k * 3] = (char)tolower((unsigned char)hex[k * 2]);
		out[k * 3 + 1] = (char)tolower((unsigned char)hex[k * 2 + 1]);
		out[k * 3 + 2] = k < 5 ? ':' : 0;
	}
	return 0;
}

struct ictx {
	struct cfg *c;
	FILE *warn;
	int n;
};

static int is_secret(const char *key)
{
	int k = reg_find(key);

	return k >= 0 && (reg_keys[k].flags & KF_SECRET);
}

static void set_s(struct ictx *ix, const char *key, const char *val, int xi)
{
	char e[160];
	struct tval t;

	memset(&t, 0, sizeof(t));
	t.type = TV_STR;
	t.s = val;
	t.len = strlen(val);
	if (cfg_set_tval(ix->c, K(key), &t, e, sizeof(e))) {
		if (ix->warn)
			fprintf(ix->warn, "import: %s not imported (stock %s=%s): %s\n", key,
				xml_names[xi], is_secret(key) ? "***" : val, e);
		return;
	}
	ix->n++;
}

static void set_i(struct ictx *ix, const char *key, long long v, int xi)
{
	char e[160];
	struct tval t;

	memset(&t, 0, sizeof(t));
	t.type = TV_INT;
	t.i = v;
	if (cfg_set_tval(ix->c, K(key), &t, e, sizeof(e))) {
		if (ix->warn)
			fprintf(ix->warn, "import: %s not imported (stock %s=%lld): %s\n", key,
				xml_names[xi], v, e);
		return;
	}
	ix->n++;
}

/* A decimal stock value, or -1 (missing or not a number). */
static long long num(const struct xmlvals *x, int i)
{
	char *end;
	long long v;

	if (!x->found[i] || !x->v[i][0])
		return -1;
	v = strtoll(x->v[i], &end, 10);
	return *end ? -1 : v;
}

static void warn(struct ictx *ix, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void warn(struct ictx *ix, const char *fmt, ...)
{
	va_list ap;

	if (!ix->warn)
		return;
	fputs("import: ", ix->warn);
	va_start(ap, fmt);
	vfprintf(ix->warn, fmt, ap);
	va_end(ap);
	fputc('\n', ix->warn);
}

static int prefix_of(unsigned long mask)
{
	int n = 0;

	while (mask & 0x80000000UL) {
		n++;
		mask = (mask << 1) & 0xffffffffUL;
	}
	return mask ? -1 : n;
}

int import_map(const struct xmlvals *x, struct cfg *c, FILE *warnf)
{
	static const char *const strs[] = {
		"identity.gpon_sn",   "identity.vendor_id",  "identity.hw_serial",
		"identity.onu_model", "identity.hw_version",
	};
	static const int strx[] = { X_GPON_SN, X_VENDOR_ID, X_HW_SERIAL, X_ONU_MODEL, X_HWVER };
	static const struct {
		const char *key;
		int x;
	} ints[] = {
		{ "identity.vendor_product_code", X_PRODUCT_CODE },
		{ "omci.tm_option", X_TM_OPT },
		{ "omci.custom.bdp", X_BDP },
		{ "omci.custom.rdp", X_RDP },
		{ "omci.custom.mcast", X_MCAST },
		{ "omci.custom.me", X_ME },
		{ "omci.veip_slot", X_VEIP },
	};
	static const char *const logname[] = { "off", "raw", "parsed", "both",   NULL,
					       NULL,  NULL,  "time",   "console" };
	static const char *const dbgname[] = { "err", "err", "warn", "info", "dbg" };
	struct ictx ix = { c, warnf, 0 };
	char mac[18];
	long long v;
	unsigned i;

	for (i = 0; i < sizeof(strx) / sizeof(strx[0]); i++)
		if (x->found[strx[i]])
			set_s(&ix, strs[i], x->v[strx[i]], strx[i]);
	/* GPON_PLOAM_PASSWD is hex whatever boa's format: what omci_app
	 * makes of it, in odi's 20-digit form */
	if (x->found[X_PLOAM]) {
		char hex[OMCI_PLOAM_HEX + 1];

		if (omci_ploam_from_stock(x->v[X_PLOAM], hex))
			warn(&ix,
			     "identity.ploam_password not imported (stock GPON_PLOAM_PASSWD=***): "
			     "omci_app reads it as up to 20 hex digits");
		else
			set_s(&ix, "identity.ploam_password", hex, X_PLOAM);
	}
	/* runomci.sh: LOID_OLD wins when it differs from LOID. */
	if (x->found[X_LOID]) {
		int same = !x->found[X_LOID_OLD] || !strcmp(x->v[X_LOID_OLD], x->v[X_LOID]);

		set_s(&ix, "identity.loid", same ? x->v[X_LOID] : x->v[X_LOID_OLD],
		      same ? X_LOID : X_LOID_OLD);
		if (same && x->found[X_LOID_PW])
			set_s(&ix, "identity.loid_password", x->v[X_LOID_PW], X_LOID_PW);
		else if (!same)
			set_s(&ix, "identity.loid_password",
			      x->found[X_LOID_PW_OLD] ? x->v[X_LOID_PW_OLD] : "", X_LOID_PW_OLD);
	}
	for (i = 0; i < sizeof(ints) / sizeof(ints[0]); i++)
		if ((v = num(x, ints[i].x)) >= 0)
			set_i(&ix, ints[i].key, v, ints[i].x);

	/* MAC and MAC_KEY only as a pair: one without the other stops
	 * omci_app (mac_check fail). */
	if (x->found[X_MAC] != x->found[X_MAC_KEY] || (x->found[X_MAC] && !x->v[X_MAC_KEY][0])) {
		warn(&ix, "%s: ELAN_MAC_ADDR and MAC_KEY must both be present; kept \"auto\"",
		     "identity.mac");
	} else if (x->found[X_MAC]) {
		if (mac_from_hex12(x->v[X_MAC], mac, sizeof(mac)))
			warn(&ix, "%s: ELAN_MAC_ADDR is not 12 hex digits; kept \"auto\"",
			     "identity.mac");
		else {
			set_s(&ix, "identity.mac", mac, X_MAC);
			set_s(&ix, "identity.mac_key", x->v[X_MAC_KEY], X_MAC_KEY);
		}
	}

	if ((v = num(x, X_OLT_MODE)) >= 0) {
		if (v > 3) {
			warn(&ix, "%s: unknown OMCI_OLT_MODE %lld; kept generic", "omci.olt_mode", v);
		} else {
			set_s(&ix, "omci.olt_mode", en_olt_mode[v], X_OLT_MODE);
			/* Stock mode 0 takes the versions from U-Boot and makes
			 * the fields read-only: only modes 1-3 carry values of
			 * their own. */
			if (v && x->found[X_SW_VER1] && x->found[X_SW_VER2]) {
				struct tval t;
				char lst[40], e[160];
				size_t a = strlen(x->v[X_SW_VER1]) + 1,
				       b = strlen(x->v[X_SW_VER2]) + 1;

				if (a + b <= sizeof(lst)) {
					memcpy(lst, x->v[X_SW_VER1], a);
					memcpy(lst + a, x->v[X_SW_VER2], b);
					memset(&t, 0, sizeof(t));
					t.type = TV_LIST;
					t.s = lst;
					t.len = a + b;
					t.n = 2;
					if (cfg_set_tval(c, K("omci.sw_version"), &t, e, sizeof(e)))
						warn(&ix, "omci.sw_version not imported: %s", e);
					else
						ix.n++;
				}
			}
			if (v && (v = num(x, X_OMCC_VER)) >= 0)
				set_i(&ix, "omci.omcc_version", v, X_OMCC_VER);
		}
	}

	if ((v = num(x, X_LOGFILE)) >= 0) {
		if (v < 9 && logname[v])
			set_s(&ix, "omci.log", logname[v], X_LOGFILE);
		else
			warn(&ix, "%s: unknown OMCI_LOGFILE %lld; kept off", "omci.log", v);
	}
	if (x->found[X_LOGMASK])
		set_s(&ix, "omci.log_mask", x->v[X_LOGMASK], X_LOGMASK);
	if ((v = num(x, X_DBGLVL)) >= 0)
		set_s(&ix, "omci.debug", v <= 4 ? dbgname[v] : "off", X_DBGLVL);

	/* runomci.sh get_omci_iot_vlan_cfg(). */
	if (num(x, X_VLAN_TYPE) == 1) {
		long long m = num(x, X_VLAN_MODE);

		if (m == 1 && num(x, X_VLAN_VID) >= 0 && num(x, X_VLAN_PRI) >= 0) {
			set_s(&ix, "vlan.mode", "pvid", X_VLAN_MODE);
			set_i(&ix, "vlan.vid", num(x, X_VLAN_VID), X_VLAN_VID);
			set_i(&ix, "vlan.priority", num(x, X_VLAN_PRI), X_VLAN_PRI);
		} else {
			warn(&ix, "%s: VLAN_MANU_MODE %lld has no odi equivalent; kept auto",
			     "vlan.mode", m);
		}
	}

	/* Stock boa searches 1, 3, 4, 7 whatever LAN_SDS_MODE holds, so a
	 * stock stick is in effect on auto. That includes 0, which the 2IY3
	 * holds: runlansds.sh writes it, then boa's search takes over. */
	if ((v = num(x, X_SDS_MODE)) >= 0 && v <= 7)
		set_s(&ix, "host.sds_mode", "auto", X_SDS_MODE);
	else if (v >= 0)
		warn(&ix, "%s: unknown LAN_SDS_MODE %lld; kept the default", "host.sds_mode", v);

	if (x->found[X_LAN_IP] && x->found[X_LAN_MASK]) {
		unsigned long ip, mask;
		char cidr[96];
		int pre;

		if (parse_ipv4(x->v[X_LAN_IP], &ip) || parse_ipv4(x->v[X_LAN_MASK], &mask) ||
		    (pre = prefix_of(mask)) < 1) {
			warn(&ix, "%s: LAN_IP_ADDR/LAN_SUBNET unusable; kept the default",
			     "management.address");
		} else {
			snprintf(cidr, sizeof(cidr), "%s/%d", x->v[X_LAN_IP], pre);
			set_s(&ix, "management.address", cidr, X_LAN_IP);
		}
	}
	return ix.n;
}
