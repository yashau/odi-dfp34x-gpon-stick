/* odi: the stick's management CLI. Also /bin/nv when called as nv. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "apply.h"
#include "backup.h"
#include "boot.h"
#include "cfg.h"
#include "clock.h"
#include "confirm.h"
#include "dbg.h"
#include "dns.h"
#include "flash.h"
#include "fw.h"
#include "hw.h"
#include "import.h"
#include "log.h"
#include "omci.h"
#include "safe.h"
#include "show.h"
#include "util.h"

#ifndef ODI_VERSION
#define ODI_VERSION "dev"
#endif

#include "ctl.h"
#include "reference.h"

static int usage(void);
static const char *usage_text(void);

/* ---- commands ---- */

static int cmd_set(int argc, char **argv, int unset)
{
	char e[256], v[256];
	int have, k;

	/* There are no options: every word after the key is a value, a
	 * leading - too (-15). A "--" before or after the key is dropped,
	 * for scripts that add one by habit. */
	if (argc > 0 && !strcmp(argv[0], "--")) {
		argc--;
		argv++;
	}
	if (argc > 1 && !strcmp(argv[1], "--")) {
		argv[1] = argv[0];
		argc--;
		argv++;
	}
	if (argc < (unset ? 1 : 2) || (unset && argc != 1))
		return usage();
	if ((k = reg_find(argv[0])) < 0)
		return err1("unknown key %s (odi config keys lists them)", argv[0]);
	if (lock_run() || load_pending(&ca, &have))
		return 1;
	if (unset)
		cfg_unset(&ca, k);
	else if (cfg_set_args(&ca, k, argc - 1, argv + 1, e, sizeof(e)))
		return err1("%s", e);
	if (write_cfg(P_PENDING, &ca))
		return 1;
	cfg_fmt(&ca, k, 0, v, sizeof(v));
	printf("%s = %s%s  (pending; %s)\n", reg_keys[k].path, v, unset ? " (default)" : "",
	       reg_class_name(reg_keys[k].aclass));
	return 0;
}

static void print_diff(const struct cfg *from, const struct cfg *to)
{
	char a[256], b[256];
	struct plan p;
	int i;

	plan_build(from, to, &p);
	for (i = 0; i < p.n; i++) {
		int k = p.keys[i];

		cfg_fmt(from, k, 0, a, sizeof(a));
		cfg_fmt(to, k, 0, b, sizeof(b));
		printf("  %-38s %s -> %s  [%s%s]\n", reg_keys[k].path, a, b,
		       reg_class_name(reg_keys[k].aclass),
		       reg_keys[k].flags & KF_CONFIRM ? ", confirm" : "");
	}
	if (p.unknown)
		printf("  (unknown keys differ)\n");
	if (!p.n && !p.unknown)
		printf("  no differences\n");
}

static int cmd_diff(int argc, char **argv)
{
	int have, against = P_APPLIED;

	if (argc > 1)
		return usage();
	if (argc == 1) {
		if (!strcmp(argv[0], "startup"))
			against = P_STARTUP;
		else if (strcmp(argv[0], "applied"))
			return usage();
	}
	if (load_pending(&ca, &have))
		return 1;
	if (against == P_STARTUP) {
		if (load(&cb, P_STARTUP) < 0)
			return 1;
	} else if (load_applied(&cb)) {
		return 1;
	}
	printf("%s -> %s:\n", against == P_STARTUP ? "startup" : "applied",
	       have ? "pending" : "applied");
	print_diff(&cb, &ca);
	show_reboot_line(stdout);
	return 0;
}

static int ask_yes(const char *q)
{
	char line[16];

	if (!isatty(0))
		return 0;
	fprintf(stderr, "%s [y/N] ", q);
	if (!fgets(line, sizeof(line), stdin))
		return 0;
	return line[0] == 'y' || line[0] == 'Y';
}

/* odi.toml for a reboot-class apply: the file as it is (none: the
 * defaults the boot ran on) with only the plan's reboot-class keys taken
 * from to. Live changes stay unsaved until odi config save. 0 or 1. */
static int startup_merge(const struct plan *p, const struct cfg *to, struct cfg *startup)
{
	char e[256];
	int i, k;

	if (load(startup, P_STARTUP) < 0)
		return 1;
	for (i = 0; i < p->n; i++) {
		k = p->keys[i];
		if (reg_keys[k].aclass == AC_REBOOT && cfg_copy_key(startup, to, k, e, sizeof(e)))
			return err1("%s: %s", odi_path(P_STARTUP), e);
	}
	return 0;
}

/* A plain apply that failed: the steps that worked go back, as an apply
 * --confirm's rollback does, so the stick runs applied.toml again. */
static void undo_apply(const struct cfg *from, const struct cfg *to)
{
	struct plan back;
	int bad;

	plan_build(to, from, &back);
	printf("rolling back %d key%s\n", back.n, back.n == 1 ? "" : "s");
	bad = apply_run(&back, to, from, odi_hw(), stdout);
	if (bad)
		fprintf(stderr,
			"odi: rolling back: %d step%s failed too; the stick may not run "
			"what applied.toml says until odi config apply succeeds\n",
			bad, bad == 1 ? "" : "s");
}

