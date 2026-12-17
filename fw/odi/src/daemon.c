/* `odi daemon`: one process, one thread, one poll() loop with a 1-second
 * pass.
 *
 *   always      log sources in, lines out to log.targets (logd.h), DNS
 *               and SNTP replies
 *   every 1 s   NTP: a query that is due (sntp.h); DNS timeouts
 *   every 2 s   PON link: reset the SerDes CDR while there is signal
 *               without sync (pon.cdr_reset; what stock pondetect does);
 *               a PON state change is logged; host.sds_mode = auto:
 *               after 20 s without host link, the next LAN_SDS_MODE in
 *               stock boa's order (1, 3, 4, 7)
 *   every 5 s   a pending `config apply --confirm`: the MAC check and
 *               the deadline (the timer child is not forked while the
 *               daemon runs)
 *   every 5 s   omci_app supervision: restarted if it is gone for two
 *               checks in a row, at most once a minute, never during a
 *               MAC trial (there its exit means mac_check failed and
 *               the confirm rolls back)
 *   every 5 s   PON stall recovery: the ONU stuck in O2..O4 while
 *               omci_app runs -> restart omci_app, then re-activate the
 *               PON, the wait doubling (pon.recovery; events.h)
 *   every 10 s  the management trap (boot.c) added again if RG's ACL
 *               table lost it; after 3 checks in a row that do not
 *               find it, the daemon stops and says so
 *   every 10 s  storm control re-asserted if OMCI changed a port
 *               enable, meter index or meter rate
 *               (switch.enforce_storm_control); the MAC table
 *               keys likewise (switch.enforce_mac_table: the 2C3's
 *               pf_rtk.ko writes the OLT's ageing and limit to the chip)
 *   every 60 s  fake-hwclock: the clock saved once a day (clock.h)
 *   every pass  the status snapshot, events (syslog, SNMP traps) and the
 *               host link drop, outside the lock (snmp_agent.c); SNMP
 *               requests and /metrics scrapes are answered as they
 *               come (poll)
 *
 * The applied config is re-read only when applied.toml changes. The
 * hardware is touched only under the run-directory lock (skipped for a
 * pass while a command holds it). Everything is in static storage: no
 * allocation after start. */
#include "boot.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "apply.h"
#include "clock.h"
#include "ctl.h"
#include "dns.h"
#include "events.h"
#include "guard.h"
#ifdef ODI_DEBUG
#include "dbg.h"
#endif
#include "logd.h"
#include "metrics.h"
#include "omci.h"
#include "safe.h"
#include "snmp_agent.h"
#include "sntp.h"
#include "util.h"

static volatile sig_atomic_t stop;

static void on_term(int sig)
{
	(void)sig;
	stop = 1;
}

struct dstate {
	long long applied_mtime;
	int have_cfg;
	int omci_gone;
	long long last_restart;
	int cdr_resets;  /* in the current no-sync episode */
	int pon_state;   /* last seen, -1 unknown */
	int sds_down;    /* host.sds_mode = auto: seconds without host link */
	int sds_at;      /* and the sds_auto_cycle index it is in */
	struct prec rec; /* PON stall recovery */
	char rec_file[128];
};

static long long started_ms, healthy_ms;
static int health_done;
static struct logd logs;
static struct dnsc dns;
static struct sntpc ntp;

static void on_sync(void)
{
	logs.tq = LT_SYNCED;
}

/* Returns 1 when applied.toml was (re)read. */
static int reload(struct dstate *d, FILE *o)
{
	struct stat st;
	long long m = stat(odi_path(P_APPLIED), &st) == 0
			  ? (long long)st.st_mtime * 1000000000LL + st.st_mtim.tv_nsec
			  : -1;

	if (d->have_cfg && m == d->applied_mtime)
		return 0;
	if (load_applied(&ca) < 0) {
		fprintf(o, "odi daemon: applied config unreadable; using defaults\n");
		cfg_init(&ca);
	}
	d->applied_mtime = m;
	d->have_cfg = 1;
	logd_config(&logs, &ca);
	dns_config(&dns, &ca);
	if (dns_write_resolv(&dns))
		fprintf(o, "odi daemon: %s: %s\n", odi_path(P_RESOLV), strerror(errno));
	sntp_config(&ntp, &ca);
	return 1;
}

