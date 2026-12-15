/* odi: the stick's management CLI. Also /bin/nv when called as nv. */
#include <errno.h>
#include <fcntl.h>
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
#include "cfg.h"
#include "confirm.h"
#include "hw.h"
#include "omci.h"
#include "show.h"
#include "util.h"

#ifndef ODI_VERSION
#define ODI_VERSION "dev"
#endif
#ifndef ODI_NV_REAL
#define ODI_NV_REAL "/bin/nv.real"
#endif

static struct cfg ca, cb;
static char wbuf[CFG_FILE_MAX + 1];

static int err1(const char *fmt, ...)
{
	va_list ap;

	fputs("odi: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	return 1;
}

static int usage(void)
{
	fputs("usage:\n"
	      "  odi show [status|identity|pon|optics|omci]\n"
	      "  odi show counters [lan|pon] [--all] [--clear]\n"
	      "  odi set <key> <value>...      change the pending config\n"
	      "  odi unset <key>               back to the default\n"
	      "  odi config diff [applied|startup]\n"
	      "  odi config apply [--confirm <time>] [--yes]\n"
	      "  odi config confirm | rollback | save\n"
	      "  odi config show [pending|applied|startup] [--all] [--reveal]\n"
	      "  odi config keys\n"
	      "  odi config boot | tick         (for init and the daemon)\n"
	      "  odi probe [-v]                read-only RTDRV layout check\n", stderr);
	return 2;
}

static int lock_fd = -1;

static int lock_run(void)
{
	if (lock_fd >= 0)
		return 0;
	if (ensure_dir(odi_path(P_RUNDIR)))
		return err1("%s: %s", odi_path(P_RUNDIR), strerror(errno));
	lock_fd = open(odi_path(P_LOCK), O_RDWR | O_CREAT, 0600);
	if (lock_fd < 0 || flock(lock_fd, LOCK_EX) < 0)
		return err1("%s: %s", odi_path(P_LOCK), strerror(errno));
	return 0;
}

static void unlock_run(void)
{
	if (lock_fd >= 0)
		close(lock_fd);
	lock_fd = -1;
}

/* 0 loaded, 1 missing, else an error was printed (returns -1). */
static int load(struct cfg *c, int which)
{
	char e[256];
	int r = cfg_load_file(c, odi_path(which), NULL, e, sizeof(e));

	if (r < 0) {
		err1("%s", e);
		return -1;
	}
	return r;
}

/* What is running: applied.toml, else the startup config, else defaults. */
static int load_applied(struct cfg *c)
{
	int r = load(c, P_APPLIED);

	if (r == 1)
		r = load(c, P_STARTUP);
	return r < 0 ? -1 : 0;
}

static int load_pending(struct cfg *c, int *have)
{
	int r = load(c, P_PENDING);

	*have = r == 0;
	if (r == 1)
		return load_applied(c);
	return r;
}

static int write_cfg(int which, const struct cfg *c)
{
	size_t n = cfg_write(c, wbuf, sizeof(wbuf));

	if (n == (size_t)-1)
		return err1("configuration larger than %d bytes", CFG_FILE_MAX);
	if (atomic_write(odi_path(which), wbuf, n) < 0)
		return err1("%s: %s", odi_path(which), strerror(errno));
	return 0;
}

/* ---- confirm state ---- */

static void state_load(struct cstate *s)
{
	char line[96];
	FILE *f = fopen(odi_path(P_STATE), "r");

	memset(s, 0, sizeof(*s));
	if (!f && !(f = fopen(odi_path(P_MARKER), "r")))
		return;
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "state=", 6))
			s->st = !strncmp(line + 6, "armed", 5) ? CS_ARMED :
				!strncmp(line + 6, "trial", 5) ? CS_TRIAL : CS_IDLE;
		else if (!strncmp(line, "reboot=", 7))
			s->reboot = atoi(line + 7);
		else if (!strncmp(line, "deadline=", 9))
			s->deadline = atoll(line + 9);
		else if (!strncmp(line, "timeout=", 8))
			s->timeout = (unsigned)strtoul(line + 8, NULL, 10);
		else if (!strncmp(line, "id=", 3))
			s->id = (unsigned)strtoul(line + 3, NULL, 10);
		else if (!strncmp(line, "mac=", 4))
			s->mac = atoi(line + 4);
		else if (!strncmp(line, "misses=", 7))
			s->misses = atoi(line + 7);
	}
	fclose(f);
}

