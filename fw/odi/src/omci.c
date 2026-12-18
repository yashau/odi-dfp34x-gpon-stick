/* omci_app argv builder. The order and forms follow stock runomci.sh:
 *
 *   omci_app -s <sn> -f <format> <mask> -m <dual mgmt> -d <level>
 *            -t bridge [-p <ploam, 20 hex>] [-l <loid>] [-w <loid pw>]
 *            -cb <n> -cr <n> -cmc <n> -cme <n>
 *            -iot_vt <0|1> -iot_vm <m> -iot_vid <v> -iot_pri <p>
 *            -slot_veip <n> -voice_vendor 0 -pon_mac_filter_mc <0|1>
 *
 * The device type is always bridge and TR-069 over OMCI is off in v1
 * (-m disable). -f takes two values whatever the format (omci_app
 * 406404..406434: the mask is the next argument, strtoul'd, 0 = its
 * default 0x8150); runomci.sh's unquoted "$logFormat $logMask" loses an
 * empty mask, so omci.log_mask is never empty. */
#include "omci.h"

#include <stdio.h>
#include <string.h>

static int add(struct omci_argv *a, const char *s)
{
	size_t n = strlen(s) + 1;

	if (a->argc >= OMCI_ARGV_MAX || a->used + n > sizeof(a->buf))
		return -1;
	memcpy(a->buf + a->used, s, n);
	a->argv[a->argc++] = a->buf + a->used;
	a->argv[a->argc] = NULL;
	a->used += n;
	return 0;
}

static int addn(struct omci_argv *a, long long v)
{
	char num[24];

	snprintf(num, sizeof(num), "%lld", v);
	return add(a, num);
}