static void pass_pon_state(const struct hw *h, struct dstate *d)
{
	uint32_t st;
	char sd[96] = "";

	if (rt_pon_status(&h->rt.ro, &st) || st > 7 || (int)st == d->pon_state)
		return;
	if (d->pon_state >= 0) {
		char now[12], prev[12];

		snprintf(now, sizeof(now), "O%u", (unsigned)st);
		snprintf(prev, sizeof(prev), "O%d", d->pon_state);
		log_sd(sd, sizeof(sd), "gpon", "state", now, "prev", prev, LOG_SD_END);
		odi_log(st == 5 || d->pon_state == 5 ? LS_NOTICE : LS_INFO, "gpon", sd,
			"PON state %s -> %s", rt_pon_state_names[d->pon_state],
			rt_pon_state_names[st]);
	}
	d->pon_state = (int)st;
}

static void pass_link(const struct hw *h, struct dstate *d, FILE *o)
{
	uint32_t mode, sd, sync;
	uint8_t b[RT_BUF_MAX];

	if (!cfg_int(&ca, K("pon.cdr_reset")) || rt_link(&h->rt.ro, &mode, &sd, &sync))
		return;
	if (!sd || sync) {
		if (d->cdr_resets)
			fprintf(o, "odi daemon: PON sync after %d CDR reset%s\n", d->cdr_resets,
				d->cdr_resets == 1 ? "" : "s");
		d->cdr_resets = 0;
		return;
	}
	rt_enc(b, RT_CDR_RESET);
	if (rt_do_set(&h->rt, RT_CDR_RESET, b) == 0 && d->cdr_resets++ == 0)
		fprintf(o, "odi daemon: PON signal without sync: resetting the SerDes CDR\n");
}

/* host.sds_mode = auto, every 2 s: stock boa's host SerDes search. */
static void pass_sds(const struct hw *h, struct dstate *d, FILE *o)
{
	uint8_t b[RT_BUF_MAX];
	char num[4];
	int rc;

	if (strcmp(cfg_str(&ca, K("host.sds_mode")), "auto"))
		return;
	rt_enc_port_link_get(b, RT_PORT_LAN);
	if (rt_do_get(&h->rt.ro, RT_PORT_LINK_GET, b))
		return;
	if (rt_dec_port_link(b)) {
		if (d->sds_down >= SDS_AUTO_DOWN_S)
			fprintf(o, "odi daemon: host link up in LAN_SDS_MODE %d\n",
				sds_auto_cycle[d->sds_at]);
		d->sds_down = 0;
		return;
	}
	if ((d->sds_down += 2) % SDS_AUTO_DOWN_S)
		return;
	d->sds_at = (d->sds_at + 1) % SDS_AUTO_N;
	snprintf(num, sizeof(num), "%d", sds_auto_cycle[d->sds_at]);
	fprintf(o, "odi daemon: no host link for %d s: LAN_SDS_MODE %s\n", d->sds_down, num);
	if ((rc = h->write_proc(h->ctx, "/proc/lan_sds/lan_sds_cfg", num)))
		fprintf(o, "odi daemon: /proc/lan_sds/lan_sds_cfg: %s\n", strerror(-rc));
}

static void pass_omci(const struct hw *h, struct dstate *d, const struct cstate *s, FILE *o)
{
	long long now = mono_now();

	if (!*cfg_str(&ca, K("identity.gpon_sn")) || (s->st == CS_TRIAL && s->mac)) {
		d->omci_gone = 0;
		ev_stat.omci_pid = -1; /* not supervised: not reported */
		return;
	}
	ev_stat.omci_pid = h->find_pid(h->ctx, "omci_app");
	ev_stat.omci_checks++; /* events.c: a new check to look at */
	if (ev_stat.omci_pid > 0) {
		d->omci_gone = 0;
		return;
	}
	if (++d->omci_gone < 2 || (d->last_restart && now - d->last_restart < 60))
		return;
	fprintf(o, "odi daemon: omci_app is not running; starting it\n");
	apply_omci(&ca, h, o);
	ev_stat.omci_restarts++;
	d->last_restart = now;
	d->omci_gone = 0;
}

