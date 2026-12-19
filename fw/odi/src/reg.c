/* The key registry (docs/custom-firmware.md, "Config model" and "Knob
 * catalogue"): the v1 knobs, plus the read-only identity keys. */
#include "reg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "snmp_agent.h"

const char *const en_olt_mode[] = { "generic", "huawei", "zte", "custom", NULL };
const char *const en_omci_log[] = { "off", "raw", "parsed", "both", "time", "console", NULL };
const char *const en_omci_debug[] = { "off", "err", "warn", "info", "dbg", NULL };
const char *const en_vlan_mode[] = { "auto", "pvid", NULL };
/* LAN_SDS_MODE. Stock boa writes 1, 3, 4 and 7. 4 (2.5G forced on the
 * 2IY3) is not offered on its own: a host that doesn't take it has no
 * link, so no management (owner); auto still passes through it, as stock
 * does. No 2IY3 binary says what 2, 5 or 6 are, so they keep neutral
 * names. auto, the default, boots in 0: what stock 2IY3's runlansds.sh
 * writes, the LAN_SDS_MODE the stick holds (what the kernel makes of 0
 * is not in the dumps). odi daemon then runs boa's search through
 * sds_auto_cycle (daemon.c). */
const char *const en_sds_mode[] = { "1000base-x", "sgmii-mac", "sgmii-force", "mode2",
				    "mode5",      "mode6",     "auto",        NULL };
static const int sds_values[] = { 1, 3, 7, 2, 5, 6, 0 };
/* stock boa's order (2IY3 40c184..40c324, 2C3 40da74..40ddc8) */
const int sds_auto_cycle[SDS_AUTO_N] = { 1, 3, 4, 7 };
const char *const en_storm_unit[] = { "pps", "kbps", NULL };
const char *const en_log_format[] = { "rfc5424", "rfc3164", NULL };
/* syslog severities, 0..7 */
const char *const en_log_level[] = { "emerg",  "alert", "crit",  "err", "warning",
				     "notice", "info",  "debug", NULL };
/* in RT_LIMACT_* order */
const char *const en_limit_action[] = { "forward", "drop", "trap", NULL };
/* "chip": odi leaves the chip's own value (read at boot) */
const char *const en_chip_onoff[] = { "chip", "on", "off", NULL };
const char *const en_host_speed[] = { "auto", "1000", "100", "10", NULL };
const char *const en_host_duplex[] = { "auto", "full", "half", NULL };
const char *const en_host_fc[] = { "auto", "on", "off", NULL };

static int msg(char *m, size_t cap, const char *s)
{
	snprintf(m, cap, "%s", s);
	return -1;
}

int chk_printable(const char *s, char *m, size_t cap)
{
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || (unsigned char)*s >= 0x7f)
			return msg(m, cap, "only printable ASCII is allowed");
	return 0;
}

static int chk_token(const char *s, char *m, size_t cap)
{
	for (; *s; s++)
		if ((unsigned char)*s <= 0x20 || (unsigned char)*s >= 0x7f)
			return msg(m, cap, "only printable ASCII without spaces is allowed");
	return 0;
}

