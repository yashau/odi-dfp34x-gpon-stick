/* Shared plumbing for the commands, `odi init` and `odi daemon`: the
 * run-directory lock, loading and writing the config copies, and the
 * confirm state machine's side effects. See ctl.h. */
#include "ctl.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
#include "clock.h"
#include "confirm.h"
#include "dbg.h"
#include "hw.h"
#include "safe.h"
#include "util.h"

struct cfg ca, cb;
char wbuf[CFG_FILE_MAX + 1];
int err1(const char *fmt, ...)
{
	va_list ap;

	fputs("odi: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	return 1;
}

static int lock_fd = -1;

int lock_run(void)
{
	if (lock_fd >= 0)
		return 0;
	if (ensure_dir(odi_path(P_RUNDIR)))
		return err1("%s: %s", odi_path(P_RUNDIR), strerror(errno));
	lock_fd = open(odi_path(P_LOCK), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lock_fd < 0 || flock(lock_fd, LOCK_EX) < 0)
		return err1("%s: %s", odi_path(P_LOCK), strerror(errno));
	return 0;
}

int lock_try_run(void)
{
	int fd;

	if (lock_fd >= 0)
		return 0;
	if (ensure_dir(odi_path(P_RUNDIR)))
		return -1;
	fd = open(odi_path(P_LOCK), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
		int busy = errno == EWOULDBLOCK;

		close(fd); /* may change errno */
		return busy ? 1 : -1;
	}
	lock_fd = fd;
	return 0;
}

int daemon_pid(void)
{
	char b[24];
	FILE *f = fopen(odi_path(P_DAEMONPID), "r");
	int pid = 0;

	if (!f)
		return 0;
	if (fgets(b, sizeof(b), f))
		pid = (int)str_num(b, 0, INT_MAX);
	fclose(f);
	return pid > 0 && kill(pid, 0) == 0 ? pid : 0;
}

void unlock_run(void)
{
	if (lock_fd >= 0)
		close(lock_fd);
	lock_fd = -1;
}

/* 0 loaded, 1 missing, else an error was printed (returns -1). */
int load(struct cfg *c, int which)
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
int load_applied(struct cfg *c)
{
	int r = load(c, P_APPLIED);

	if (r == 1)
		r = load(c, P_STARTUP);
	return r < 0 ? -1 : 0;
}

int load_running(struct cfg *c)
{
	static struct cfg booted;
	char e[256];
	int k, r;

	if (load_applied(c))
		return -1;
	if ((r = load(&booted, P_BOOTED)) != 0)
		return r < 0 ? -1 : 0;
	for (k = 0; k < reg_nkeys; k++)
		if (reg_keys[k].aclass == AC_REBOOT && cfg_copy_key(c, &booted, k, e, sizeof(e))) {
			err1("%s: %s", odi_path(P_BOOTED), e);
			return -1;
		}
	return 0;
}

int write_booted(const struct cfg *c)
{
	static struct cfg b;
	char e[256];
	int k;

	cfg_init(&b);
	for (k = 0; k < reg_nkeys; k++)
		if (reg_keys[k].aclass == AC_REBOOT && cfg_copy_key(&b, c, k, e, sizeof(e)))
			return err1("%s: %s", odi_path(P_BOOTED), e);
	return write_cfg(P_BOOTED, &b);
}

int reboot_pending(int *keys)
{
	static struct cfg run, start;
	int k, n = 0;

	/* safe mode runs on the defaults whatever odi.toml says, and a
	 * reboot alone does not leave it */
	if (safe_active(NULL, 0))
		return 0;
	if (load_running(&run) || load(&start, P_STARTUP) < 0)
		return -1;
	for (k = 0; k < reg_nkeys; k++)
		if (reg_keys[k].aclass == AC_REBOOT && !cfg_key_equal(&run, &start, k))
			keys[n++] = k;
	return n;
}

int load_pending(struct cfg *c, int *have)
{
	int r = load(c, P_PENDING);

	*have = r == 0;
	if (r == 1 && safe_active(NULL, 0)) /* edits go to odi.toml, not the defaults */
		return load(c, P_STARTUP) < 0 ? -1 : 0;
	if (r == 1)
		return load_applied(c);
	return r;
}

int write_cfg(int which, const struct cfg *c)
{
	size_t n = cfg_write(c, wbuf, sizeof(wbuf));

	if (n == (size_t)-1)
		return err1("configuration larger than %d bytes", CFG_FILE_MAX);
	if (atomic_write(odi_path(which), wbuf, n) < 0)
		return err1("%s: %s", odi_path(which), strerror(errno));
	return 0;
}

/* ---- confirm state ---- */

void state_load(struct cstate *s)
{
	char line[96];
	FILE *f = fopen(odi_path(P_STATE), "r");

	memset(s, 0, sizeof(*s));
	if (!f && !(f = fopen(odi_path(P_MARKER), "r")))
		return;
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "state=", 6))
			s->st = !strncmp(line + 6, "armed", 5)   ? CS_ARMED
				: !strncmp(line + 6, "trial", 5) ? CS_TRIAL
								 : CS_IDLE;
		else if (!strncmp(line, "reboot=", 7))
			s->reboot = (int)str_num(line + 7, 0, 1);
		else if (!strncmp(line, "deadline=", 9))
			s->deadline = str_num(line + 9, LLONG_MIN, LLONG_MAX);
		else if (!strncmp(line, "timeout=", 8))
			s->timeout = (unsigned)strtoul(line + 8, NULL, 10);
		else if (!strncmp(line, "id=", 3))
			s->id = (unsigned)strtoul(line + 3, NULL, 10);
		else if (!strncmp(line, "mac=", 4))
			s->mac = (int)str_num(line + 4, 0, 1);
		else if (!strncmp(line, "misses=", 7))
			s->misses = (int)str_num(line + 7, 0, INT_MAX);
	}
	fclose(f);
}

