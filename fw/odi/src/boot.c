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
	char mtd[2048], q[24], *line, *p;
	long n = h->read_file(h->ctx, "/proc/mtd", mtd, sizeof(mtd) - 1);
	int idx;

	if (n <= 0)
		return -1;
	mtd[n] = 0;
	snprintf(q, sizeof(q), "\"%s\"", name);
	for (line = mtd; line; line = (p = strchr(line, '\n')) ? p + 1 : NULL)
		if (sscanf(line, "mtd%d:", &idx) == 1 && (p = strchr(line, '"')) &&
		    !strncmp(p, q, strlen(q)))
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
		if ((p == c || p[-1] == ' ') && (p[strlen(word)] == ' ' || p[strlen(word)] == '\n' ||
						 !p[strlen(word)]))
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
		rc = -ENODEV;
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

/* A copy someone marked "# DEBUG_MODE=<non-zero>" is kept, as stock
 * runomci.sh does. */
static int debug_copy(int which)
{
	char line[128], *p;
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

/* Copy an image file to the config partition only when it differs
 * (stock runomci.sh rewrites both on every boot). */
static int copy_if_changed(const struct hw *h, FILE *o, const char *src, int dst)
{
	static char buf[16384];
	long n;

	if (debug_copy(dst)) {
		fprintf(o, "odi init:   %s has DEBUG_MODE set: kept\n", odi_path(dst));
		return 0;
	}
	n = h->read_file(h->ctx, src, buf, sizeof(buf));

	if (n < 0)
		return bad(o, src, (int)n);
	if (n == (long)sizeof(buf))
		return bad(o, src, EFBIG);
	if (atomic_write(odi_path(dst), buf, (size_t)n) < 0)
		return bad(o, odi_path(dst), errno);
	return 0;
}

static int parse_mac(const char *s, unsigned char m[6])
{
	unsigned v[6];
	int k;

	if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6)
		return -1;
	for (k = 0; k < 6; k++)
		m[k] = (unsigned char)v[k];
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
		fprintf(o, "odi init:   trial boot of bank %d, but the guard did not start: %s\n", bank,
			strerror(errno));
		return 1;
	}
	fprintf(o, "odi init:   trial boot of bank %d: rebooting to the committed bank unless "
		   "healthy in time\n", bank);
	return 0;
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
		fprintf(o, "odi init:   SAFE MODE: odi.toml is not used: built-in defaults, the baked "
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

	/* RG and the OMCI driver. rtk_rg_initParam_set (stock Init_rg_api)
	 * replays a 156-byte struct that has not been captured from a
	 * stick yet: `odi probe` prints it (Todo in the docs). */
	STEP(o, "RG and OMCI driver");
	fails += wproc(h, o, "/proc/rg/layer2LookupMissFlood2CPU", "1");
	fails += wproc(h, o, "/proc/rg/port_range_used_by_ps", "10000 12000");
	fails += wproc(h, o, "/proc/rg/proc_to_pipe", "1");
	fprintf(o, "odi init:   rtk_rg_initParam_set skipped: layout not captured yet (Todo)\n");
	if ((r = h->insmod(h->ctx, ODI_MODDIR "/omcidrv.ko")))
		fails += bad(o, "insmod omcidrv.ko", r);
	if ((r = h->insmod(h->ctx, ODI_MODDIR "/pf_rg.ko")))
		fails += bad(o, "insmod pf_rg.ko", r);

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

	STEP(o, "OMCI");
	fails += copy_if_changed(h, o, "/etc/omci_mib.cfg", P_OMCI_MIB);
	fails += copy_if_changed(h, o, "/etc/omci_custom_opt.conf", P_OMCI_OPT);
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

	STEP(o, "SSH");
	fails += apply_sshkeys(c, o) != 0;
	if (!exists(P_HOSTKEY)) {
		char *argv[] = { (char *)ODI_DROPBEARKEY, (char *)"-t", (char *)"ed25519",
				 (char *)"-f", (char *)odi_path(P_HOSTKEY), NULL };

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
 * kernel log, where odi daemon finds it (the daemon starts after). */
static FILE *tee_out;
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
		kmsg_line(strstr(tee_buf, "SAFE MODE") ? 2 :
			  strstr(tee_buf, "failed") || strstr(tee_buf, "NOT ") ? 3 : 6, "%s", tee_buf);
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
		setvbuf(o, NULL, _IOLBF, 0);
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
	char *argv[] = { (char *)ODI_DROPBEAR, (char *)"-F", (char *)"-E", (char *)"-s",
			 (char *)"-p", port, (char *)"-r", (char *)odi_path(P_HOSTKEY), NULL };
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