static int ishex(int c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

/* The PLOAM password: 20 hex digits (the 10 bytes, as stock boa stores
 * GPON_PLOAM_PASSWD), or at most 10 printable characters without spaces
 * (boa's ASCII format), or empty (no -p). omci_app hex-decodes -p
 * whatever it holds (omci.c omci_ploam_hex), so a 10-character password
 * of hex digits is still ASCII: the hex form is 20 digits. */
static int chk_ploam(const char *s, char *m, size_t cap)
{
	size_t n = strlen(s), k;

	if (n == OMCI_PLOAM_HEX) {
		for (k = 0; k < n && ishex((unsigned char)s[k]); k++)
			;
		if (k == n)
			return 0;
	}
	if (n > OMCI_PLOAM_LEN)
		return msg(m, cap,
			   "must be 20 hex digits (the 10 bytes) or at most 10 printable "
			   "characters");
	return chk_token(s, m, cap);
}

/* omci_app -f's mask: strtoul(mask, NULL, 10), 0 = its default; -f
 * always takes it (omci_app 406404). */
static int chk_log_mask(const char *s, char *m, size_t cap)
{
	unsigned long long v = 0;

	if (!*s)
		return msg(m, cap, "must be a decimal number (0 = omci_app's default mask)");
	for (; *s; s++) {
		if (*s < '0' || *s > '9')
			return msg(m, cap, "must be a decimal number (0 = omci_app's default mask)");
		v = v * 10 + (unsigned)(*s - '0');
		if (v > 0xffffffffULL)
			return msg(m, cap, "must be at most 4294967295");
	}
	return 0;
}

/* GPON serial: 4-character vendor ID + 8 hex digits, or empty (unset). */
int chk_gpon_sn(const char *s, char *m, size_t cap)
{
	int k;

	if (!*s)
		return 0;
	if (strlen(s) != 12)
		return msg(m, cap, "must be 4 vendor letters and 8 hex digits, e.g. ABCD1234abcd");
	for (k = 0; k < 4; k++)
		if (s[k] < 'A' || s[k] > 'Z')
			return msg(m, cap, "the vendor part must be 4 capital letters");
	for (; k < 12; k++)
		if (!ishex((unsigned char)s[k]))
			return msg(m, cap, "the serial part must be 8 hex digits");
	return 0;
}

int chk_vendor_id(const char *s, char *m, size_t cap)
{
	int k;

	if (!*s)
		return 0;
	if (strlen(s) != 4)
		return msg(m, cap, "must be 4 capital letters (or empty: from gpon_sn)");
	for (k = 0; k < 4; k++)
		if (s[k] < 'A' || s[k] > 'Z')
			return msg(m, cap, "must be 4 capital letters (or empty: from gpon_sn)");
	return 0;
}

int chk_mac(const char *s, char *m, size_t cap)
{
	int k;

	if (!strcmp(s, "auto"))
		return 0;
	if (strlen(s) != 17)
		return msg(m, cap, "must be \"auto\" or aa:bb:cc:dd:ee:ff");
	for (k = 0; k < 17; k++) {
		if (k % 3 == 2 ? s[k] != ':' : !ishex((unsigned char)s[k]))
			return msg(m, cap, "must be \"auto\" or aa:bb:cc:dd:ee:ff");
	}
	if (strtol(s, NULL, 16) & 1)
		return msg(m, cap, "multicast MAC address");
	return 0;
}

int chk_mac_key(const char *s, char *m, size_t cap)
{
	if (!strcmp(s, "auto"))
		return 0;
	for (; *s; s++)
		if (!ishex((unsigned char)*s))
			return msg(m, cap, "must be \"auto\" or hex digits");
	return 0;
}

int parse_ipv4(const char *s, unsigned long *out)
{
	unsigned long a = 0;
	int part, n;

	for (part = 0; part < 4; part++) {
		unsigned v = 0;

		for (n = 0; *s >= '0' && *s <= '9'; s++, n++) {
			if (n == 1 && v == 0)
				return -1; /* leading zero */
			v = v * 10 + (unsigned)(*s - '0');
			if (v > 255)
				return -1;
		}
		if (!n)
			return -1;
		a = (a << 8) | v;
		if (part < 3 && *s++ != '.')
			return -1;
	}
	if (*s)
		return -1;
	*out = a;
	return 0;
}

int parse_cidr(const char *s, unsigned long *addr, int *prefix)
{
	char ip[16];
	const char *sl = strchr(s, '/');
	size_t n;
	int p = 0, nd = 0;

	if (!sl || (n = (size_t)(sl - s)) >= sizeof(ip))
		return -1;
	memcpy(ip, s, n);
	ip[n] = 0;
	if (parse_ipv4(ip, addr))
		return -1;
	for (sl++; *sl >= '0' && *sl <= '9' && nd < 3; sl++, nd++)
		p = p * 10 + (*sl - '0');
	if (!nd || *sl || p < 1 || p > 32)
		return -1;
	*prefix = p;
	return 0;
}

int chk_cidr(const char *s, char *m, size_t cap)
{
	unsigned long a, mask;
	int p;

	if (parse_cidr(s, &a, &p))
		return msg(m, cap, "must be an IPv4 address with prefix, e.g. 192.168.1.1/24");
	mask = p == 32 ? 0xffffffffUL : (0xffffffffUL << (32 - p)) & 0xffffffffUL;
	if (p <= 30 && ((a & ~mask & 0xffffffffUL) == 0 ||
			(a & ~mask & 0xffffffffUL) == (~mask & 0xffffffffUL)))
		return msg(m, cap, "is the network or broadcast address of its prefix");
	if ((a >> 24) == 0 || (a >> 24) == 127 || (a >> 24) >= 224)
		return msg(m, cap, "not a usable unicast address");
	return 0;
}

int chk_ipv4_or_empty(const char *s, char *m, size_t cap)
{
	unsigned long a;

	if (!*s || !parse_ipv4(s, &a))
		return 0;
	return msg(m, cap, "must be an IPv4 address or empty");
}

/* One authorized_keys line: "ssh-ed25519 <base64> [comment]", no options.
 * dropbear is built with ed25519 keys only (fw/dropbear/localoptions.h). */
int chk_ssh_key(const char *s, char *m, size_t cap)
{
	static const char type[] = "ssh-ed25519 ";
	const char *b;
	int n = 0;

	if (chk_printable(s, m, cap))
		return -1;
	if (strncmp(s, type, strlen(type)))
		return msg(m, cap, "must start with ssh-ed25519 (dropbear takes ed25519 keys only)");
	for (b = s + strlen(type); *b && *b != ' '; b++, n++)
		if (!((*b >= 'A' && *b <= 'Z') || (*b >= 'a' && *b <= 'z') ||
		      (*b >= '0' && *b <= '9') || *b == '+' || *b == '/' || *b == '='))
			return msg(m, cap, "the key body is not base64");
	if (n < 16)
		return msg(m, cap, "the key body is missing or too short");
	return 0;
}

/* A DNS name (letters, digits, hyphens; dot-separated labels of 1..63)
 * or an IPv4 address. */
int chk_hostname(const char *s, char *m, size_t cap)
{
	size_t n = strlen(s), lab = 0;

	if (!n || n > 253)
		return msg(m, cap, "must be a host name or an IPv4 address");
	for (; *s; s++) {
		if (*s == '.') {
			if (!lab)
				return msg(m, cap, "empty label in the host name");
			lab = 0;
		} else if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
			   (*s >= '0' && *s <= '9') || *s == '-') {
			if (++lab > 63)
				return msg(m, cap, "a host name label is longer than 63");
		} else {
			return msg(m, cap, "a host name has only letters, digits, hyphens and dots");
		}
	}
	return lab ? 0 : msg(m, cap, "empty label in the host name");
}