int state_save(const struct cstate *s)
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
int run_actions(const struct cstate *s, unsigned act, FILE *o)
{
	int bad = 0, rc;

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
		/* no odi.toml.prev: there was no odi.toml before the apply */
		if (rename(odi_path(P_STARTUP_PREV), odi_path(P_STARTUP)) < 0 &&
		    (errno != ENOENT || (unlink(odi_path(P_STARTUP)) < 0 && errno != ENOENT))) {
			fprintf(o, "odi: restoring %s: %s\n", odi_path(P_STARTUP), strerror(errno));
			bad++;
		} else {
			fprintf(o, "startup config restored\n");
		}
	}
	if (act & CA_DROP_POINT) {
		unlink(odi_path(P_ROLLBACK));
		unlink(odi_path(P_STARTUP_PREV));
	}
	bad += state_save(s) != 0;
	if (act & CA_REBOOT) {
		fprintf(o, "rebooting\n");
		fflush(o);
#ifdef ODI_DEBUG
		dbg_reboot(act & (CA_RESTORE_APPLIED | CA_RESTORE_STARTUP)
			       ? "config apply --confirm: rolling back"
			       : "config apply: a reboot-class change");
#endif
		if ((rc = sys_reboot(odi_hw()))) {
			fprintf(o, "odi: reboot: %s\n", strerror(-rc));
			bad++;
		}
	}
	return bad ? 1 : 0;
}

int do_rollback(FILE *o)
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
int do_tick(FILE *o)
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
		fprintf(
		    o,
		    "odi: omci_app stopped after the MAC change (mac_check fail); rolling back\n");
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
void spawn_timer(unsigned id)
{
	if (getenv("ODI_NO_TIMER") || daemon_pid())
		return; /* odi daemon runs the same check every 5 s */
	fflush(NULL);
	if (fork() != 0)
		return; /* the parent, or no child */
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

int do_boot(FILE *o)
{
	struct cstate s;
	unsigned act;
	int rc;

	if (lock_run())
		return 1;
	state_load(&s);
	/* never CA_REBOOT: the boot itself goes on with what it restored */
	act = confirm_step(&s, CE_BOOT, mono_now(), 0, 0);
	if (!act)
		return 0;
	rc = run_actions(&s, act, o);
	if (act & CA_START_TIMER) {
		fprintf(o, "trial boot: run `odi config confirm` within %u s, or the previous config comes back\n",
			s.timeout);
		spawn_timer(s.id);
	}
	return rc;
}