static int cmd_apply(int argc, char **argv)
{
	static struct cfg startup; /* odi.toml with this apply's reboot keys */
	char e[256];
	long timeout = 0;
	int have, i, bad;
	struct plan p;
	struct cstate s;
	unsigned act;

	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--confirm") && i + 1 < argc) {
			if ((timeout = confirm_parse_time(argv[++i])) < 0)
				return err1("--confirm takes a time between 30s and 24h (e.g. 5m)");
		} else
			return usage();
	}
	if (safe_active(e, sizeof(e)))
		return err1(
		    "SAFE MODE (%s): the running config is the defaults and odi.toml is not "
		    "applied; fix it with odi set and odi config save, then odi system "
		    "safe-mode off and reboot",
		    e);
	if (lock_run() || load_pending(&cb, &have) || load_applied(&ca))
		return 1;
	if (!have) {
		printf("nothing to apply (no pending changes)\n");
		return 0;
	}
	if (cfg_validate(&cb, e, sizeof(e)))
		return err1("%s", e);
	plan_build(&ca, &cb, &p);
	if (!p.n && !p.unknown) {
		unlink(odi_path(P_PENDING));
		printf("no changes\n");
		return 0;
	}
	if (p.confirm && !timeout) {
		fprintf(stderr, "odi: these changes can cut off management; apply them with "
				"--confirm <time>:\n");
		for (i = 0; i < p.n; i++)
			if (reg_keys[p.keys[i]].flags & KF_CONFIRM)
				fprintf(stderr, "  %s\n", reg_keys[p.keys[i]].path);
		return 1;
	}
	if (p.mac && cfg_key_equal(&ca, &cb, K("identity.mac")) !=
			 cfg_key_equal(&ca, &cb, K("identity.mac_key")))
		return err1("identity.mac and identity.mac_key change together");
	if (p.reboot && access(odi_path(P_CFGFAIL), F_OK) == 0)
		return err1("the config partition is not mounted: reboot keys could not reach the "
			    "next boot; not applied");
	if (p.reboot && startup_merge(&p, &cb, &startup))
		return err1("odi.toml cannot take the reboot keys; not applied");
	state_load(&s);
	act = confirm_step(&s, CE_APPLY, mono_now(), (unsigned)timeout, p.reboot);
	if (act & CA_REFUSE)
		return err1("an apply is waiting for confirmation: odi config confirm, or odi "
			    "config rollback");
	s.mac = p.mac;
	printf("applying %d change%s:\n", p.n, p.n == 1 ? "" : "s");
	print_diff(&ca, &cb);
	if (act & CA_SAVE_POINT) {
		if (write_cfg(P_ROLLBACK, &ca))
			return 1;
		if (p.reboot) {
			struct stat st;

			/* What the next boot would have run: odi.toml, or no
			 * file (a rollback then removes the one this writes). */
			if (stat(odi_path(P_STARTUP), &st) == 0) {
				if (load(&ca, P_STARTUP) < 0 || write_cfg(P_STARTUP_PREV, &ca) ||
				    load_applied(&ca))
					return 1;
			} else if (unlink(odi_path(P_STARTUP_PREV)) < 0 && errno != ENOENT) {
				return err1("%s: %s", odi_path(P_STARTUP_PREV), strerror(errno));
			}
		}
		if (state_save(&s))
			return 1;
	}
	bad = apply_run(&p, &ca, &cb, odi_hw(), stdout);
	if (bad) {
		if (s.st == CS_ARMED) {
			fprintf(stderr, "odi: %d step%s failed; rolling back\n", bad,
				bad == 1 ? "" : "s");
			/* The steps before the failure did take: roll back
			 * from what was applied, not from applied.toml. */
			write_cfg(P_APPLIED, &cb);
			do_rollback(stdout);
		} else {
			fprintf(stderr, "odi: %d step%s failed; rolling back\n", bad,
				bad == 1 ? "" : "s");
			undo_apply(&ca, &cb);
			fprintf(stderr,
				"odi: the pending config is kept: fix it and run odi config "
				"apply again\n");
		}
		return 1;
	}
	if (write_cfg(P_APPLIED, &cb))
		return 1;
	if (p.reboot) {
		if (write_cfg(P_STARTUP, &startup))
			return 1;
		printf("startup config written; reboot to use it\n");
	}
	unlink(odi_path(P_PENDING));
	if (act & CA_START_TIMER) {
		printf("run `odi config confirm` within %ld s, or this is rolled back%s\n", timeout,
		       p.reboot ? " (also after the reboot)" : "");
		spawn_timer(s.id);
	}
	return 0;
}

static int cmd_confirm(void)
{
	struct cstate s;
	unsigned act;

	if (lock_run())
		return 1;
	state_load(&s);
	act = confirm_step(&s, CE_CONFIRM, mono_now(), 0, 0);
	if (act & CA_REFUSE)
		return err1("nothing is waiting for confirmation");
	unlink(odi_path(P_ROLLBACK));
	unlink(odi_path(P_STARTUP_PREV));
	if (state_save(&s))
		return 1;
	printf("confirmed\n");
	return 0;
}

/* At boot, before the config is loaded (`odi init config` will call
 * this): a confirm armed before the reboot becomes a trial; a trial that
 * was never confirmed puts the old startup config back. */