int chk_hostname_or_empty(const char *s, char *m, size_t cap)
{
	return *s ? chk_hostname(s, m, cap) : 0;
}

int parse_host_port(const char *s, char *host, size_t hcap, unsigned *port)
{
	const char *c = strchr(s, ':');
	size_t n = c ? (size_t)(c - s) : strlen(s);
	char e[8];

	if (n >= hcap)
		return -1;
	memcpy(host, s, n);
	host[n] = 0;
	if (chk_hostname(host, e, sizeof(e)))
		return -1;
	if (c) {
		char *end;
		long p = strtol(c + 1, &end, 10);

		if (c[1] < '1' || c[1] > '9' || *end || p > 65535)
			return -1;
		*port = (unsigned)p;
	}
	return 0;
}

int chk_host_port(const char *s, char *m, size_t cap)
{
	char h[256];
	unsigned p = 0;

	if (parse_host_port(s, h, sizeof(h), &p))
		return msg(m, cap, "must be host[:port], e.g. ntp.example.org or 192.0.2.1:123");
	return 0;
}

int chk_ipv4_port(const char *s, char *m, size_t cap)
{
	char h[256];
	unsigned long a;
	unsigned p = 0;

	if (parse_host_port(s, h, sizeof(h), &p) || parse_ipv4(h, &a))
		return msg(m, cap, "must be an IPv4 address, optionally with :port");
	return 0;
}

/* PORT_REMAPPING: four hex bytes, "00,01,00,00". */
int chk_port_remap(const char *s, char *m, size_t cap)
{
	int k;

	if (strlen(s) != 11)
		return msg(m, cap, "must be four hex bytes, e.g. 00,01,00,00");
	for (k = 0; k < 11; k++)
		if (k % 3 == 2 ? s[k] != ',' : !ishex((unsigned char)s[k]))
			return msg(m, cap, "must be four hex bytes, e.g. 00,01,00,00");
	return 0;
}

const char *const en_feature_module[] = { "bdp", "rdp", "mc", "me", NULL };

/* omci.feature_options item: "<bdp|rdp|mc|me>:<8 hex digits>=<1-8 hex
 * digits>", one omci_custom_opt.conf line (module, feature, option). */