static const char *const pr_names[] = { "none", "omci-restart", "pon-reset" };
static const char *const prs_names[] = { "", "idle", "stalled", "recovering", "blocked", "disabled" };

/* The recovery state for `odi show pon`; written only when it changes. */
static void rec_publish(struct dstate *d)
{
	const struct prec *p = &d->rec;
	char b[sizeof(d->rec_file)];

	ev_stat.rec_state = p->state;
	ev_stat.rec_attempt = p->attempt;
	ev_stat.rec_next = p->next;
	snprintf(b, sizeof(b), "state=%s attempt=%u actions=%u last=%s since=%lld next=%lld\n",
		 prs_names[p->state], p->attempt, ev_stat.rec_actions, pr_names[ev_stat.rec_last],
		 p->since, p->attempt ? p->next : -1LL);
	if (strcmp(b, d->rec_file)) {
		memcpy(d->rec_file, b, sizeof(b));
		atomic_write(odi_path(P_RECOVERY), b, strlen(b));
	}
}

int rec_blocked(const char *gpon_sn, const struct cstate *s, const struct gstate *g)
{
	return !gpon_sn || !*gpon_sn || (s->st == CS_TRIAL && s->mac) || (g && g->st == G_ARMED);
}

/* Stock boa's PON restart (2IY3 0x41a33c): rtk_gpon_deActivate, then
 * system("omcicli mib reset"), then rtk_gpon_activate from O1. */
void rec_pon_reset(const struct hw *h, FILE *o)
{
	uint8_t b[RT_BUF_MAX];
	struct omci_msg m;
	int rc;

	rt_enc(b, RT_GPON_DEACT);
	if (rt_do_set(&h->rt, RT_GPON_DEACT, b))
		fprintf(o, "odi daemon: rtk_gpon_deActivate failed\n");
	omci_mib_reset_msg(&m);
	if ((rc = h->omci_send(h->ctx, &m)))
		fprintf(o, "odi daemon: OMCI MIB reset not sent: %s\n", strerror(-rc));
	rt_enc_gpon_activate(b, RT_GPON_INIT_O1);
	if (rt_do_set(&h->rt, RT_GPON_ACT, b))
		fprintf(o, "odi daemon: rtk_gpon_activate failed\n");
}

static void pass_recovery(const struct hw *h, struct dstate *d, const struct cstate *s, FILE *o)
{
	unsigned before = d->rec.attempt;
	struct gstate g;
	int blocked = rec_blocked(cfg_str(&ca, K("identity.gpon_sn")), s,
				  guard_load(&g) == 0 ? &g : NULL);
	int act = pr_step(&d->rec, (int)cfg_int(&ca, K("pon.recovery.enable")),
			  ev_stat.pon_rc == 0 && ev_stat.pon_known, ev_stat.pon, ev_stat.omci_pid > 0,
			  blocked, mono_now(), (unsigned)cfg_int(&ca, K("pon.recovery.stall")),
			  (unsigned)cfg_int(&ca, K("pon.recovery.max_backoff")));

	if (act == PR_OMCI) {
		fprintf(o, "odi daemon: PON stuck in O%u: restarting omci_app (attempt %u)\n",
			(unsigned)ev_stat.pon, d->rec.attempt);
		apply_omci(&ca, h, o);
		ev_stat.omci_planned++;
	} else if (act == PR_PON) {
		fprintf(o, "odi daemon: PON stuck in O%u: re-activating the PON (attempt %u)\n",
			(unsigned)ev_stat.pon, d->rec.attempt);
		rec_pon_reset(h, o);
	} else if (act == PR_RECOVERED) {
		fprintf(o, "odi daemon: PON back in O5 after %u recovery action%s\n", before,
			before == 1 ? "" : "s");
	}
	if (act == PR_OMCI || act == PR_PON) {
		ev_stat.rec_last = act;
		ev_stat.rec_actions++;
	}
	rec_publish(d);
}

#define TRAP_READDS 3