/* Safe mode: the pending edits of odi.toml go to odi.toml. */
static int save_safe(const struct cfg *c, int have)
{
	char e[256];

	if (!have) {
		printf("nothing to save (no pending changes to odi.toml)\n");
		return 0;
	}
	if (cfg_validate(c, e, sizeof(e)))
		return err1("%s", e);
	if (write_cfg(P_STARTUP, c))
		return 1;
	unlink(odi_path(P_PENDING));
	printf("saved to %s (SAFE MODE: used once safe mode is off and the stick reboots)\n",
	       odi_path(P_STARTUP));
	return 0;
}

static int cmd_save(void)
{
	struct cstate s;
	int have, r;
	size_t n;

	if (lock_run())
		return 1;
	state_load(&s);
	if (s.st != CS_IDLE)
		return err1("an apply is waiting for confirmation: confirm it first");
	if (access(odi_path(P_CFGFAIL), F_OK) == 0)
		return err1("the config partition is not mounted (see the boot log); not saving");
	if (load_pending(&cb, &have))
		return 1;
	if (safe_active(NULL, 0))
		return save_safe(&cb, have);
	if (have)
		fprintf(stderr, "odi: note: pending changes are not saved; apply them first\n");
	if (load_applied(&ca))
		return 1;
	n = cfg_write(&ca, wbuf, sizeof(wbuf));
	if (n == (size_t)-1)
		return err1("configuration too large");
	r = atomic_write(odi_path(P_STARTUP), wbuf, n);
	if (r < 0)
		return err1("%s: %s", odi_path(P_STARTUP), strerror(errno));
	printf(r == 1 ? "startup config already up to date\n" : "saved to %s\n", odi_path(P_STARTUP));
	return 0;
}

static int cmd_config_show(int argc, char **argv)
{
	int all = 0, reveal = 0, which = -1, have = 0, i, k;
	const char *table = "";
	char v[1200];

	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--all"))
			all = 1;
		else if (!strcmp(argv[i], "--reveal"))
			reveal = 1;
		else if (!strcmp(argv[i], "pending"))
			which = P_PENDING;
		else if (!strcmp(argv[i], "applied"))
			which = P_APPLIED;
		else if (!strcmp(argv[i], "startup"))
			which = P_STARTUP;
		else
			return usage();
	}
	if (which == P_STARTUP) {
		if (load(&ca, P_STARTUP) < 0)
			return 1;
	} else if (which == P_APPLIED) {
		if (load_applied(&ca))
			return 1;
	} else if (load_pending(&ca, &have)) {
		return 1;
	}
	for (k = 0; k < reg_nkeys; k++) {
		const char *path = reg_keys[k].path, *dot = strrchr(path, '.');
		size_t tl = (size_t)(dot - path);

		if (!all && !cfg_is_set(&ca, k))
			continue;
		if (strlen(table) != tl || strncmp(table, path, tl)) {
			printf("%s[%.*s]\n", *table ? "\n" : "", (int)tl, path);
			{
				static char t[TOML_PATH_MAX];

				snprintf(t, sizeof(t), "%.*s", (int)tl, path);
				table = t;
			}
		}
		cfg_fmt(&ca, k, reveal, v, sizeof(v));
		printf("%s = %s%s\n", dot + 1, v, cfg_is_set(&ca, k) ? "" : "  # default");
	}
	if (ca.nunk)
		printf("\n# unknown keys (kept as they are):\n");
	for (i = 0; i < ca.nunk; i++) {
		cfg_fmt_unknown(&ca, i, v, sizeof(v));
		printf("# %s = %s\n", ca.unk[i].path, v);
	}
	return 0;
}

static int cmd_keys(void)
{
	char d[200];
	int k;

	for (k = 0; k < reg_nkeys; k++) {
		const struct key *kd = &reg_keys[k];

		cfg_fmt(cfg_defaults(), k, 1, d, sizeof(d));
		printf("%-40s %-13s%s default %s\n    %s\n", kd->path, reg_class_name(kd->aclass),
		       kd->flags & KF_CONFIRM ? " confirm" : "", d, kd->help);
		if (kd->type == VT_ENUM) {
			int e;

			printf("    one of:");
			for (e = 0; kd->enums[e]; e++)
				printf(" %s", kd->enums[e]);
			printf("\n");
		} else if (kd->type == VT_INT) {
			printf("    %lld..%lld\n", kd->min, kd->max);
		}
	}
	return 0;
}

static int cmd_config(int argc, char **argv)
{
	if (argc < 1)
		return usage();
	if (!strcmp(argv[0], "diff"))
		return cmd_diff(argc - 1, argv + 1);
	if (!strcmp(argv[0], "apply"))
		return cmd_apply(argc - 1, argv + 1);
	if (!strcmp(argv[0], "confirm") && argc == 1)
		return cmd_confirm();
	if (!strcmp(argv[0], "rollback") && argc == 1)
		return lock_run() ? 1 : do_rollback(stdout);
	if (!strcmp(argv[0], "save") && argc == 1)
		return cmd_save();
	if (!strcmp(argv[0], "show"))
		return cmd_config_show(argc - 1, argv + 1);
	if (!strcmp(argv[0], "keys") && argc == 1)
		return cmd_keys();
	if (!strcmp(argv[0], "keys") && argc == 2 && !strcmp(argv[1], "--markdown"))
		return odi_reference(usage_text(), stdout);
	if (!strcmp(argv[0], "tick") && argc == 1)
		return lock_run() ? 1 : do_tick(stdout);
	if (!strcmp(argv[0], "boot") && argc == 1)
		return do_boot(stdout);
	return usage();
}