int chk_feature_opt(const char *s, char *m, size_t cap)
{
	static const char form[] = "must be <bdp|rdp|mc|me>:<8 hex digits>=<hex option>, "
				   "e.g. bdp:00000080=3";
	const char *c = strchr(s, ':');
	char mod[4];
	int k;

	if (!c || c - s > 3)
		return msg(m, cap, form);
	memcpy(mod, s, (size_t)(c - s));
	mod[c - s] = 0;
	if (enum_index(en_feature_module, mod) < 0)
		return msg(m, cap, form);
	for (k = 1; k <= 8; k++)
		if (!ishex((unsigned char)c[k]))
			return msg(m, cap, form);
	if (c[9] != '=' || !c[10] || strlen(c + 10) > 8)
		return msg(m, cap, form);
	for (k = 10; c[k]; k++)
		if (!ishex((unsigned char)c[k]))
			return msg(m, cap, form);
	return 0;
}

static int is_num(const char *s, size_t n)
{
	size_t k = 0;

	if (n > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		for (k = 2; k < n; k++)
			if (!ishex((unsigned char)s[k]))
				return 0;
		return 1;
	}
	for (; k < n; k++)
		if (s[k] < '0' || s[k] > '9')
			return 0;
	return n > 0;
}

/* omci.mib_cfg item: one omci_mib.cfg line as omci_app's parser
 * (omci_mib_cfg_parse_line) reads it: an optional token of '!'/'^'
 * flags, the ME class id and the entity id (decimal or 0x hex), then
 * the attribute values. A line it cannot parse stops it loading the
 * rest of the file, so the two ids are checked here. */
int chk_mib_line(const char *s, char *m, size_t cap)
{
	static const char form[] = "must be [!^] <class id> <entity id> <attribute values...>";
	int tok = 0, nums = 0;

	if (chk_printable(s, m, cap))
		return -1;
	while (*s) {
		size_t n;

		while (*s == ' ')
			s++;
		if (!*s)
			break;
		n = strcspn(s, " ");
		if (tok == 0 && strspn(s, "!^") == n) {
			/* the flags token */
		} else if (nums < 2) {
			if (!is_num(s, n))
				return msg(m, cap, form);
			nums++;
		}
		tok++;
		s += n;
	}
	if (nums < 2)
		return msg(m, cap, form);
	return 0;
}

int chk_port_name(const char *s, char *m, size_t cap)
{
	if (!strcmp(s, "lan") || !strcmp(s, "pon"))
		return 0;
	return msg(m, cap, "ports are \"lan\" and \"pon\"");
}

int enum_index(const char *const *names, const char *s)
{
	int k;

	for (k = 0; names[k]; k++)
		if (!strcmp(names[k], s))
			return k;
	return -1;
}

int sds_mode_value(const char *name)
{
	int k = enum_index(en_sds_mode, name);

	return k < 0 ? -1 : sds_values[k];
}

const char *reg_class_name(int c)
{
	return c == AC_LIVE ? "live" : c == AC_REBOOT ? "reboot" : "?";
}

#define S(p, cls, bk, fl, len, chk, def, help) \
	{ p, VT_STR, cls, bk, fl, 0, 0, len, NULL, chk, def, help }
#define I(p, cls, bk, fl, lo, hi, def, help) \
	{ p, VT_INT, cls, bk, fl, lo, hi, 0, NULL, NULL, def, help }
#define B(p, cls, bk, fl, def, help) { p, VT_BOOL, cls, bk, fl, 0, 1, 0, NULL, NULL, def, help }
#define E(p, cls, bk, fl, en, def, help) { p, VT_ENUM, cls, bk, fl, 0, 0, 0, en, NULL, def, help }
#define L(p, cls, bk, fl, lo, hi, len, chk, def, help) \
	{ p, VT_LIST, cls, bk, fl, lo, hi, len, NULL, chk, def, help }