static void pass_trap(const struct hw *h, FILE *o)
{
	static int readds;

	int r;

	if (readds >= TRAP_READDS)
		return;
#ifdef ODI_DEBUG
	/* skip-rg: odi init added no trap (boot.c) */
	if (dbg_skip_rg())
		return;
#endif
	r = mgmt_trap_check(h, o);
	if (r == 0) {
		readds = 0;
		return;
	}
#ifdef ODI_DEBUG
	dbg_note("daemon: the management trap is gone from RG; %s",
		 r > 0 ? "added again" : "not added again");
#endif
	if (++readds == TRAP_READDS) {
		fprintf(o,
			"odi daemon: the management trap did not stay after %d tries; no longer "
			"checked\n",
			TRAP_READDS);
#ifdef ODI_DEBUG
		dbg_note("daemon: the management trap did not stay after %d tries; no longer "
			 "checked",
			 TRAP_READDS);
#endif
	}
}

static void pass_storm(const struct hw *h, FILE *o)
{
	int n;

	if (!cfg_int(&ca, K("switch.enforce_storm_control")))
		return;
	if ((n = storm_drift(&ca, &h->rt.ro)) > 0) {
		fprintf(o, "odi daemon: %d storm-control setting%s changed (OMCI?); re-asserting\n",
			n, n == 1 ? "" : "s");
		apply_storm(&ca, &h->rt, o);
	}
}

/* Boot-loop safe mode (safe.h): once the daemon has run healthy_ms with
 * something listening on ssh.port, the boot was healthy. */
static void pass_health(const struct hw *h, long long now)
{
	struct hw_ro ro = hw_readonly(h);
	struct gstate g;
	struct ghealth x;

	if (health_done || now - started_ms < healthy_ms)
		return;
	memset(&g, 0, sizeof(g));
	g.port = (int)cfg_int(&ca, K("ssh.port"));
	guard_health(&ro, &g, &x);
	if (!x.ssh)
		return;
	health_done = 1;
	if (safe_healthy() > 0)
		odi_log(LS_INFO, "boot", NULL, "boot healthy: the boot-loop count is cleared");
}

static void pass_l2(const struct hw *h, FILE *o)
{
	int n;

	if (!cfg_int(&ca, K("switch.enforce_mac_table")))
		return;
	if ((n = l2_drift(&ca, &h->rt.ro)) > 0) {
		fprintf(o, "odi daemon: %d MAC table setting%s changed (OMCI?); re-asserting\n", n,
			n == 1 ? "" : "s");
		apply_l2(cfg_defaults(), &ca, &h->rt, o);
	}
}

/* One pass: the timed work, every tick. */
static void pass(const struct hw *h, struct dstate *d, int n, FILE *o)
{
	long long now = mono_ms();
	struct cstate s;
	int locked = 0, reloaded = 0;

	if (lock_try_run() == 0) {
		locked = 1;
		reloaded = reload(d, o);
		state_load(&s);
		if (n % 2 == 0) {
			pass_link(h, d, o);
			pass_pon_state(h, d);
			pass_sds(h, d, o);
		}
		if (n % 5 == 0) {
			if (s.st != CS_IDLE) {
				do_tick(o);
				state_load(&s);
			}
			pass_omci(h, d, &s, o);
			pass_recovery(h, d, &s, o);
		}
		if (n % 10 == 0) {
			pass_trap(h, o);
			pass_storm(h, o);
			pass_l2(h, o);
		}
		unlock_run();
	}
	agent_pass(h, n, locked ? &s : NULL, reloaded, o);
	if (n % 5 == 0)
		pass_health(h, now);
	dns_tick(&dns, now);
	sntp_tick(&ntp, h, &dns, now);
	if (n % 60 == 0 && clock_save(h, 1) > 0)
		odi_log(LS_INFO, "clock", NULL, "clock saved to %s", odi_path(P_CLOCK));
}