/* name: resolve it once, or NULL */
static int show_dns(const char *name)
{
	static struct dnsc d;
	char a[16], e[160];
	unsigned long addr;
	int k;

	if (load_applied(&ca))
		return 1;
	dns_init(&d);
	dns_config(&d, &ca);
	if (!d.nsrv)
		printf("resolvers   none (set management.dns or management.gateway)\n");
	for (k = 0; k < d.nsrv; k++) {
		fmt_ipv4(d.srv[k], a, sizeof(a));
		printf("%-12s%s:%u%s\n", k ? "" : "resolvers", a, d.port[k],
		       cfg_list_n(&ca, K("management.dns")) ? "" : "  (management.gateway)");
	}
	if (!name)
		return 0;
	if (dns_resolve_once(&ca, name, 3000, &addr, e, sizeof(e)))
		return err1("%s", e);
	fmt_ipv4(addr, a, sizeof(a));
	printf("%-12s%s\n", name, a);
	return 0;
}

static int cmd_log(int argc, char **argv)
{
	static struct lrec x;
	struct ring r;
	struct stat st, cur;
	char line[LOG_LINE_MAX];
	long last = -1;
	uint32_t pos, end;
	int follow = 0, lost = 0, i;

	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "-f"))
			follow = 1;
		else if (!strcmp(argv[i], "-n") && i + 1 < argc && argv[i + 1][0] >= '0' &&
			 argv[i + 1][0] <= '9')
			last = (long)str_num(argv[++i], 0, LONG_MAX);
		else
			return usage();
	}
	if (ring_open_ro(&r, odi_path(P_LOGRING)))
		return err1("%s: %s (odi daemon keeps the log)", odi_path(P_LOGRING),
			    strerror(errno));
	/* What the ring holds now: the daemon keeps writing while this
	 * reads, and -n counts back from here. */
	end = ring_head(&r);
	pos = last >= 0 ? ring_last(&r, end, last) : ring_tail(&r);
	for (;;) {
		while (follow ? ring_get(&r, &pos, &x, &lost)
			      : ring_get_until(&r, &pos, end, &x, &lost)) {
			log_fmt_local(&x, line, sizeof(line));
			puts(line);
		}
		if (lost) {
			fprintf(stderr,
				"odi log: some lines were overwritten before they were read\n");
			lost = 0;
		}
		if (!follow)
			break;
		if (fflush(stdout) == EOF)
			return 1;
		poll(NULL, 0, 250);
		/* a resized ring is a new file */
		if (stat(odi_path(P_LOGRING), &st) == 0 && fstat(r.fd, &cur) == 0 &&
		    cur.st_ino != st.st_ino) {
			ring_close(&r);
			if (ring_open_ro(&r, odi_path(P_LOGRING)))
				return err1("%s: %s", odi_path(P_LOGRING), strerror(errno));
			pos = ring_head(&r);
		}
	}
	ring_close(&r);
	return 0;
}

static void safe_banner(void)
{
	char why[160];

	if (safe_active(why, sizeof(why)))
		printf("SAFE MODE   %s; odi.toml is not used (odi show system)\n", why);
}

static int show_system(const struct hw_ro *ro)
{
	char why[160], vf[128], base[40];
	int n = safe_boots(), t;
	long r = ro->read_file(ro->ctx, "/etc/version", vf, sizeof(vf) - 1);

	vf[r > 0 ? r : 0] = 0;
	stock_base(vf, base, sizeof(base));
	/* odi is the firmware; the stock release is only what it is built on */
	printf("odi         %s\nstock base  %s\n", ODI_VERSION, base);
	if (safe_active(why, sizeof(why)))
		printf(
		    "mode        SAFE MODE: %s\n"
		    "            running on the defaults with the baked SSH keys, no omci_app;\n"
		    "            odi set + odi config save fix odi.toml, then odi system safe-mode "
		    "off and reboot\n",
		    why);
	else
		printf("mode        normal\n");
	t = safe_threshold();
	if (t)
		printf("boots       %d in a row not healthy yet (safe mode after %d)\n", n, t);
	else
		printf("boots       %d in a row not healthy yet (safe mode off: "
		       "system.safe_mode.boots = 0)\n",
		       n);
	return fw_status(ro, stdout);
}