static int state_save(const struct cstate *s)
{
	char t[192];
	int n, m;

	if (s->st == CS_IDLE) {
		unlink(odi_path(P_STATE));
		unlink(odi_path(P_MARKER));
		return 0;
	}
	n = snprintf(t, sizeof(t), "state=%s\nreboot=%d\ndeadline=%lld\ntimeout=%u\nid=%u\nmac=%d\n",
		     confirm_state_name(s->st), s->reboot, s->deadline, s->timeout, s->id, s->mac);
	/* Only a confirm that spans a reboot needs to be on flash, and the
	 * miss counter never goes there. */
	if (s->reboot && atomic_write(odi_path(P_MARKER), t, (size_t)n) < 0)
		return err1("%s: %s", odi_path(P_MARKER), strerror(errno));
	if (!s->reboot)
		unlink(odi_path(P_MARKER));
	m = n + snprintf(t + n, sizeof(t) - (size_t)n, "misses=%d\n", s->misses);
	if (atomic_write(odi_path(P_STATE), t, (size_t)m) < 0)
		return err1("%s: %s", odi_path(P_STATE), strerror(errno));
	return 0;
}

/* Carry out confirm-machine actions (s already stepped). */
static int run_actions(struct cstate *s, unsigned act, FILE *o)
{
	int bad = 0;

	if (act & CA_RESTORE_APPLIED) {
		struct plan p;

		if (load(&cb, P_ROLLBACK) != 0 || load_applied(&ca)) {
			fprintf(o, "odi: the rollback point is missing\n");
			bad++;
		} else {
			plan_build(&ca, &cb, &p);
			fprintf(o, "rolling back %d key%s\n", p.n, p.n == 1 ? "" : "s");
			bad += apply_run(&p, &ca, &cb, odi_hw(), o);
			bad += write_cfg(P_APPLIED, &cb) != 0;
		}
	}
	if (act & CA_RESTORE_STARTUP) {
		if (rename(odi_path(P_STARTUP_PREV), odi_path(P_STARTUP)) < 0) {
			fprintf(o, "odi: restoring %s: %s\n", odi_path(P_STARTUP), strerror(errno));
			bad++;
		} else {
			fprintf(o, "startup config restored\n");
		}
		unlink(odi_path(P_REBOOTREQ));
	}
	if (act & CA_DROP_POINT) {
		unlink(odi_path(P_ROLLBACK));
		unlink(odi_path(P_STARTUP_PREV));
	}
	bad += state_save(s) != 0;
	if (act & CA_REBOOT) {
		fprintf(o, "rebooting\n");
		fflush(o);
		odi_hw()->reboot(odi_hw()->ctx);
	}
	return bad ? 1 : 0;
}

static int do_rollback(FILE *o)
{
	struct cstate s;
	unsigned act;

	state_load(&s);
	act = confirm_step(&s, CE_ROLLBACK, mono_now(), 0, 0);
	if (act & CA_REFUSE) {
		fprintf(o, "odi: nothing is waiting for confirmation\n");
		return 1;
	}
	return run_actions(&s, act, o);
}

/* One check of a pending confirm: the MAC check (omci_app gone in a
 * trial boot after a MAC change), then the deadline. */
static int do_tick(FILE *o)
{
	struct cstate s;
	unsigned act;
	int misses;

	state_load(&s);
	if (s.st == CS_IDLE)
		return 0;
	misses = s.misses;
	act = confirm_omci_check(&s, odi_hw()->find_pid(odi_hw()->ctx, "omci_app") > 0);
	if (act) {
		fprintf(o, "odi: omci_app stopped after the MAC change (mac_check fail); rolling back\n");
		return run_actions(&s, act, o);
	}
	act = confirm_step(&s, CE_TICK, mono_now(), 0, 0);
	if (act) {
		fprintf(o, "odi: not confirmed in time; rolling back\n");
		return run_actions(&s, act, o);
	}
	return s.misses != misses ? state_save(&s) != 0 : 0;
}

/* The confirm timer: a detached child that runs do_tick every 5 s until
 * the confirm is resolved (`odi daemon` will take this over). */