/* The readable sockets and files. */
static void input(const struct hw *h, const struct pollfd *pf, int n)
{
	int k;

	for (k = 0; k < n; k++) {
		if (!(pf[k].revents & (POLLIN | POLLERR | POLLHUP)))
			continue;
		if (logd_input(&logs, pf[k].fd))
			continue;
		if (pf[k].fd == agent_fd()) {
			agent_input();
			continue;
		}
		if (pf[k].fd == ntp.fd) {
			if (sntp_input(&ntp, h, mono_ms()) && clock_save(h, 1) > 0)
				odi_log(LS_INFO, "clock", NULL, "clock saved to %s",
					odi_path(P_CLOCK));
			continue;
		}
		dns_input(&dns, pf[k].fd, mono_ms());
	}
}

/* ODI_DAEMON_TICK_MS: the pass length (tests); --passes without it runs
 * the passes back to back. */
static long long tick_ms(int passes)
{
	const char *t = getenv("ODI_DAEMON_TICK_MS");

	if (t)
		return str_num(t, 0, 3600000);
	return passes ? 0 : 1000;
}

int odi_daemon(const struct hw *h, int passes, FILE *echo)
{
	struct dstate d;
	struct pollfd pf[3 + DNS_MAX_NAMES + 3]; /* + ntp, agent, metrics */
	struct tstate t;
	long long tick = tick_ms(passes), next;
	char pid[16];
	FILE *o;
	int n, np;

	memset(&d, 0, sizeof(d));
	d.pon_state = -1;
	d.sds_at = 1; /* auto boots in 3 */
	pr_init(&d.rec);
	stop = 0;
	signal(SIGTERM, on_term);
	signal(SIGINT, on_term);
	signal(SIGHUP, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
	if (ensure_dir(odi_path(P_RUNDIR)))
		return err1("%s: %s", odi_path(P_RUNDIR), strerror(errno));
	snprintf(pid, sizeof(pid), "%d\n", (int)getpid());
	if (atomic_write(odi_path(P_DAEMONPID), pid, strlen(pid)) < 0)
		return err1("%s: %s", odi_path(P_DAEMONPID), strerror(errno));
	if (!(o = logd_stream(echo)))
		return err1("logd_stream: %s", strerror(errno));
	if (load_applied(&ca) < 0)
		cfg_init(&ca);
	dns_init(&dns);
	agent_dns(&dns);
	sntp_init(&ntp);
	ntp.on_sync = on_sync;
	tstate_load(&t);
	ntp.synced = t.st == TS_SYNCED; /* a restarted daemon: slew from now on */
	logd_start(&logs, h, &ca, o);
	fprintf(o, "odi daemon: started\n");
	started_ms = mono_ms();
	health_done = safe_active(NULL, 0); /* safe mode is cleared by hand only */
	{
		const char *hs = getenv("ODI_SAFE_HEALTHY_S"); /* tests */

		healthy_ms = (hs ? str_num(hs, 0, 86400) : SAFE_HEALTHY_S) * 1000;
	}
	agent_start(h, o);
	next = mono_ms();
	for (n = 1; !stop && (!passes || n <= passes);) {
		long long now = mono_ms();

		np = logd_pollfds(&logs, pf, 3);
		np += dns_pollfds(&dns, pf + np, DNS_MAX_NAMES);
		if (ntp.fd >= 0) {
			pf[np].fd = ntp.fd;
			pf[np].events = POLLIN;
			pf[np++].revents = 0;
		}
		if (agent_fd() >= 0) {
			pf[np].fd = agent_fd();
			pf[np].events = POLLIN;
			pf[np++].revents = 0;
		}
		metrics_pollfd(&pf[np]); /* last, and not input()'s: fd -1 when none */
		if (poll(pf, (nfds_t)np + 1, next > now ? (int)(next - now) : 0) > 0)
			input(h, pf, np);
		metrics_io(&pf[np]);
		if ((now = mono_ms()) >= next) {
			pass(h, &d, n++, o);
			next += tick;
			if (next < now)
				next = now + tick; /* a slow pass: no catching up */
		}
		logd_forward(&logs, &dns, mono_ms());
	}
	agent_stop(h, o);
	unlink(odi_path(P_RECOVERY));
	unlink(odi_path(P_DAEMONPID));
	fprintf(o, "odi daemon: stopped\n");
	fclose(o);
	sntp_close(&ntp);
	dns_close(&dns);
	logd_stop(&logs);
	return 0;
}