static int cmd_show(int argc, char **argv)
{
	struct hw *hw = odi_hw();
	struct hw_ro ro = hw_readonly(hw);
	const char *area = argc ? argv[0] : "status";

	if (!strcmp(area, "counters")) {
		unsigned ports = 0;
		int all = 0, clear = 0, i, rc;

		for (i = 1; i < argc; i++) {
			if (!strcmp(argv[i], "lan"))
				ports |= 1;
			else if (!strcmp(argv[i], "pon"))
				ports |= 2;
			else if (!strcmp(argv[i], "--all"))
				all = 1;
			else if (!strcmp(argv[i], "--clear"))
				clear = 1;
			else
				return usage();
		}
		if (!ports)
			ports = 3;
		show_counters(&ro, ports, all, stdout);
		for (i = 0; clear && i < 2; i++) {
			uint8_t b[RT_BUF_MAX];
			char e[48];

			if (!(ports & (1u << i)))
				continue;
			rt_enc_stat_reset(b, i ? RT_PORT_PON : RT_PORT_LAN);
			if ((rc = rt_do_set(&hw->rt, RT_STAT_RESET, b)))
				return err1("clearing %s counters: %s", i ? "pon" : "lan",
					    rt_strerr(rc, e, sizeof(e)));
			printf("%s counters cleared\n", i ? "pon" : "lan");
		}
		return 0;
	}
	if (!strcmp(area, "dns")) {
		const char *name = NULL;
		int i;

		/* a loop over argc, as for counters: gcc -fanalyzer loses
		 * track of argc through odi_main and flags argv[1] */
		for (i = 1; i < argc; i++) {
			if (name)
				return usage();
			name = argv[i];
		}
		return show_dns(name);
	}
	if (argc > 1)
		return usage();
	if (!strcmp(area, "pon"))
		return show_pon(&ro, stdout);
	if (!strcmp(area, "optics"))
		return show_optics(&ro, stdout);
	/* what runs: reboot-class keys as this boot started */
	if (load_running(&ca))
		return 1;
	if (!strcmp(area, "system"))
		return show_system(&ro);
	if (!strcmp(area, "status")) {
		safe_banner();
		return show_status(&ro, &ca, stdout);
	}
	if (!strcmp(area, "identity"))
		return show_identity(&ro, &ca, stdout);
	if (!strcmp(area, "omci"))
		return show_omci(&ro, &ca, stdout);
	if (!strcmp(area, "time"))
		return show_time(hw, &ca, stdout);
	return usage();
}

static int cmd_probe(int argc, char **argv)
{
	struct hw_ro ro = hw_readonly(odi_hw());

	if (argc > 1 || (argc == 1 && strcmp(argv[0], "-v")))
		return usage();
	return probe_run(&ro, argc == 1, stdout);
}

/* Stock settings -> pending.toml, for review with `odi config diff`.
 * (`odi init` does the same into odi.toml on a first boot.) */
static int cmd_import(int argc, char **argv)
{
	static struct xmlvals x;
	char e[256];
	int have, n, a, b;

	(void)argv;
	if (argc)
		return usage();
	memset(&x, 0, sizeof(x));
	a = xml_read_file(odi_path(P_XML_HS), &x, e, sizeof(e));
	if (a < 0)
		return err1("%s", e);
	b = xml_read_file(odi_path(P_XML_CS), &x, e, sizeof(e));
	if (b < 0)
		return err1("%s", e);
	if (a && b)
		return err1("no stock settings (%s, %s)", odi_path(P_XML_HS), odi_path(P_XML_CS));
	if (lock_run() || load_pending(&ca, &have))
		return 1;
	n = import_map(&x, &ca, stdout);
	if (cfg_validate(&ca, e, sizeof(e)))
		return err1("imported settings are inconsistent: %s", e);
	if (write_cfg(P_PENDING, &ca))
		return 1;
	printf("%d stock setting%s imported into the pending config; review with odi config diff\n",
	       n, n == 1 ? "" : "s");
	return 0;
}

static int cmd_backup(int argc, char **argv)
{
	char created[96], t[32], e[256] = "";
	FILE *out = stdout;
	int fd;

	if (argc > 1)
		return usage();
	if (!argc && isatty(1))
		return err1("the backup holds secrets: redirect it to a file, or name one");
	if (access(odi_path(P_CFGFAIL), F_OK) == 0)
		return err1("the config partition is not mounted; nothing to back up");
	if (argc) {
		if ((fd = open(argv[0], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)) < 0 ||
		    !(out = fdopen(fd, "w")))
			return err1("%s: %s", argv[0], strerror(errno));
	}
	{
		const struct hw *h = odi_hw();

		fmt_time(h->clock_now(h->ctx) / 1000000, TF_ISO, t, sizeof(t));
	}
	snprintf(created, sizeof(created), "%sZ odi %s", t, ODI_VERSION);
	if (lock_run() || bk_write(out, created, e, sizeof(e))) {
		if (argc) {
			fclose(out);
			unlink(argv[0]);
		}
		return e[0] ? err1("%s", e) : 1;
	}
	if (argc && fclose(out))
		return err1("%s: %s", argv[0], strerror(errno));
	if (argc)
		printf("backup written to %s (it holds secrets: keep it safe)\n", argv[0]);
	return 0;
}

/* Files differ? 1 differ or new, 0 the same. */
static int file_differs(const char *a, const char *b)
{
	static char x[4096], y[4096];
	FILE *f = fopen(a, "rb"), *g = fopen(b, "rb");
	size_t n, m;
	int d = 0;

	if (!f || !g) {
		d = 1;
		goto out;
	}
	for (;;) {
		n = fread(x, 1, sizeof(x), f);
		m = fread(y, 1, sizeof(y), g);
		if (n != m || memcmp(x, y, n)) {
			d = 1;
			break;
		}
		if (n < sizeof(x)) { /* the end of both, or an error */
			d = ferror(f) || ferror(g);
			break;
		}
	}
out:
	if (f)
		fclose(f);
	if (g)
		fclose(g);
	return d;
}

static int copy_file(const char *from, int to)
{
	static char buf[BK_FILE_MAX + 1];
	FILE *f = fopen(from, "rb");
	size_t n;

	if (!f)
		return -1;
	n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	if (n > BK_FILE_MAX)
		return -1;
	return atomic_write(odi_path(to), buf, n) < 0 ? -1 : 0;
}

