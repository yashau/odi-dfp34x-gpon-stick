/* `odi init` and `odi sshd`; see boot.h. The order follows
 * docs/custom-firmware.md, "New boot sequence". Everything here runs
 * once per boot, in one process: no shell, no busybox applet per step. */
#include "boot.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "apply.h"
#include "clock.h"
#include "guard.h"
#include "ctl.h"
#include "import.h"
#include "omci.h"
#include "reg.h"
#include "safe.h"
#include "util.h"

#define STEP(o, name) fprintf(o, "odi init: %s\n", name)

static int bad(FILE *o, const char *what, int rc)
{
	fprintf(o, "odi init:   %s failed: %s\n", what, strerror(rc < 0 ? -rc : rc));
	return 1;
}

/* MTD number of the partition called name in /proc/mtd, or -1. */
static int mtd_by_name(const struct hw *h, const char *name)
{
	char mtd[2048], q[24];
	const char *line, *p;
	long n = h->read_file(h->ctx, "/proc/mtd", mtd, sizeof(mtd) - 1);
	unsigned long size;
	int idx;

	if (n <= 0)
		return -1;
	mtd[n] = 0;
	snprintf(q, sizeof(q), "\"%s\"", name);
	for (line = mtd; line; line = (p = strchr(line, '\n')) ? p + 1 : NULL)
		if (!mtd_line(line, &idx, &size, &p) && !strncmp(p, q, strlen(q)))
			return idx;
	return -1;
}

static int cmdline_has(const struct hw *h, const char *word)
{
	char c[1024];
	long n = h->read_file(h->ctx, "/proc/cmdline", c, sizeof(c) - 1);
	char *p;

	if (n <= 0)
		return 0;
	c[n] = 0;
	for (p = c; (p = strstr(p, word)); p++)
		if ((p == c || p[-1] == ' ') &&
		    (p[strlen(word)] == ' ' || p[strlen(word)] == '\n' || !p[strlen(word)]))
			return 1;
	return 0;
}

static int exists(int which)
{
	struct stat st;

	return stat(odi_path(which), &st) == 0;
}

/* 1. The config partition. Never formatted: it holds the identity and
 * MAC_KEY. On failure the stick runs on defaults with SSH up. */
static int step_config_fs(const struct hw *h, FILE *o)
{
	char dev[32];
	int m = mtd_by_name(h, "config"), rc;

	STEP(o, "config partition");
	unlink(odi_path(P_CFGFAIL));
	if (m < 0) {
		fprintf(o, "odi init:   no \"config\" partition in /proc/mtd\n");
	} else {
		snprintf(dev, sizeof(dev), "/dev/mtdblock%d", m);
		if ((rc = ensure_dir(odi_path(P_CFGDIR)) ? -errno : 0) == 0)
			rc = h->mount(h->ctx, dev, odi_path(P_CFGDIR), "jffs2");
		if (!rc)
			return 0;
		bad(o, "mounting the config partition", rc);
	}
	fprintf(o, "odi init:   NOT formatting it; running on built-in defaults, SSH stays up\n");
	atomic_write(odi_path(P_CFGFAIL), "1\n", 2);
	return 1;
}

/* 2-4. rst2dfl, first-boot import, a confirm across the reboot, then
 * the startup config (or defaults) becomes the applied config. */