static int ishexc(int c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static size_t hexlen(const char *s)
{
	size_t n = 0;

	while (ishexc((unsigned char)s[n]))
		n++;
	return n;
}

void omci_ploam_hex(const char *pw, char *out)
{
	size_t n = strlen(pw), k;

	if (n == OMCI_PLOAM_HEX && hexlen(pw) == n) {
		memcpy(out, pw, n + 1);
		return;
	}
	for (k = 0; k < OMCI_PLOAM_LEN; k++)
		snprintf(out + 2 * k, 3, "%02x", k < n ? (unsigned char)pw[k] : 0u);
}

int omci_ploam_from_stock(const char *v, char *out)
{
	size_t n = strlen(v), keep = n / 2 * 2;

	if (hexlen(v) != n || n / 2 > OMCI_PLOAM_LEN + 1)
		return -1;
	if (!n) {
		out[0] = 0;
		return 0;
	}
	if (keep > OMCI_PLOAM_HEX)
		keep = OMCI_PLOAM_HEX;
	memcpy(out, v, keep);
	memset(out + keep, '0', OMCI_PLOAM_HEX - keep);
	out[OMCI_PLOAM_HEX] = 0;
	return 0;
}

void omci_versions(const struct cfg *c, const char *const env_ver[2], struct omci_vers *v)
{
	static const char *const sw_def[] = { NULL, "V1R007C00S001", "V1.7.1", "V1.7.1" };
	static const int omcc_def[] = { 0x80, 0x86, 0xa0, 0x80 };
	int mode = enum_index(en_olt_mode, cfg_str(c, K("omci.olt_mode")));
	int i;

	if (mode < 0)
		mode = 0;
	for (i = 0; i < 2; i++) {
		const char *s = cfg_list_item(c, K("omci.sw_version"), (unsigned)i);

		if (!s || !*s) {
			if (mode)
				s = sw_def[mode];
			else if (env_ver && env_ver[i] && *env_ver[i] && strcmp(env_ver[i], "0"))
				s = env_ver[i];
			else
				s = OMCI_STOCK_SW_VERSION;
		}
		snprintf(v->sw[i], sizeof(v->sw[i]), "%s", s);
	}
	v->omcc = cfg_int(c, K("omci.omcc_version")) ? (int)cfg_int(c, K("omci.omcc_version"))
						     : omcc_def[mode];
}

static size_t cat(char *buf, size_t cap, size_t o, const char *s, size_t n)
{
	if (o == (size_t)-1 || o + n >= cap)
		return (size_t)-1;
	memcpy(buf + o, s, n);
	buf[o + n] = 0;
	return o + n;
}

size_t omci_render_opt(const struct cfg *c, char *buf, size_t cap)
{
	static const char hdr[] =
	    "# written by odi from omci.feature_options in odi.toml\n"
	    "# CUSTOM_MODULE CUSTOM_NUMBER OPTION(HEX); 0 BDP, 1 RDP, 2 MC, 3 ME\n";
	int k = K("omci.feature_options");
	size_t o = cat(buf, cap, 0, hdr, sizeof(hdr) - 1);
	unsigned i;

	for (i = 0; i < cfg_list_n(c, k); i++) {
		const char *s = cfg_list_item(c, k, i), *colon = strchr(s, ':');
		char mod[4], line[40];
		int n;

		/* validated: <mod>:<8 hex>=<hex> */
		snprintf(mod, sizeof(mod), "%.*s", (int)(colon - s), s);
		n = snprintf(line, sizeof(line), "%d %.8s %s\n", enum_index(en_feature_module, mod),
			     colon + 1, colon + 10);
		o = cat(buf, cap, o, line, (size_t)n);
	}
	return o;
}

size_t omci_render_mib(const struct cfg *c, char *buf, size_t blen, size_t cap)
{
	static const char hdr[] = "# odi: omci.mib_cfg from odi.toml\n";
	int k = K("omci.mib_cfg");
	size_t o = blen < cap ? blen : (size_t)-1;
	unsigned i;

	if (!cfg_list_n(c, k))
		return o;
	if (o != (size_t)-1 && o && buf[o - 1] != '\n')
		o = cat(buf, cap, o, "\n", 1);
	o = cat(buf, cap, o, hdr, sizeof(hdr) - 1);
	for (i = 0; i < cfg_list_n(c, k); i++) {
		const char *s = cfg_list_item(c, k, i);

		o = cat(buf, cap, o, s, strlen(s));
		o = cat(buf, cap, o, "\n", 1);
	}
	return o;
}

int omci_build_argv(const struct cfg *c, struct omci_argv *a, char *err, size_t cap)
{
	const char *sn = cfg_str(c, K("identity.gpon_sn"));
	const char *vmode = cfg_str(c, K("vlan.mode"));
	const char *s;
	char hex[OMCI_PLOAM_HEX + 1];
	int r = 0;

	a->argc = 0;
	a->used = 0;
	a->argv[0] = NULL;
	if (!*sn) {
		snprintf(err, cap, "identity.gpon_sn is not set; omci_app needs it");
		return -1;
	}
	r |= add(a, ODI_OMCI_APP);
	r |= add(a, "-s");
	r |= add(a, sn);
	r |= add(a, "-f");
	r |= add(a, cfg_str(c, K("omci.log")));
	r |= add(a, cfg_str(c, K("omci.log_mask")));
	r |= add(a, "-m");
	r |= add(a, "disable");
	r |= add(a, "-d");
	r |= add(a, cfg_str(c, K("omci.debug")));
	r |= add(a, "-t");
	r |= add(a, "bridge");
	if (*(s = cfg_str(c, K("identity.ploam_password")))) {
		omci_ploam_hex(s, hex);
		r |= add(a, "-p");
		r |= add(a, hex);
	}
	if (*(s = cfg_str(c, K("identity.loid")))) {
		r |= add(a, "-l");
		r |= add(a, s);
	}
	if (*(s = cfg_str(c, K("identity.loid_password")))) {
		r |= add(a, "-w");
		r |= add(a, s);
	}
	r |= add(a, "-cb");
	r |= addn(a, cfg_int(c, K("omci.custom.bdp")));
	r |= add(a, "-cr");
	r |= addn(a, cfg_int(c, K("omci.custom.rdp")));
	r |= add(a, "-cmc");
	r |= addn(a, cfg_int(c, K("omci.custom.mcast")));
	r |= add(a, "-cme");
	r |= addn(a, cfg_int(c, K("omci.custom.me")));
	/* runomci.sh: VLAN_CFG_TYPE 0 -> -iot_vt 0 -iot_vm 255 (mode
	 * unset) -iot_vid 65535 -iot_pri 255; type 1 mode 1 (PVID) ->
	 * the VID and priority. Manual transparent (-iot_vm 0) is not
	 * offered: asymmetric on the 2IY3. */
	r |= add(a, "-iot_vt");
	r |= add(a, strcmp(vmode, "auto") ? "1" : "0");
	r |= add(a, "-iot_vm");
	r |= add(a, !strcmp(vmode, "pvid") ? "1" : "255");
	r |= add(a, "-iot_vid");
	if (!strcmp(vmode, "pvid"))
		r |= addn(a, cfg_int(c, K("vlan.vid")));
	else
		r |= add(a, "65535");
	r |= add(a, "-iot_pri");
	if (!strcmp(vmode, "pvid"))
		r |= addn(a, cfg_int(c, K("vlan.priority")));
	else
		r |= add(a, "255");
	/* runomci.sh passes -slot_veip whenever the mib has a value, and
	 * OMCI_VEIP_SLOT_ID always has one (default 255). */
	r |= add(a, "-slot_veip");
	r |= addn(a, cfg_int(c, K("omci.veip_slot")));
	r |= add(a, "-voice_vendor");
	r |= add(a, "0");
	r |= add(a, "-pon_mac_filter_mc");
	r |= add(a, cfg_int(c, K("omci.mac_filter_mc")) ? "1" : "0");
	if (r) {
		snprintf(err, cap, "omci_app command line too long");
		return -1;
	}
	return 0;
}

void omci_mib_reset_msg(struct omci_msg *m)
{
	memset(m, 0, sizeof(*m));
	m->mtype = 2;
	m->type = 4;
	m->len = 20 + sizeof(m->data);
	m->data[0] = 32;
}