static int restore(int argc, char **argv, const char *stage)
{
	struct bk_info info;
	struct plan p;
	char sp[340], e[256], tm[16] = "";
	const char *file = NULL;
	FILE *in = stdin;
	int force = 0, safe = safe_active(NULL, 0), i, f, rc;

	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--force"))
			force = 1;
		else if (!strcmp(argv[i], "--confirm") && i + 1 < argc) {
			if (confirm_parse_time(argv[++i]) < 0)
				return err1("--confirm takes a time between 30s and 24h (e.g. 5m)");
			snprintf(tm, sizeof(tm), "%s", argv[i]);
		} else if (argv[i][0] != '-' && !file)
			file = argv[i];
		else
			return usage();
	}
	if (access(odi_path(P_CFGFAIL), F_OK) == 0)
		return err1("the config partition is not mounted; nothing can be restored to it");
	if (!file && isatty(0))
		return err1("stream the backup on stdin, or name the file");
	if (lock_run())
		return 1;
	if (file && !(in = fopen(file, "rb")))
		return err1("%s: %s", file, strerror(errno));
	/* 1. check everything, write nothing */
	rc = bk_read(in, stage, &info, e, sizeof(e));
	if (file)
		fclose(in);
	if (rc)
		return err1("%s; nothing restored", e);
	bk_stage_path(stage, BKF_TOML, sp, sizeof(sp));
	cfg_init(&cb);
	if (cfg_load_file(&cb, sp, NULL, e, sizeof(e)) < 0 || cfg_validate(&cb, e, sizeof(e)))
		return err1("the backup's odi.toml: %s; nothing restored", e);
	if (load_applied(&ca))
		return 1;
	plan_build(&ca, &cb, &p);
	if (p.mac && cfg_key_equal(&ca, &cb, K("identity.mac")) !=
			 cfg_key_equal(&ca, &cb, K("identity.mac_key")))
		return err1(
		    "the backup changes only one of identity.mac and mac_key; nothing restored");
	if (safe && p.mac)
		return err1("SAFE MODE: the backup changes identity.mac; leave safe mode first "
			    "(odi system safe-mode off, reboot); nothing restored");
	if (!safe && p.confirm && !tm[0]) {
		fprintf(stderr, "odi: the backup changes settings that can cut off management; "
				"restore it with --confirm <time>:\n");
		for (i = 0; i < p.n; i++)
			if (reg_keys[p.keys[i]].flags & KF_CONFIRM)
				fprintf(stderr, "  %s\n", reg_keys[p.keys[i]].path);
		return 1;
	}
	/* 2. what changes, and the go-ahead */
	printf("backup from %s\n", info.created);
	for (f = 0; f < BKF_N; f++) {
		bk_stage_path(stage, f, sp, sizeof(sp));
		printf("  %-26s %s\n", bk_name(f),
		       !info.have[f] ? "not in the backup: left as it is"
		       : file_differs(sp, odi_path(bk_paths[f])) ? "replaced"
								 : "the same");
	}
	if (p.n || p.unknown) {
		printf("running config -> backup:\n");
		print_diff(&ca, &cb);
	}
	if (!force) {
		if (!file)
			return err1("the backup came on stdin: add --force to restore it");
		if (!ask_yes("Restore it?"))
			return err1("not restored");
	}
	/* 3. the files, then the config through apply (the --confirm guard) */
	for (f = BKF_HOSTKEY; f < BKF_N; f++) {
		bk_stage_path(stage, f, sp, sizeof(sp));
		if (info.have[f] && copy_file(sp, bk_paths[f]))
			return err1("%s: %s", odi_path(bk_paths[f]), strerror(errno));
	}
	if (safe) {
		if (write_cfg(P_STARTUP, &cb))
			return 1;
		printf(
		    "restored to %s (SAFE MODE: odi system safe-mode off and reboot to run it)\n",
		    odi_path(P_STARTUP));
		return 0;
	}
	if (write_cfg(P_PENDING, &cb))
		return 1;
	{
		char conf[] = "--confirm";
		char *av[3] = { conf, tm, NULL };
		struct cstate s;

		if (cmd_apply(tm[0] ? 2 : 0, av))
			return err1(
			    "files restored; the config is pending (odi config diff, apply)");
		state_load(&s);
		if (s.st != CS_IDLE) {
			printf("restored; odi config confirm in time, then odi config save\n");
			return 0;
		}
	}
	return cmd_save();
}

/* The staged files hold secrets: gone afterwards, whatever happened. */
static void unstage(const char *stage)
{
	char sp[340];
	int f;

	for (f = 0; f < BKF_N; f++) {
		bk_stage_path(stage, f, sp, sizeof(sp));
		unlink(sp);
	}
	rmdir(stage);
}

static int cmd_restore(int argc, char **argv)
{
	char stage[300];
	int rc;

	snprintf(stage, sizeof(stage), "%s/restore", odi_path(P_RUNDIR));
	unstage(stage);
	rc = restore(argc, argv, stage);
	unstage(stage);
	return rc;
}