static int step_config(const struct hw *h, FILE *o, int cfg_ok, int safe, struct cfg *c)
{
	char e[256];
	int r, fails = 0;

	STEP(o, "config");
	if (cfg_ok && cmdline_has(h, "rst2dfl=1") && exists(P_STARTUP)) {
		/* The stock reset_default.sh deletes lastgood.xml; odi only
		 * moves its file aside, so nothing is lost for good. */
		if (rename(odi_path(P_STARTUP), odi_path(P_STARTUP_RST)) == 0)
			fprintf(o, "odi init:   rst2dfl=1: odi.toml moved to %s\n",
				odi_path(P_STARTUP_RST));
		unlink(odi_path(P_MARKER));
	}
	if (cfg_ok && !exists(P_STARTUP) && !exists(P_STARTUP_RST) &&
	    (exists(P_XML_HS) || exists(P_XML_CS))) {
		static struct xmlvals x;
		int a, b;

		memset(&x, 0, sizeof(x));
		a = xml_read_file(odi_path(P_XML_HS), &x, e, sizeof(e));
		if (a < 0)
			fprintf(o, "odi init:   %s\n", e);
		b = xml_read_file(odi_path(P_XML_CS), &x, e, sizeof(e));
		if (b < 0)
			fprintf(o, "odi init:   %s\n", e);
		cfg_init(c);
		r = import_map(&x, c, o);
		if (cfg_validate(c, e, sizeof(e))) {
			fprintf(o, "odi init:   imported settings invalid (%s); not saved\n", e);
			fails++;
		} else if (write_cfg(P_STARTUP, c) == 0) {
			fprintf(o, "odi init:   imported %d stock settings into %s\n", r,
				odi_path(P_STARTUP));
		}
	}
	if (cfg_ok) {
		r = do_boot(o);
		if (r == 2)
			return -1;
		fails += r != 0;
	}
	if (safe) {
		/* odi.toml stays as it is: the owner fixes it (config save) */
		r = load(&cb, P_STARTUP);
		safe_config(c, r == 0 ? &cb : NULL, o);
		r = 2;
	} else {
		r = load(c, P_STARTUP);
	}
	if (r == 2) {
		/* safe mode: c holds the defaults */
	} else if (r < 0 || (r == 0 && cfg_validate(c, e, sizeof(e)))) {
		if (r == 0)
			fprintf(o, "odi init:   odi.toml: %s\n", e);
		fprintf(o, "odi init:   running on built-in defaults\n");
		cfg_init(c);
		fails++;
	} else if (r == 1) {
		cfg_init(c);
		fprintf(o, "odi init:   no odi.toml: built-in defaults\n");
	}
	unlink(odi_path(P_PENDING));
	unlink(odi_path(P_FLASHSET));
	if (write_cfg(P_APPLIED, c))
		fails++;
	return fails;
}

static int wproc(const struct hw *h, FILE *o, const char *path, const char *val)
{
	int rc = h->write_proc(h->ctx, path, val);

	if (rc)
		return bad(o, path, rc);
	return 0;
}

static int hexval(char c)
{
	return c >= '0' && c <= '9'   ? c - '0'
	       : c >= 'a' && c <= 'f' ? c - 'a' + 10
	       : c >= 'A' && c <= 'F' ? c - 'A' + 10
				      : -1;
}

/* "00:11:22:aa:bb:cc" */
static int parse_mac(const char *s, unsigned char m[6])
{
	int k;

	for (k = 0; k < 6; k++, s += 3) {
		int hi = hexval(s[0]), lo = hi < 0 ? -1 : hexval(s[1]);

		if (lo < 0 || s[2] != (k < 5 ? ':' : 0))
			return -1;
		m[k] = (unsigned char)(hi << 4 | lo);
	}
	return 0;
}

/* 0. A trial boot of a new bank: the guard goes up before anything else
 * can hang or fail, with the defaults until the config is loaded. */
static int step_guard(const struct hw *h, FILE *o)
{
	struct hw_ro ro = hw_readonly(h);
	const struct cfg *d = cfg_defaults();
	char e[128];
	int bank, t;

	unlink(odi_path(P_GUARD));
	unlink(odi_path(P_INITDONE));
	t = guard_trial(&ro, &bank, e, sizeof(e));
	if (t == 0)
		return 0;
	STEP(o, "trial guard");
	if (t < 0) {
		fprintf(o, "odi init:   cannot tell whether this is a trial boot: %s\n", e);
		return 1;
	}
	if (guard_arm(h, bank, (unsigned)cfg_int(d, K("system.trial_timeout")),
		      (int)cfg_int(d, K("system.trial_omci")), (int)cfg_int(d, K("ssh.port")))) {
		fprintf(o, "odi init:   trial boot of bank %d, but the guard did not start: %s\n",
			bank, strerror(errno));
		return 1;
	}
	fprintf(o,
		"odi init:   trial boot of bank %d: rebooting to the committed bank unless "
		"healthy in time\n",
		bank);
	return 0;
}