const struct key reg_keys[] = {
	S("identity.gpon_sn", AC_REBOOT, BK_OMCI, 0, 12, chk_gpon_sn, "\"\"",
	  "GPON serial (GPON_SN), omci_app -s"),
	S("identity.ploam_password", AC_REBOOT, BK_OMCI, KF_SECRET, OMCI_PLOAM_HEX, chk_ploam, "\"\"",
	  "PLOAM password (GPON_PLOAM_PASSWD), omci_app -p: 20 hex digits, or up to 10 "
	  "characters (sent hex-encoded, zero-padded)"),
	/* 24 and 12: omci_app's loid[24] and loidPwd[12] (omci_app 4061c4,
	 * 406238), the widths of ONT-G's Logical ONU ID and password, which
	 * it copies whole (libomci_mib 31d10..31da0). A full 24-character
	 * LOID has no NUL there; only omci_app's own config dump prints
	 * it with %s (libomci_mib 24e18), running on into the password. */
	S("identity.loid", AC_REBOOT, BK_OMCI, 0, 24, chk_token, "\"\"", "LOID, omci_app -l"),
	S("identity.loid_password", AC_REBOOT, BK_OMCI, KF_SECRET, 12, chk_token, "\"\"",
	  "LOID password, omci_app -w"),
	S("identity.vendor_id", AC_REBOOT, BK_OMCI, 0, 4, chk_vendor_id, "\"\"",
	  "PON_VENDOR_ID; empty = the first 4 characters of gpon_sn"),
	S("identity.hw_serial", AC_REBOOT, BK_OMCI, 0, 32, chk_printable, "\"\"", "HW_SERIAL_NO"),
	S("identity.onu_model", AC_REBOOT, BK_OMCI, 0, 63, chk_printable, "\"IGD\"",
	  "GPON_ONU_MODEL (stock default IGD)"),
	S("identity.hw_version", AC_REBOOT, BK_OMCI, 0, 31, chk_printable, "\"RTL960x\"",
	  "HW_HWVER (stock default RTL960x)"),
	I("identity.vendor_product_code", AC_REBOOT, BK_OMCI, 0, 0, 65535, "15",
	  "OMCI_VENDOR_PRODUCT_CODE (stock default 15)"),
	S("identity.manufacturer", AC_REBOOT, BK_OMCI, 0, 63, chk_printable, "\"Realtek\"",
	  "HW_CWMP_MANUFACTURER (stock default Realtek)"),
	S("identity.mac", AC_REBOOT, BK_BOOT, KF_CONFIRM, 17, chk_mac, "\"auto\"",
	  "ELAN_MAC_ADDR; \"auto\" = the stick's own. Change with mac_key, under --confirm"),
	S("identity.mac_key", AC_REBOOT, BK_BOOT, KF_CONFIRM | KF_SECRET, 64, chk_mac_key,
	  "\"auto\"", "MAC_KEY matching identity.mac; omci_app stops if it does not"),

	E("omci.olt_mode", AC_REBOOT, BK_OMCI, 0, en_olt_mode, "\"generic\"",
	  "OMCI_OLT_MODE: software version and OMCC tables"),
	L("omci.sw_version", AC_REBOOT, BK_OMCI, 0, 2, 2, 14, chk_printable, "[\"\", \"\"]",
	  "OMCI_SW_VER1/2; empty = from olt_mode"),
	I("omci.omcc_version", AC_REBOOT, BK_OMCI, 0, 0, 255, "0", "OMCC_VER; 0 = from olt_mode"),
	I("omci.tm_option", AC_REBOOT, BK_OMCI, 0, 0, 2, "2", "OMCI_TM_OPT"),
	I("omci.veip_slot", AC_REBOOT, BK_OMCI, 0, 0, 255, "255",
	  "omci_app -slot_veip (OMCI_VEIP_SLOT_ID, stock default 255)"),
	B("omci.mac_filter_mc", AC_REBOOT, BK_OMCI, 0, "false", "omci_app -pon_mac_filter_mc"),
	E("omci.log", AC_REBOOT, BK_OMCI, 0, en_omci_log, "\"off\"", "omci_app -f"),
	S("omci.log_mask", AC_REBOOT, BK_OMCI, 0, 10, chk_log_mask, "\"0\"",
	  "omci_app -f mask (OMCI_LOGFILE_MASK), decimal; 0 = omci_app's default (0x8150)"),
	E("omci.debug", AC_REBOOT, BK_OMCI, 0, en_omci_debug, "\"err\"",
	  "omci_app -d (stock OMCI_DBGLVL 0 = err)"),
	I("omci.wan_qos_queues", AC_REBOOT, BK_OMCI, 0, 1, 8, "1",
	  "OMCI_WAN_QOS_QUEUE_NUM: queues per T-CONT (stock default 1)"),
	S("omci.port_remapping", AC_REBOOT, BK_OMCI, 0, 11, chk_port_remap, "\"00,01,00,00\"",
	  "PORT_REMAPPING: UNI port remapping, four hex bytes (stock default)"),
	I("omci.fake_ok", AC_REBOOT, BK_OMCI, 0, 0, 65535, "1",
	  "OMCI_FAKE_OK (stock default 1; effect unverified)"),
	L("omci.feature_options", AC_REBOOT, BK_OMCI, 0, 0, 16, 21, chk_feature_opt,
	  "[\"bdp:00000080=3\", \"me:00100000=c\"]",
	  "omci_custom_opt.conf: <bdp|rdp|mc|me>:<feature>=<option> (stock: these two)"),
	L("omci.mib_cfg", AC_REBOOT, BK_OMCI, 0, 0, 32, 160, chk_mib_line, "[]",
	  "lines appended to the image's omci_mib.cfg"),
	I("omci.custom.bdp", AC_REBOOT, BK_OMCI, 0, 0, 4294967295LL, "136", "omci_app -cb"),
	I("omci.custom.rdp", AC_REBOOT, BK_OMCI, 0, 0, 4294967295LL, "0", "omci_app -cr"),
	I("omci.custom.mcast", AC_REBOOT, BK_OMCI, 0, 0, 4294967295LL, "0", "omci_app -cmc"),
	I("omci.custom.me", AC_REBOOT, BK_OMCI, 0, 0, 4294967295LL, "36928", "omci_app -cme"),

	E("vlan.mode", AC_REBOOT, BK_OMCI, 0, en_vlan_mode, "\"auto\"",
	  "auto: the OLT's VLAN rules as given, the router tags what they expect; pvid: "
	  "untagged router, single-VLAN service only (2IY3: the OLT's VLAN translation off)"),
	I("vlan.vid", AC_REBOOT, BK_OMCI, 0, 0, 4094, "0",
	  "vlan.mode = pvid: the PON-side VID, never the LAN-side one the OLT translates"),
	I("vlan.priority", AC_REBOOT, BK_OMCI, 0, 0, 7, "0",
	  "802.1p priority for vlan.mode = pvid; that mode needs the OLT's ME 84 VLAN filter for "
	  "vlan.vid, and downstream frames leave the LAN port untagged only with this p-bit"),

	E("host.sds_mode", AC_REBOOT, BK_BOOT, KF_CONFIRM, en_sds_mode,
	  "\"auto\"", "LAN_SDS_MODE: the SFP edge interface; auto: stock boa's search, the next mode every 21 s without host link"),
	E("host.speed", AC_LIVE, BK_PORT, KF_CONFIRM, en_host_speed, "\"auto\"",
	  "host port MAC speed; auto = not forced (stock), else forced"),
	E("host.duplex", AC_LIVE, BK_PORT, KF_CONFIRM, en_host_duplex, "\"auto\"",
	  "host port duplex; auto = not forced, full when another host key forces"),
	E("host.flow_control", AC_LIVE, BK_PORT, KF_CONFIRM, en_host_fc, "\"auto\"",
	  "host port pause frames; auto = not forced, as the MAC has them when forced"),

	S("management.address", AC_LIVE, BK_MGMT, KF_CONFIRM, 18, chk_cidr, "\"192.168.1.1/24\"",
	  "management address on br0, a.b.c.d/n"),
	I("management.vlan", AC_LIVE, BK_MGMT, KF_CONFIRM, 0, 4094, "0",
	  "management VLAN; 0 = untagged on br0"),
	L("management.extra_addresses", AC_LIVE, BK_MGMT, KF_CONFIRM, 0, 4, 18, chk_cidr, "[]",
	  "more untagged addresses on br0 (br0:0..3), e.g. one in the router's LAN"),
	S("management.gateway", AC_LIVE, BK_MGMT, 0, 15, chk_ipv4_or_empty, "\"\"",
	  "default gateway (optional)"),
	L("management.dns", AC_LIVE, BK_DAEMON, 0, 0, 3, 21, chk_ipv4_port, "[]",
	  "DNS resolvers for odi's host names (IPv4[:port]); empty = management.gateway"),

	I("ssh.port", AC_REBOOT, BK_BOOT, KF_CONFIRM, 1, 65535, "22", "dropbear port"),
	L("ssh.authorized_keys", AC_LIVE, BK_SSHKEYS, KF_CONFIRM, 0, 16, 1024, chk_ssh_key, "[]",
	  "ssh-ed25519 keys allowed to log in, besides the ones built into the image"),

	I("switch.storm_control.broadcast", AC_LIVE, BK_STORM, 0, 0, 524287, "1000",
	  "broadcast storm limit; 0 = off"),
	I("switch.storm_control.unknown_unicast", AC_LIVE, BK_STORM, 0, 0, 524287, "1000",
	  "unknown-unicast storm limit; 0 = off"),
	I("switch.storm_control.unknown_multicast", AC_LIVE, BK_STORM, 0, 0, 524287, "1000",
	  "unknown-multicast storm limit; 0 = off"),
	I("switch.storm_control.multicast", AC_LIVE, BK_STORM, 0, 0, 524287, "0",
	  "multicast storm limit; 0 = off"),
	E("switch.storm_control.unit", AC_LIVE, BK_STORM, 0, en_storm_unit, "\"pps\"",
	  "storm limit unit; kbps limits act in steps of 8 kbps (rounded down)"),
	L("switch.storm_control.ports", AC_LIVE, BK_STORM, 0, 0, 2, 3, chk_port_name,
	  "[\"lan\", \"pon\"]", "ingress ports storm control applies to"),
	B("switch.enforce_storm_control", AC_LIVE, BK_DAEMON, 0, "false",
	  "re-assert storm control when OMCI changes it"),
	I("switch.max_frame", AC_LIVE, BK_MAXFRAME, 0, 1518, 16383, "1536",
	  "max frame length: the PON port's, and the one LAN, port 1 and CPU share"),
	I("switch.aging", AC_LIVE, BK_L2, 0, 0, 1000000, "0",
	  "MAC table ageing time in seconds; 0 = the chip's own"),
	I("switch.learning_limit", AC_LIVE, BK_L2, KF_CONFIRM, 0, 2048, "0",
	  "most MACs learned on the LAN port; 0 = unlimited"),
	E("switch.learning_limit_action", AC_LIVE, BK_L2, KF_CONFIRM, en_limit_action, "\"drop\"",
	  "frames from a new MAC once the limit is reached: forward unlearned, drop, trap to CPU"),
	E("switch.flush_on_link_down", AC_LIVE, BK_L2, 0, en_chip_onoff, "\"chip\"",
	  "flush the LAN port's MACs when its link goes down; chip = the chip's own"),
	B("switch.enforce_mac_table", AC_LIVE, BK_DAEMON, 0, "false",
	  "re-assert the MAC table keys when OMCI changes them (the 2C3's does)"),

	B("pon.cdr_reset", AC_LIVE, BK_DAEMON, 0, "true",
	  "reset the PON SerDes CDR while there is signal without sync"),
	B("pon.link_drop.enable", AC_LIVE, BK_DAEMON, 0, "false",
	  "take the host link down while GPON is down (not in O5), so the host fails over"),
	I("pon.link_drop.grace", AC_LIVE, BK_DAEMON, 0, 1, 3600, "10",
	  "seconds out of O5 before the host link is taken down"),
	I("pon.link_drop.hold_down", AC_LIVE, BK_DAEMON, 0, 0, 3600, "30",
	  "minimum seconds between host link changes (against flapping)"),
	B("pon.recovery.enable", AC_LIVE, BK_DAEMON, 0, "false",
	  "recover a PON stuck in O2..O4: restart omci_app, then reset the PON, backing off"),
	I("pon.recovery.stall", AC_LIVE, BK_DAEMON, 0, 60, 3600, "300",
	  "seconds in O2..O4 (with omci_app running) before the first recovery action"),
	I("pon.recovery.max_backoff", AC_LIVE, BK_DAEMON, 0, 60, 86400, "3600",
	  "cap on the doubling wait between recovery actions, seconds"),

	B("snmp.enable", AC_LIVE, BK_DAEMON, 0, "false",
	  "SNMPv2c agent and traps in odi daemon (read-only; needs snmp.community)"),
	S("snmp.community", AC_LIVE, BK_DAEMON, KF_SECRET, 32, chk_community, "\"\"",
	  "SNMP community, for requests and traps"),
	S("snmp.listen", AC_LIVE, BK_DAEMON, 0, 15, chk_ipv4_or_empty, "\"\"",
	  "address the agent listens on; empty = all"),
	I("snmp.port", AC_LIVE, BK_DAEMON, 0, 1, 65535, "161", "UDP port the agent listens on"),
	L("snmp.allowed_sources", AC_LIVE, BK_DAEMON, 0, 0, 8, 18, chk_source, "[]",
	  "addresses or a.b.c.d/n networks allowed to query; empty = any"),
	S("snmp.sys_name", AC_LIVE, BK_DAEMON, 0, 63, chk_printable, "\"\"", "sysName"),
	S("snmp.sys_location", AC_LIVE, BK_DAEMON, 0, 63, chk_printable, "\"\"", "sysLocation"),
	S("snmp.sys_contact", AC_LIVE, BK_DAEMON, 0, 63, chk_printable, "\"\"", "sysContact"),
	L("snmp.trap_receivers", AC_LIVE, BK_DAEMON, 0, 0, 4, 80, chk_receiver, "[]",
	  "where SNMPv2 traps go: host[:port], port 162 if not given"),
	I("snmp.trap_repeat", AC_LIVE, BK_DAEMON, 0, 0, 86400, "300",
	  "seconds between repeats of a trap whose condition is still active; 0 = never"),
	S("snmp.rx_power_low", AC_LIVE, BK_DAEMON, 0, 5, chk_dbm, "\"\"",
	  "optical RX power (dBm) below which rxPowerLow is raised; empty = off"),

	I("log.ring_kb", AC_LIVE, BK_DAEMON, 0, 4, 64, "16",
	  "the log ring in RAM, KiB (4, 8, 16, 32 or 64); never written to flash"),
	L("log.targets", AC_LIVE, BK_DAEMON, 0, 0, 4, 80, chk_host_port, "[]",
	  "remote syslog over UDP: host[:port], port 514 if not given"),
	E("log.format", AC_LIVE, BK_DAEMON, 0, en_log_format, "\"rfc5424\"", "remote syslog format"),
	E("log.level", AC_LIVE, BK_DAEMON, 0, en_log_level, "\"info\"",
	  "the least severe level sent to log.targets (the ring keeps all)"),
	S("log.hostname", AC_LIVE, BK_DAEMON, 0, 63, chk_hostname_or_empty, "\"\"",
	  "HOSTNAME in remote syslog; empty = \"odi\""),

	L("ntp.servers", AC_LIVE, BK_DAEMON, 0, 0, 4, 80, chk_host_port, "[]",
	  "SNTP servers, host[:port], tried in turn; empty = no NTP"),
	I("ntp.interval", AC_LIVE, BK_DAEMON, 0, 1, 1440, "30",
	  "minutes between syncs after the first"),
	I("ntp.step_ms", AC_LIVE, BK_DAEMON, 0, 1, 3600000, "128",
	  "a larger offset steps the clock, a smaller one is slewed with adjtime"),

	B("metrics.enable", AC_LIVE, BK_DAEMON, 0, "false",
	  "Prometheus /metrics over plain HTTP in odi daemon (read-only)"),
	S("metrics.listen", AC_LIVE, BK_DAEMON, 0, 15, chk_ipv4_or_empty, "\"\"",
	  "address /metrics listens on; empty = all"),
	I("metrics.port", AC_LIVE, BK_DAEMON, 0, 1, 65535, "9100", "TCP port of /metrics"),
	L("metrics.allowed_sources", AC_LIVE, BK_DAEMON, 0, 0, 8, 18, chk_source, "[]",
	  "addresses or a.b.c.d/n allowed to scrape; empty = any"),

	B("system.watchdog", AC_REBOOT, BK_BOOT, 0, "true", "hardware watchdog"),
	I("system.trial_timeout", AC_REBOOT, BK_BOOT, 0, 60, 3600, "180",
	  "trial boot of a new bank: seconds to prove healthy, else reboot to the committed bank"),
	B("system.trial_omci", AC_REBOOT, BK_BOOT, 0, "true",
	  "trial boot: omci_app must be running to count as healthy"),
	I("system.safe_mode.boots", AC_REBOOT, BK_BOOT, 0, 0, 20, "3",
	  "boots in a row that were not healthy before safe mode; 0 = never"),
};

const int reg_nkeys = (int)(sizeof(reg_keys) / sizeof(reg_keys[0]));

int reg_find(const char *path)
{
	int k;

	for (k = 0; k < reg_nkeys; k++)
		if (!strcmp(reg_keys[k].path, path))
			return k;
	return -1;
}