static int cmd_system(int argc, char **argv)
{
	const struct hw *hw = odi_hw();
	struct hw_ro ro = hw_readonly(hw);
	const char *mpath = NULL, *file = NULL;
	struct manifest m;
	char err[160];
	int i, fd = 0, rc, commit = 0;

	if (argc >= 1 && !strcmp(argv[0], "backup"))
		return cmd_backup(argc - 1, argv + 1);
	if (argc >= 1 && !strcmp(argv[0], "restore"))
		return cmd_restore(argc - 1, argv + 1);
	if (argc >= 1 && !strcmp(argv[0], "safe-mode")) {
		if (argc == 1)
			return show_system(&ro);
		if (argc != 2 || strcmp(argv[1], "off"))
			return usage();
		if (lock_run())
			return 1;
		if (access(odi_path(P_CFGFAIL), F_OK) == 0)
			return err1("the config partition is not mounted; nothing to clear");
		if (safe_off())
			return err1("%s: %s", odi_path(P_BOOTS), strerror(errno));
		printf(safe_active(NULL, 0)
			   ? "boot-loop count cleared: the next boot uses odi.toml "
			     "(reboot to leave safe mode)\n"
			   : "boot-loop count cleared\n");
		return 0;
	}
	if (argc < 2 || strcmp(argv[0], "firmware"))
		return usage();
	if (!strcmp(argv[1], "status") && argc == 2)
		return fw_status(&ro, stdout);
	if (strcmp(argv[1], "install"))
		return usage();
	for (i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "--manifest") && i + 1 < argc)
			mpath = argv[++i];
		else if (!strcmp(argv[i], "--commit"))
			commit = 1;
		else if (argv[i][0] != '-' && !file)
			file = argv[i];
		else
			return usage();
	}
	if (lock_run())
		return 1;
	if (commit)
		return mpath || file ? usage() : fw_commit(hw, stdout);
	if (!mpath)
		return err1("%s", "--manifest takes the build's <rootfs.bin>.manifest "
				  "(fw/build-image.sh writes it)");
	if (fw_manifest_read(mpath, 1, &m, err, sizeof(err)))
		return err1("invalid manifest: %s; nothing written", err);
	if (file && (fd = open(file, O_RDONLY)) < 0)
		return err1("%s: %s", file, strerror(errno));
	if (!file && isatty(0))
		return err1("stream the image on stdin, or name the file");
	rc = fw_install(hw, fd, &m, stdout);
	if (file)
		close(fd);
	return rc;
}

static int cmd_daemon(int argc, char **argv)
{
	int passes = 0, fg = 0, i;

	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--passes") && i + 1 < argc)
			passes = (int)str_num(argv[++i], 0, INT_MAX);
		else if (!strcmp(argv[i], "--foreground"))
			fg = 1;
		else
			return usage();
	}
	if (daemon_pid())
		return err1("odi daemon is already running (pid %d)", daemon_pid());
	/* its lines go to the log ring; to stderr too when watched */
	return odi_daemon(odi_hw(), passes, fg || passes ? stderr : NULL);
}

/* /bin/nv: omci_app runs `nv setenv sw_active|sw_commit|sw_tryactive`
 * when the OLT activates or commits an image. Those are refused (only
 * `odi system firmware install` changes banks, through nv.real itself);
 * everything else goes to the real nv. */
static int nv_main(int argc, char **argv)
{
	static const char *const guarded[] = { "sw_active", "sw_commit", "sw_tryactive",
					       "sw_commit_later", NULL };
	int k;

	if (argc >= 3 && !strcmp(argv[1], "setenv")) {
		for (k = 0; guarded[k]; k++) {
			if (!strcmp(argv[2], guarded[k])) {
				fprintf(stderr, "nv: %s is managed by odi; not changed\n", argv[2]);
				kmsg_line(4, "odi: refused nv setenv %s", argv[2]);
				return 1;
			}
		}
	}
	argv[0] = exec_arg(ODI_NV_REAL);
	execv(ODI_NV_REAL, argv);
	fprintf(stderr, "nv: %s: %s\n", ODI_NV_REAL, strerror(errno));
	return 127;
}

/* ---- the command table: dispatch and usage text in one place ---- */

static int run_show(int argc, char **argv)
{
	return cmd_show(argc - 1, argv + 1);
}

static int run_set(int argc, char **argv)
{
	return cmd_set(argc - 1, argv + 1, 0);
}

static int run_unset(int argc, char **argv)
{
	return cmd_set(argc - 1, argv + 1, 1);
}

static int run_config(int argc, char **argv)
{
	return cmd_config(argc - 1, argv + 1);
}

static int run_probe(int argc, char **argv)
{
	return cmd_probe(argc - 1, argv + 1);
}

static int run_import(int argc, char **argv)
{
	return cmd_import(argc - 1, argv + 1);
}

static int run_system(int argc, char **argv)
{
	return cmd_system(argc - 1, argv + 1);
}

static int run_log(int argc, char **argv)
{
	return cmd_log(argc - 1, argv + 1);
}

static int run_init(int argc, char **argv)
{
	(void)argv;
	return argc != 1 ? usage() : odi_init(odi_hw(), stdout) != 0;
}

static int run_daemon(int argc, char **argv)
{
	return cmd_daemon(argc - 1, argv + 1);
}

static int run_sshd(int argc, char **argv)
{
	(void)argv;
	return argc != 1 ? usage() : odi_sshd(odi_hw());
}