/* Stock startup's two laser pin writes, made the same way, at the same
 * point, on both sticks (docs/custom-firmware.md decision 17). After
 * startELan succeeds, /bin/startup (run from rc32, once omci_app is up)
 * does system("diag debug gpio set pin %d databit 0") for pin 0, then
 * pin 13: 2IY3 402cb8 (a2 = 0) and 402cdc (a2 = 13), 2C3 402fa0 and
 * 402fe8, format string at 0x3a54 / 0x3cb8. That diag command (2C3
 * handler 539d9c) checks pin < 72 and value < 2 and makes one call,
 * rtk_gpio_databit_set(pin, value). Pins 13 and 0 are the laser's TX
 * disable and TX power (insert_europa.sh: TXDIS_PIN=13 TXPWR_PIN=0).
 * The pins' power-on state is not in the dumps, so a failed write may
 * leave the laser off and the PON short of O5: loud on the console,
 * the kernel log at KERN_CRIT, and a failure for the trial guard. */
static int step_laser_pins(const struct hw *h, FILE *o)
{
	static const int pins[] = { 0, 13 };
	uint8_t buf[RT_BUF_MAX];
	char e[48], line[160], kmsg[176];
	unsigned k;
	int rc, fails = 0;

	STEP(o, "laser pins");
	for (k = 0; k < sizeof(pins) / sizeof(pins[0]); k++) {
		rt_enc_gpio_data_set(buf, pins[k], 0);
		if (!(rc = rt_do_set(&h->rt, RT_GPIO_DATA_SET, buf)))
			continue;
		snprintf(line, sizeof(line),
			 "rtk_gpio_databit_set pin %d databit 0 failed: %s; the laser may stay "
			 "off and the PON short of O5",
			 pins[k], rt_strerr(rc, e, sizeof(e)));
		fprintf(o, "odi init:   CRIT: %s\n", line);
		snprintf(kmsg, sizeof(kmsg), "<2>odi: %s\n", line);
		(void)h->write_proc(h->ctx, "/dev/kmsg", kmsg);
		fails++;
	}
	return fails != 0;
}

/* Stock 2IY3 startup's last switch writes, after the laser pins and
 * /proc/power_flag: system("/bin/diag l2-table set lookup-miss port 2
 * ip-mcast action flood-in-vlan"), then port 0 (402f34, 402f48;
 * strings at 0x3b08, 0x3b50). Its diag handler (4ed9b8) maps ip-mcast
 * to lookup-miss type 0 and flood-in-vlan to action 0 (forward, which
 * floods in the VLAN), and calls rtk_l2_portLookupMissAction_set(port,
 * 0, 0). It keeps unknown IPv4 multicast flowing through the bridge,
 * whatever RG or OMCI set before. The 2C3's startup does something
 * else (port 2 only, tied to its igmpd snooping setting), so this is
 * the 2IY3's. */
static int step_lookup_miss(const struct hw *h, FILE *o)
{
	static const int ports[] = { RT_PORT_PON, RT_PORT_LAN };
	uint8_t buf[RT_BUF_MAX];
	char e[48];
	unsigned k;
	int rc, fails = 0;

	for (k = 0; k < sizeof(ports) / sizeof(ports[0]); k++) {
		rt_enc_l2_lmiss_set(buf, ports[k], RT_LMISS_IPMC, RT_ACTION_FORWARD);
		if (!(rc = rt_do_set(&h->rt, RT_L2_LMISS_SET, buf)))
			continue;
		fprintf(o,
			"odi init:   rtk_l2_portLookupMissAction_set port %d ip-mcast failed: %s\n",
			ports[k], rt_strerr(rc, e, sizeof(e)));
		fails++;
	}
	return fails != 0;
}

