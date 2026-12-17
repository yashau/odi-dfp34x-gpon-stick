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
#include "dbg.h"
#include "import.h"
#include "omci.h"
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

#ifdef ODI_DEBUG
/* Debug build, right after the trial guard is forked: the kernel feeds
 * the hardware watchdog U-Boot arms for a trial boot once this flag is
 * set (stock sets it late in its boot), so the guard's timeout decides
 * the trial rather than a watchdog reset. */
static int dbg_watchdog_early(const struct hw *h, FILE *o)
{
	static const char flag[] = "/proc/watchdog/watchdog_flag";
	char was[16];
	long n = h->read_file(h->ctx, flag, was, sizeof(was) - 1);

	if (n <= 0 || n >= (long)sizeof(was)) {
		snprintf(was, sizeof(was), "unreadable");
	} else {
		was[n] = 0;
		was[strcspn(was, "\n")] = 0;
	}
	fprintf(o, "odi init:   debug: %s was %s; set to 1 now\n", flag, was);
	return wproc(h, o, flag, "1");
}
#endif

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
#ifdef ODI_DEBUG
	fails += dbg_watchdog_early(h, o);
#endif

	cfg_ok = step_config_fs(h, o) == 0;
	fails += !cfg_ok;
#ifdef ODI_DEBUG
	if (!cfg_ok) {
		dbg_off();
	} else if (dbg_open()) {
		fprintf(o, "odi init:   debug: no persistent log this boot: %s\n", strerror(errno));
		dbg_off();
	}
#endif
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

	/* RG and the OMCI driver. rtk_rg_initParam_set (stock Init_rg_api)
	 * replays a 156-byte struct that has not been captured from a
	 * stick yet: `odi probe` prints it (Todo in the docs). */
	STEP(o, "RG and OMCI driver");
#ifdef ODI_DEBUG
	/* Debug build: odi-debug/skip-rg boots without RG, to test it. */
	if (dbg_skip_rg()) {
		fprintf(o, "odi init:   debug: skip-rg: no /proc/rg writes, no pf_rg.ko\n");
		if ((r = h->insmod(h->ctx, ODI_MODDIR "/omcidrv.ko")))
			fails += bad(o, "insmod omcidrv.ko", r);
		goto rg_done;
	}
#endif
	fails += wproc(h, o, "/proc/rg/layer2LookupMissFlood2CPU", "1");
	fails += wproc(h, o, "/proc/rg/port_range_used_by_ps", "10000 12000");
	fails += wproc(h, o, "/proc/rg/proc_to_pipe", "1");
	fprintf(o, "odi init:   rtk_rg_initParam_set skipped: layout not captured yet (Todo)\n");
	if ((r = h->insmod(h->ctx, ODI_MODDIR "/omcidrv.ko")))
		fails += bad(o, "insmod omcidrv.ko", r);
	if ((r = h->insmod(h->ctx, ODI_MODDIR "/pf_rg.ko")))
		fails += bad(o, "insmod pf_rg.ko", r);
#ifdef ODI_DEBUG
rg_done:
#endif

	/* Management: br0 over eth0.2 (the LAN port). The RG LAN interface
	 * is not created: management stays on br0 until its layout is
	 * verified (Todo). */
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
		fails += apply_mgmt(cfg_defaults(), c, h, o) != 0;
	}
	fails += wproc(h, o, "/proc/power_flag", "0");

	STEP(o, "switch");
	fails += apply_storm(c, &h->rt, o) != 0;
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
#ifdef ODI_DEBUG
		dbg_init_line(tee_buf);
#endif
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
#ifdef ODI_DEBUG
	/* before the guard hears it: a failure makes it reboot at once */
	if (rc < 0)
		dbg_note("debug: odi init finished: init-done 255 (stopped early)");
	else
		dbg_note("debug: odi init finished: init-done %d (%d failures)", rc, rc);
#endif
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