static void spawn_timer(unsigned id)
{
	pid_t c;

	if (getenv("ODI_NO_TIMER"))
		return;
	fflush(NULL);
	if ((c = fork()) != 0)
		return;
	unlock_run(); /* the parent's lock must not outlive the parent */
	setsid();
	{
		int fd = open("/dev/null", O_RDWR);

		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 1)
				close(fd);
		}
	}
	signal(SIGHUP, SIG_IGN);
	for (;;) {
		struct timespec ts = { 5, 0 };
		struct cstate s;
		FILE *k;

		nanosleep(&ts, NULL);
		if (lock_run())
			_exit(1);
		state_load(&s);
		if (s.st == CS_IDLE || s.id != id)
			_exit(0);
		k = fopen("/dev/kmsg", "w");
		do_tick(k ? k : stderr);
		if (k)
			fclose(k);
		unlock_run();
	}
}

/* ---- commands ---- */

static int cmd_set(int argc, char **argv, int unset)
{
	char e[256], v[256];
	int have, k;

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

static int write_reboot_list(const struct plan *p)
{
	char t[1024];
	size_t o = 0;
	int i;

	for (i = 0; i < p->n; i++)
		if (reg_keys[p->keys[i]].aclass == AC_REBOOT && o + 70 < sizeof(t))
			o += (size_t)snprintf(t + o, sizeof(t) - o, "%s\n", reg_keys[p->keys[i]].path);
	if (!o)
		return 0;
	/* Merge with keys from an earlier apply. */
	{
		char old[1024];
		FILE *f = fopen(odi_path(P_REBOOTREQ), "r");
		size_t n = 0;

		if (f) {
			n = fread(old, 1, sizeof(old) - 1, f);
			fclose(f);
		}
		old[n] = 0;
		if (n && n + o < sizeof(t)) {
			memmove(t + n, t, o);
			memcpy(t, old, n);
			o += n;
		}
	}
	return atomic_write(odi_path(P_REBOOTREQ), t, o) < 0;
}

static int cmd_apply(int argc, char **argv)
{
	char e[256];
	long timeout = 0;
	int yes = 0, have, i, bad;
	struct plan p;
	struct cstate s;
	unsigned act;

	for (i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "--yes"))
			yes = 1;
		else if (!strcmp(argv[i], "--confirm") && i + 1 < argc) {
			if ((timeout = confirm_parse_time(argv[++i])) < 0)
				return err1("--confirm takes a time between 30s and 24h (e.g. 5m)");
		} else
			return usage();
	}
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
		fprintf(stderr, "odi: these changes can cut off management; apply them with --confirm <time>:\n");
		for (i = 0; i < p.n; i++)
			if (reg_keys[p.keys[i]].flags & KF_CONFIRM)
				fprintf(stderr, "  %s\n", reg_keys[p.keys[i]].path);
		return 1;
	}
	if (p.mac && cfg_key_equal(&ca, &cb, K("identity.mac")) !=
		     cfg_key_equal(&ca, &cb, K("identity.mac_key")))
		return err1("identity.mac and identity.mac_key change together");
	if (p.omci && !yes &&
	    !ask_yes("This restarts omci_app: the PON link drops for a few seconds. Continue?"))
		return err1("not applied: omci_app would restart (add --yes)");
	state_load(&s);
	act = confirm_step(&s, CE_APPLY, mono_now(), (unsigned)timeout, p.reboot);
	if (act & CA_REFUSE)
		return err1("an apply is waiting for confirmation: odi config confirm, or odi config rollback");
	s.mac = p.mac;
	printf("applying %d change%s:\n", p.n, p.n == 1 ? "" : "s");
	print_diff(&ca, &cb);
	if (act & CA_SAVE_POINT) {
		if (write_cfg(P_ROLLBACK, &ca))
			return 1;
		if (p.reboot) {
			struct stat st;

			/* What the next boot would have run: the startup
			 * file, or (if there is none) what runs now. */
			if (stat(odi_path(P_STARTUP), &st) == 0) {
				if (load(&ca, P_STARTUP) < 0 || write_cfg(P_STARTUP_PREV, &ca) ||
				    load_applied(&ca))
					return 1;
			} else if (write_cfg(P_STARTUP_PREV, &ca)) {
				return 1;
			}
		}
		if (state_save(&s))
			return 1;
	}
	bad = apply_run(&p, &ca, &cb, odi_hw(), stdout);
	if (bad) {
		if (s.st == CS_ARMED) {
			fprintf(stderr, "odi: %d step%s failed; rolling back\n", bad, bad == 1 ? "" : "s");
			do_rollback(stdout);
		} else {
			fprintf(stderr, "odi: %d step%s failed; the pending config is kept, "
				"fix it and run odi config apply again\n", bad, bad == 1 ? "" : "s");
		}
		return 1;
	}
	if (write_cfg(P_APPLIED, &cb))
		return 1;
	if (p.reboot) {
		if (write_cfg(P_STARTUP, &cb) || write_reboot_list(&p))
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
static int cmd_boot(void)
{
	struct cstate s;
	unsigned act;
	int rc;

	if (lock_run())
		return 1;
	state_load(&s);
	act = confirm_step(&s, CE_BOOT, mono_now(), 0, 0);
	if (!act)
		return 0;
	rc = run_actions(&s, act, stdout);
	if (act & CA_START_TIMER) {
		printf("trial boot: run `odi config confirm` within %u s, or the previous config comes back\n",
		       s.timeout);
		spawn_timer(s.id);
	}
	return rc;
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
	if (load_pending(&cb, &have))
		return 1;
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
			table = path;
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
	if (!strcmp(argv[0], "tick") && argc == 1)
		return lock_run() ? 1 : do_tick(stdout);
	if (!strcmp(argv[0], "boot") && argc == 1)
		return cmd_boot();
	return usage();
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
	if (argc > 1)
		return usage();
	if (!strcmp(area, "pon"))
		return show_pon(&ro, stdout);
	if (!strcmp(area, "optics"))
		return show_optics(&ro, stdout);
	if (load_applied(&ca))
		return 1;
	if (!strcmp(area, "status"))
		return show_status(&ro, &ca, stdout);
	if (!strcmp(area, "identity"))
		return show_identity(&ro, &ca, stdout);
	if (!strcmp(area, "omci"))
		return show_omci(&ro, &ca, stdout);
	return usage();
}

static int cmd_probe(int argc, char **argv)
{
	struct hw_ro ro = hw_readonly(odi_hw());

	if (argc > 1 || (argc == 1 && strcmp(argv[0], "-v")))
		return usage();
	return probe_run(&ro, argc == 1, stdout);
}

/* /bin/nv: omci_app runs `nv setenv sw_active|sw_commit|sw_tryactive`
 * when the OLT activates or commits an image. Those are refused (the
 * banks belong to odi upgrade / odi bank); everything else goes to the
 * real nv. */
static int nv_main(int argc, char **argv)
{
	static const char *const guarded[] = { "sw_active", "sw_commit", "sw_tryactive",
					       "sw_commit_later", NULL };
	int k;

	if (argc >= 3 && !strcmp(argv[1], "setenv")) {
		for (k = 0; guarded[k]; k++) {
			if (!strcmp(argv[2], guarded[k])) {
				FILE *f = fopen("/dev/kmsg", "w");

				fprintf(stderr, "nv: %s is managed by odi; not changed\n", argv[2]);
				if (f) {
					fprintf(f, "odi: refused nv setenv %s\n", argv[2]);
					fclose(f);
				}
				return 1;
			}
		}
	}
	argv[0] = (char *)ODI_NV_REAL;
	execv(ODI_NV_REAL, argv);
	fprintf(stderr, "nv: %s: %s\n", ODI_NV_REAL, strerror(errno));
	return 127;
}

int main(int argc, char **argv)
{
	const char *base = strrchr(argv[0], '/');
	int rc;

	base = base ? base + 1 : argv[0];
	if (!strcmp(base, "nv"))
		return nv_main(argc, argv);
	if (argc < 2)
		return usage();
	if (!strcmp(argv[1], "show"))
		rc = cmd_show(argc - 2, argv + 2);
	else if (!strcmp(argv[1], "set"))
		rc = cmd_set(argc - 2, argv + 2, 0);
	else if (!strcmp(argv[1], "unset"))
		rc = cmd_set(argc - 2, argv + 2, 1);
	else if (!strcmp(argv[1], "config"))
		rc = cmd_config(argc - 2, argv + 2);
	else if (!strcmp(argv[1], "probe"))
		rc = cmd_probe(argc - 2, argv + 2);
	else if (!strcmp(argv[1], "--version"))
		rc = printf("odi %s\n", ODI_VERSION) < 0;
	else
		rc = usage();
	hw_linux_close();
	if (fflush(stdout) == EOF)
		return 1;
	return rc;
}