/* RG (the Realtek "Rome Gateway" engine in this kernel) decides what
 * reaches the CPU: with no LAN interface it answers ARP for br0's
 * address and drops the IP traffic. These three steps are stock's
 * (docs/custom-firmware.md, "RG init and the LAN interface"); every
 * value is stock's factory default (configd's key table, PON_MODE from
 * config_default_hs.xml), or comes from the config where stock takes
 * it from the MIB. */

/* Stock rc3 initRGapi -> libmib Init_rg_api (2IY3 3714c), with the MIB
 * defaults MP_MODE 4 (& 4: IGMP snooping 1), MAC_BASED_TAG_DECISION 1,
 * PON_MODE 1 (GPON; stock's startup skips its own second Init_rg_api
 * for it, 402408), FWD_CPU_VLAN_ID 4001, FWD_CPU_SVLAN_ID 4002,
 * FWD_PROTO_BLOCK_VLAN_ID 4000, FWD_BIND_INTERNET_VLAN_ID 4005 and
 * FWD_BIND_OTHER_VLAN_ID 4012. Word 0 is 0x70000000. */
static int step_rg_init(const struct hw *h, FILE *o)
{
	static const struct rt_rg_init p = { 1, 1, 1, 0, 4001, 4002, 4000, 4005, 4012 };
	uint8_t buf[RT_BUF_MAX];
	char e[48];
	int rc;

	rt_enc_rg_init(buf, &p);
	if (!(rc = rt_do_rg(&h->rt, RT_RG_INIT_SET, buf)))
		return 0;
	fprintf(o, "odi init:   rtk_rg_initParam_set failed: %s\n", rt_strerr(rc, e, sizeof(e)));
	return 1;
}

/* Stock Init_RG_ELan's VLAN: it writes LAN_VLAN_ID1 = 4009 into the MIB
 * and into the interface on every boot (2IY3 367cc, 36aa0, 36ac0). It
 * is RG-internal: the host port is an untagged member. */
#define RG_LAN_VLAN 4009
/* The LAN (host) port, plus 0x18 (CPU port 3 and port 4) as stock adds
 * them (36b20). The CPU is not untagged: startup calls Init_RG_ELan(0,
 * 0) (402420), and only a non-zero first argument adds it (36b30). */
#define RG_LAN_PORTS (1u << RT_PORT_LAN)
#define RG_EXTRA_PORTS 0x18u

static int rg_lan_add(const struct hw *h, FILE *o, const unsigned char mac[6], const char *cidr,
		      int vlan)
{
	struct rt_rg_lan c;
	uint8_t buf[RT_BUF_MAX];
	unsigned long a;
	char e[48];
	int p, rc;

	if (parse_cidr(cidr, &a, &p)) {
		fprintf(o, "odi init:   RG LAN interface for %s: not an address; failed\n", cidr);
		return 1;
	}
	memset(&c, 0, sizeof(c));
	/* LAN_IP_VERSION1 = 2 (v4 and v6) as stock; with no IPv6 address
	 * the v6 fields stay 0 */
	c.ip_version = 2;
	memcpy(c.gmac, mac, 6);
	c.ip = (uint32_t)a;
	c.mask = p ? (uint32_t)(0xffffffffu << (32 - p)) : 0;
	c.port_mask = RG_LAN_PORTS | RG_EXTRA_PORTS;
	c.untag_mask = vlan ? 0 : RG_LAN_PORTS;
	c.vlan = vlan ? (uint32_t)vlan : RG_LAN_VLAN;
	c.vlan_pri = -1;
	c.mtu = 1500;
	rt_enc_rg_lan(buf, &c, -1);
	if ((rc = rt_do_rg(&h->rt, RT_RG_LAN_ADD, buf))) {
		fprintf(o, "odi init:   rtk_rg_lanInterface_add %s vlan %u failed: %s\n", cidr,
			c.vlan, rt_strerr(rc, e, sizeof(e)));
		return 1;
	}
	fprintf(o, "odi init:   RG LAN interface %d: %s, vlan %u, %s\n", rt_dec_rg_lan_idx(buf),
		cidr, c.vlan, vlan ? "tagged on the host port" : "untagged on the host port");
	return 0;
}