static int run_clock(int argc, char **argv)
{
	if (argc != 2 || strcmp(argv[1], "save"))
		return usage();
	return clock_save(odi_hw(), 0) < 0 ? err1("%s: %s", odi_path(P_CLOCK), strerror(errno)) : 0;
}

static int run_version(int argc, char **argv)
{
	(void)argv;
	return argc != 1 ? usage() : fw_print_version(ODI_VERSION, stdout);
}

static int run_short_version(int argc, char **argv)
{
	(void)argv;
	return argc != 1 ? usage() : printf("odi %s\n", ODI_VERSION) < 0;
}

#ifdef ODI_DEBUG
static int run_debug_log(int argc, char **argv)
{
	return cmd_debug_log(argc - 1, argv + 1);
}

static int run_debug_probe(int argc, char **argv)
{
	return cmd_debug_probe(argc - 1, argv + 1);
}
#endif

/* Each command: its name, its handler (argv[0] is the name) and its
 * usage lines. usage() and the Commands section of
 * docs/odi-reference.md are made from these lines, so a command cannot
 * exist without them. */
static const struct command {
	const char *name;
	int (*run)(int argc, char **argv);
	const char *usage;
} commands[] = {
	{ "show", run_show,
	  "odi show [status|system|identity|pon|optics|omci|time]\n"
	  "odi show dns [<name>]         resolvers; resolve a name once\n"
	  "odi show counters [lan|pon] [--all] [--clear]\n" },
	{ "log", run_log,
	  "odi log [-f] [-n <lines>]     the log ring (odi daemon keeps it in RAM)\n" },
	{ "set", run_set,
	  "odi set <key> <value>...      change the pending config (values literal: -15)\n" },
	{ "unset", run_unset, "odi unset <key>               back to the default\n" },
	{ "config", run_config,
	  "odi config diff [applied|startup]\n"
	  "odi config apply [--confirm <time>]\n"
	  "odi config confirm | rollback | save\n"
	  "odi config show [pending|applied|startup] [--all] [--reveal]\n"
	  "odi config keys [--markdown]  --markdown: docs/odi-reference.md\n"
	  "odi config boot | tick        (for init and the daemon)\n" },
	{ "import", run_import,
	  "odi import                    stock lastgood*.xml -> pending config\n" },
	{ "system", run_system,
	  "odi system firmware install --manifest <rootfs.bin.manifest> [<image>]  (stdin if no "
	  "file)\n"
	  "odi system firmware install --commit\n"
	  "odi system firmware status\n"
	  "odi system safe-mode [off]    boot-loop safe mode; off: next boot normal\n"
	  "odi system backup [<file>]    odi.toml, identity, host key, stock XML\n"
	  "odi system restore [<file>] [--force] [--confirm <time>]\n" },
	{ "probe", run_probe, "odi probe [-v]                read-only RTDRV layout check\n" },
	{ "version", run_version,
	  "odi version                   odi's version and the image's manifest\n" },
	{ "--version", run_short_version, "odi --version                 odi's version only\n" },
	{ "init", run_init, "odi init                      (run by the image's init)\n" },
	{ "daemon",
	  run_daemon, "odi daemon [--foreground] [--passes <n>]  (run by the image's init; --passes: tests)\n" },
	{ "sshd", run_sshd, "odi sshd                      (run by the image's init)\n" },
	{ "clock", run_clock, "odi clock save                (at shutdown: the fake-hwclock)\n" },
	{ "flash", flash_main,
	  "odi flash get|set|all ...     the flash shim omci_app calls (also run as flash)\n" },
#ifdef ODI_DEBUG
	{ "debug-log", run_debug_log,
	  "odi debug-log [--fresh] boot|snap|fast|link|pon [text...]  (debug image)\n" },
	{ "debug-probe", run_debug_probe,
	  "odi debug-probe state|switch|pon|counters  (debug image)\n" },
#endif
};
#define NCOMMANDS (sizeof(commands) / sizeof(commands[0]))

/* "usage:\n", then every command's lines indented by two. */
static const char *usage_text(void)
{
	static char t[4096];
	size_t o = 0, i;
	const char *p, *nl;

	o += (size_t)snprintf(t, sizeof(t), "usage:\n");
	for (i = 0; i < NCOMMANDS; i++)
		for (p = commands[i].usage; *p && o < sizeof(t); p = nl + 1) {
			nl = strchr(p, '\n');
			o += (size_t)snprintf(t + o, sizeof(t) - o, "  %.*s\n", (int)(nl - p), p);
		}
	return t;
}

static int usage(void)
{
	fputs(usage_text(), stderr);
	return 2;
}

int main(int argc, char **argv)
{
	const char *base = strrchr(argv[0], '/');
	size_t i;
	int rc = 0, found = 0;

	base = base ? base + 1 : argv[0];
	if (!strcmp(base, "nv"))
		return nv_main(argc, argv);
	if (!strcmp(base, "flash"))
		return flash_main(argc, argv);
	for (i = 0; argc >= 2 && i < NCOMMANDS; i++)
		if (!strcmp(argv[1], commands[i].name)) {
			found = 1;
			rc = commands[i].run(argc - 1, argv + 1);
			break;
		}
	if (!found)
		rc = usage();
	hw_linux_close();
	unlock_run();
	if (fflush(stdout) == EOF)
		return 1;
	return rc;
}