/* br0's MAC: the one odi set, else the kernel's. */
static int br0_mac(const struct hw *h, const unsigned char *set, unsigned char mac[6])
{
	char s[32];
	long n;

	if (set) {
		memcpy(mac, set, 6);
		return 0;
	}
	n = h->read_file(h->ctx, "/sys/class/net/br0/address", s, sizeof(s) - 1);
	if (n < 17)
		return -1;
	s[17] = 0;
	return parse_mac(s, mac);
}

/* Stock startup -> Init_RG_ELan (402420): one interface, LAN_IP_ADDR.
 * odi adds one for every address that must reach the CPU:
 * management.address (tagged on management.vlan if that is set, else
 * untagged), then each of management.extra_addresses, untagged. A
 * second subnet on a VLAN goes in with replace_subnet 0, which diag's
 * help calls "add new subnet". */
static int step_rg_lan(const struct hw *h, FILE *o, const struct cfg *c, const unsigned char *macp)
{
	unsigned char mac[6];
	int k = K("management.extra_addresses"), fails = 0;
	unsigned i;

	if (br0_mac(h, macp, mac)) {
		fprintf(o, "odi init:   br0's MAC unknown: RG LAN interface not added; failed\n");
		return 1;
	}
	fails += rg_lan_add(h, o, mac, cfg_str(c, K("management.address")),
			    (int)cfg_int(c, K("management.vlan")));
	for (i = 0; i < cfg_list_n(c, k); i++)
		fails += rg_lan_add(h, o, mac, cfg_list_item(c, k, i), 0);
	return fails;
}

/* Stock startup -> RTK_RG_gatewayService_add (40243c; libmib 2dd2c):
 * ports 53, 123, 5060 and 67, type 1, so that RG hands their packets
 * to the kernel. odi registers the two its own clients use, DNS and
 * NTP; it runs no SIP and no DHCP. */
static int step_rg_gwsvc(const struct hw *h, FILE *o)
{
	static const unsigned ports[] = { 53, 123 };
	uint8_t buf[RT_BUF_MAX];
	char e[48];
	unsigned k;
	int rc, fails = 0;

	for (k = 0; k < sizeof(ports) / sizeof(ports[0]); k++) {
		rt_enc_rg_gwsvc(buf, ports[k], 1);
		if (!(rc = rt_do_rg(&h->rt, RT_RG_GWSVC_ADD, buf)))
			continue;
		fprintf(o, "odi init:   rtk_rg_gatewayServicePortRegister_add port %u failed: %s\n",
			ports[k], rt_strerr(rc, e, sizeof(e)));
		fails++;
	}
	return fails != 0;
}

static int init_steps(const struct hw *h, FILE *o)
{
	struct cfg *c = &ca;
	struct omci_argv av;
	char e[160], num[16], why[128];
	unsigned char mac[6], *macp = NULL;
	int fails = 0, cfg_ok, safe = 0, r;

	setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin:/etc/scripts", 0);
	if (ensure_dir(odi_path(P_RUNDIR)))
		return bad(o, odi_path(P_RUNDIR), errno);
	fails += step_guard(h, o);

	cfg_ok = step_config_fs(h, o) == 0;
	fails += !cfg_ok;
	unlink(odi_path(P_SAFE));
	if (cfg_ok && (safe = safe_boot(o, why, sizeof(why)))) {
		fprintf(o, "odi init:   SAFE MODE: %s\n", why);
		fprintf(o,
			"odi init:   SAFE MODE: odi.toml is not used: built-in defaults, the baked "
			"SSH keys, no omci_app; fix the config and run odi system safe-mode off\n");
		if (safe_mark(why))
			fails += bad(o, odi_path(P_SAFE), errno);
	}
	/* before omci_app and the daemons: their lines carry this time */
	STEP(o, "clock");
	fails += clock_restore(h, o);
	if ((r = step_config(h, o, cfg_ok, safe, c)) < 0)
		return -1;
	fails += r;
	guard_configure((unsigned)cfg_int(c, K("system.trial_timeout")),
			(int)cfg_int(c, K("system.trial_omci")), (int)cfg_int(c, K("ssh.port")));

	STEP(o, "host SerDes");
	snprintf(num, sizeof(num), "%d", sds_mode_value(cfg_str(c, K("host.sds_mode"))));
	fails += wproc(h, o, "/proc/lan_sds/lan_sds_cfg", num);
	/* stock runlansds.sh's next line (2IY3; the 2C3 has no such entry).
	 * No userland binary reads it, so what the kernel does with it is
	 * not in the dumps: written as stock leaves it. sfpapp, which stock
	 * starts next, only handles in-band LOID and factory-reset commands
	 * and stays out. */
	fails += wproc(h, o, "/proc/lan_sds/sfp_app", "1");

	/* RG and the OMCI driver, in stock's order: rc3's initRGapi
	 * (Init_rg_api: 371fc flood2CPU, 37358 initParam_set, 373c4
	 * port_range, 37428 proc_to_pipe, 37448 storm control), then
	 * insdrv.sh (omcidrv.ko, pf_rg.ko). */
	STEP(o, "RG and OMCI driver");
	fails += wproc(h, o, "/proc/rg/layer2LookupMissFlood2CPU", "1");
	fails += step_rg_init(h, o);
	fails += wproc(h, o, "/proc/rg/port_range_used_by_ps", "10000 12000");
	fails += wproc(h, o, "/proc/rg/proc_to_pipe", "1");
	fails += apply_storm(c, &h->rt, o) != 0;
	if ((r = h->insmod(h->ctx, ODI_MODDIR "/omcidrv.ko")))
		fails += bad(o, "insmod omcidrv.ko", r);
	if ((r = h->insmod(h->ctx, ODI_MODDIR "/pf_rg.ko")))
		fails += bad(o, "insmod pf_rg.ko", r);

	/* Management, in stock startup's order: br0 with eth0.2 and its
	 * MAC (402088..402294), dev_port_mapping (4022f8), the RG LAN
	 * interface (402420), the gateway service ports (40243c), then the
	 * address on br0 (4024a0). */
	STEP(o, "management");
	if (!strcmp(cfg_str(c, K("identity.mac")), "auto")) {
		static struct xmlvals x;
		char m17[18];

		memset(&x, 0, sizeof(x));
		if (xml_read_file(odi_path(P_XML_HS), &x, e, sizeof(e)) == 0 && x.found[X_MAC] &&
		    !mac_from_hex12(x.v[X_MAC], m17, sizeof(m17)) && !parse_mac(m17, mac))
			macp = mac;
	} else if (!parse_mac(cfg_str(c, K("identity.mac")), mac)) {
		macp = mac;
	}
	if (h->bridge(h->ctx, "br0", "eth0.2", macp, e, sizeof(e))) {
		fprintf(o, "odi init:   br0: %s\n", e);
		fails++;
	} else {
		fails += wproc(h, o, "/sys/class/net/br0/bridge/forward_delay", "0");
		fails += wproc(h, o, "/proc/rtl8686gmac/dev_port_mapping", "0 eth0.2");
		fails += step_rg_lan(h, o, c, macp);
		fails += step_rg_gwsvc(h, o);
		fails += apply_mgmt(cfg_defaults(), c, h, o) != 0;
	}
	fails += wproc(h, o, "/proc/power_flag", "0");

	STEP(o, "switch");
	fails += apply_maxframe(c, &h->rt, o) != 0;
	fails += apply_l2(NULL, c, &h->rt, o) != 0;
	/* stock never forces the host MAC: only touched when configured */
	if (port_forced(c))
		fails += apply_port(c, &h->rt, o) != 0;

	STEP(o, "OMCI");
	fails += apply_omci_files(c, h, o) != 0;
	if (safe) {
		fprintf(o, "odi init:   SAFE MODE: omci_app not started\n");
	} else if (omci_build_argv(c, &av, e, sizeof(e))) {
		fprintf(o, "odi init:   omci_app not started: %s\n", e);
		fails++;
	} else if (h->omci_restart(h->ctx, av.argv, e, sizeof(e))) {
		fprintf(o, "odi init:   omci_app: %s\n", e);
		fails++;
	} else {
		fprintf(o, "odi init:   omci_app started\n");
	}
	fails += step_laser_pins(h, o);
	fails += step_lookup_miss(h, o);

	STEP(o, "SSH");
	fails += apply_sshkeys(c, o) != 0;
	if (!exists(P_HOSTKEY)) {
		char *argv[] = { exec_arg(ODI_DROPBEARKEY),     exec_arg("-t"),
				 exec_arg("ed25519"),           exec_arg("-f"),
				 exec_arg(odi_path(P_HOSTKEY)), NULL };

		if ((r = h->run(h->ctx, argv)) != 0) {
			fprintf(o, "odi init:   dropbearkey failed (%d)\n", r);
			fails++;
		}
	}

	/* Last, after the guard: until this flag is set, a hang is the
	 * hardware watchdog's (U-Boot arms it for a trial boot). */
	if (cfg_int(c, K("system.watchdog"))) {
		STEP(o, "watchdog");
		fails += wproc(h, o, "/proc/watchdog/watchdog_flag", "1");
	}
	fprintf(o, "odi init: done, %d failure%s\n", fails, fails == 1 ? "" : "s");
	return fails;
}

/* odi init's output goes to the console and, line by line, to the
 * kernel log, where odi daemon finds it (the daemon starts after).
 * The stream's buffer is ours (tee_io): glibc formats into it and hands
 * tee_write exactly the bytes it wrote. With glibc's own malloc'd
 * buffer MemorySanitizer cannot see those writes (libc is not
 * instrumented) and reports every byte as uninitialised; the format
 * arguments are still checked by its printf interceptors. */
static FILE *tee_out;
static char tee_io[1024];
static char tee_buf[480];
static size_t tee_n;

static ssize_t tee_write(void *c, const char *b, size_t n)
{
	size_t k;

	(void)c;
	fwrite(b, 1, n, tee_out);
	for (k = 0; k < n; k++) {
		if (b[k] != '\n' && tee_n < sizeof(tee_buf) - 1) {
			tee_buf[tee_n++] = b[k];
			continue;
		}
		tee_buf[tee_n] = 0;
		kmsg_line(strstr(tee_buf, "SAFE MODE")                           ? 2
			  : strstr(tee_buf, "failed") || strstr(tee_buf, "NOT ") ? 3
										 : 6,
			  "%s", tee_buf);
		tee_n = 0;
		if (b[k] != '\n')
			tee_buf[tee_n++] = b[k];
	}
	return (ssize_t)n;
}

int odi_init(const struct hw *h, FILE *out)
{
	cookie_io_functions_t io = { NULL, tee_write, NULL, NULL };
	FILE *o;
	int rc;

	tee_out = out;
	tee_n = 0;
	if (!(o = fopencookie(NULL, "w", io)))
		o = out;
	else
		setvbuf(o, tee_io, _IOLBF, sizeof(tee_io));
	rc = init_steps(h, o);
	/* The guard reboots a trial boot at once for anything but 0. */
	fflush(o);
	fflush(out);
	guard_init_done(rc < 0 ? 255 : rc);
	if (o != out)
		fclose(o);
	return rc;
}

int odi_sshd(const struct hw *h)
{
	char port[8];
	char *argv[] = { exec_arg(ODI_DROPBEAR),
			 exec_arg("-F"),
			 exec_arg("-E"),
			 exec_arg("-s"),
			 exec_arg("-p"),
			 port,
			 exec_arg("-r"),
			 exec_arg(odi_path(P_HOSTKEY)),
			 NULL };
	int k;

	(void)h;
	if (load_applied(&ca))
		cfg_init(&ca);
	snprintf(port, sizeof(port), "%lld", cfg_int(&ca, K("ssh.port")));
	if (getenv("ODI_SSHD_DRYRUN")) {
		for (k = 0; argv[k]; k++)
			printf("%s%s", k ? " " : "", argv[k]);
		printf("\n");
		return 0;
	}
	execv(argv[0], argv);
	return err1("%s: %s", argv[0], strerror(errno));
}
