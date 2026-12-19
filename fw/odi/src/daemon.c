/* `odi daemon`: one process, one thread, one poll() loop with a 1-second
 * pass.
 *
 *   always      log sources in, lines out to log.targets (logd.h), DNS
 *               and SNTP replies
 *   every 1 s   NTP: a query that is due (sntp.h); DNS timeouts
 *   every 1 s   br0's port (pin.h): eth0.2 added back to br0 when
 *               omci_app's mib_EthUni took it out (the OLT set the
 *               PPTP UNI to bridged), with br0's MAC; said with the
 *               uptime, counted for show status
 *   every 2 s   PON link: reset the SerDes CDR while there is signal
 *               without sync (pon.cdr_reset; what stock pondetect does);
 *               a PON state change is logged; host.sds_mode = auto:
 *               stock boa's host SerDes search (pass_sds): every 21 s
 *               without host link (port link and SerDes status), the
 *               next LAN_SDS_MODE of 1, 3, 4, 7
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
 *   every 2 s   the LAN port's PVID: a new one gets its management pin
 *               at once (pin.h)
 *   every 10 s  the management pins (pin.h) added again if they are
 *               gone: br0's MAC static on the CPU port, the ARP copy
 *               (an RG ACL: after 3 re-adds in a row that do not stay,
 *               no longer checked; a failed add is retried every 10 s,
 *               said at the 1st, 2nd, 4th, 8th... failure)
 *   O5 +15, +45, +120 s, then every 600 s  the OLT's upstream VLAN
 *               rules for the LAN port read (/proc/omci/l2, into the
 *               kernel log) for odi show status and probe; a change is
 *               said (l2hint.h). Changes nothing.
 *   every 10 s  storm control re-asserted if OMCI changed a port
 *               enable, meter index or meter rate
 *               (switch.enforce_storm_control); the MAC table
 *               keys likewise (switch.enforce_mac_table: the 2C3's
 *               pf_rtk.ko writes the OLT's ageing and limit to the chip)
 *   every 60 s  fake-hwclock: the clock saved once a day (clock.h)
 *   every 1 s   the debug build only: the management ladder (ladder.h)
 *               counts br0's unicast and, once management is lost
 *               after O5, tries its steps
 *   every pass  user app 5 (stock sfpapp) taken and drained, so the
 *               kernel's redirect to it stops failing (pass_sfp_app)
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
#include <stdarg.h>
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
#include "ladder.h"
#endif
#include "logd.h"
#include "metrics.h"
#include "omci.h"
#include "pin.h"
#include "l2hint.h"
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
	/* host.sds_mode = auto, boa's search (pass_sds) */
	int sds_now;      /* its clock: s since the daemon started */
	int sds_link;     /* boa's link_status */
	int sds_idx;      /* the next sds_auto_cycle entry (sfu_mode_status) */
	int sds_force;    /* the mode written is a forced one (sfp_force_mode) */
	int sds_mode;     /* the LAN_SDS_MODE written last */
	int sds_t_mode;   /* the last check (time_sfp_mode) */
	int sds_t_reg;    /* the last port-flap check (time_sfp_register) */
	int sds_port_err; /* failed reads in a row, said once */
	int sds_reg_err;
	long long tick_ms; /* 0 under --passes: no real waits */
	uint32_t pin_pvid; /* the LAN PVID last pinned */
	int pin_have;      /* pin_pvid is set */
	int arp_readds;    /* ARP copy re-adds in a row that did not stay */
	int port_fails;    /* failed adds of eth0.2 to br0 in a row */
 /* the scan of the OLT's VLAN rules (l2hint.h) */
	int o5_at;   /* the pass the PON entered O5, 0 not in O5 */
	int scan_k;  /* the scans done since */
	int scan_at; /* the pass a scan started, 0 none running */
	struct prec rec; /* PON stall recovery */
	char rec_file[128];
#ifdef ODI_DEBUG
	struct ladder ladder; /* ladder.h */
#endif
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

/* Returns 1 when applied.toml was (re)read. The daemon runs on the
 * running config (load_running): a reboot-class change waiting in
 * applied.toml never reaches an omci_app it restarts. */
static int reload(struct dstate *d, FILE *o)
{
	struct stat st;
	long long m = stat(odi_path(P_APPLIED), &st) == 0
			  ? (long long)st.st_mtime * 1000000000LL + st.st_mtim.tv_nsec
			  : -1;

	if (d->have_cfg && m == d->applied_mtime)
		return 0;
	if (load_running(&ca) < 0) {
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

/* The debug build: once the PON has been in O5, what each check found
 * goes into boot-<n>.log too (docs/first-flash.md, "Debug image"). A
 * result is noted when it differs from the last one of its kind, the
 * same one again at most every `every` seconds. A normal build notes
 * nothing. */
enum { DN_TRAP, DN_STORM, DN_L2, DN_PIN, DN_ARP, DN_N };
#define DN_QUIET 300 /* s: an unchanged check result */
#define DN_ACTION 60 /* s: the same action again */

static void dnote(int kind, long long every, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#ifdef ODI_DEBUG
static int o5_seen;

/* Every line after a kind's first says how many checks of that kind ran
 * since its last line, and over how long: the rate limit holds the
 * lines back, not the checks, and this shows they ran (one per 10 s:
 * 30 in 300 s). ODI_DNOTE_QUIET_S (tests) shortens DN_QUIET. */
static void dnote(int kind, long long every, const char *fmt, ...)
{
	static char last[DN_N][160];
	static long long at[DN_N];
	static unsigned runs[DN_N];
	static const char *q;
	long long now = mono_now();
	char b[160];
	va_list ap;

	if (!o5_seen)
		return;
	if (every == DN_QUIET && (q || (q = getenv("ODI_DNOTE_QUIET_S"))))
		every = str_num(q, 0, DN_QUIET);
	runs[kind]++;
	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	if (!strcmp(b, last[kind]) && now - at[kind] < every)
		return;
	if (last[kind][0])
		dbg_note("daemon: %s (%u check%s in %lld s since the last line)", b, runs[kind],
			 runs[kind] == 1 ? "" : "s", now - at[kind]);
	else
		dbg_note("daemon: %s", b);
	memcpy(last[kind], b, sizeof(b));
	at[kind] = now;
	runs[kind] = 0;
}
#else
static void dnote(int kind, long long every, const char *fmt, ...)
{
	(void)kind;
	(void)every;
	(void)fmt;
}
#endif
#define DNOTE(...) dnote(__VA_ARGS__)

static void pass_pon_state(const struct hw *h, struct dstate *d)
{
	uint32_t st;
	char sd[96] = "";

	if (rt_pon_status(&h->rt.ro, &st) || st > 7 || (int)st == d->pon_state)
		return;
#ifdef ODI_DEBUG
	if (st == 5 && !o5_seen) {
		o5_seen = 1;
		dbg_note("daemon: PON in O5: the daemon's checks are noted here from now");
	}
#endif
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

/* A host SerDes line: odi's log, and the debug build's boot log, whose
 * share of the debug cap snapshots cannot take (dbg.h). */
static void sds_say(FILE *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void sds_say(FILE *o, const char *fmt, ...)
{
	char line[200];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	fprintf(o, "odi daemon: %s\n", line);
#ifdef ODI_DEBUG
	dbg_note("daemon: %s", line);
#endif
}

/* A failed read: said at the first failure and then every
 * SDS_FAIL_EVERY in a row; a read that works again says how many
 * failed. */
#define SDS_FAIL_EVERY 30

static void sds_fail(FILE *o, int *n, const char *what, int rc)
{
	char e[48];

	if ((*n)++ % SDS_FAIL_EVERY == 0)
		sds_say(o, "%s failed (%d in a row): %s", what, *n, rt_strerr(rc, e, sizeof(e)));
}

static void sds_ok(FILE *o, int *n, const char *what)
{
	if (*n)
		sds_say(o, "%s works again after %d failures", what, *n);
	*n = 0;
}

/* The host port's link (rt_host_port): 1 up, 0 down, -1 the call
 * failed, which is logged. */
static int sds_port(const struct hw *h, struct dstate *d, FILE *o)
{
	int up = 0, rc;

	if ((rc = rt_host_port(&h->rt.ro, &up))) {
		sds_fail(o, &d->sds_port_err, "rtk_port_link_get", rc);
		return -1;
	}
	sds_ok(o, &d->sds_port_err, "rtk_port_link_get");
	return up;
}

/* The SerDes status register (rt_host_sds): 1 linked (0x111), 0 not,
 * -1 the read failed, which is logged and which boa counts as not
 * linked (a failed diag leaves no 0x00000111 to compare). *v is the
 * value, 0 on a failure. */
static int sds_reg(const struct hw *h, struct dstate *d, FILE *o, uint32_t *v)
{
	int rc;

	if ((rc = rt_host_sds(&h->rt.ro, v))) {
		sds_fail(o, &d->sds_reg_err, "the SerDes status register read", rc);
		return -1;
	}
	sds_ok(o, &d->sds_reg_err, "the SerDes status register read");
	return *v == RT_SDS_LINK_UP;
}

/* boa's two-part host link check: the port link and the SerDes status
 * register, both read, as boa reads both. A port link read that fails
 * counts as no link, as boa's "Link Down return err". Says what it saw
 * into why. rt_host_link (the trial guard's check) is the same reads
 * and the same words, without the failure log. */
static int sds_linked(const struct hw *h, struct dstate *d, FILE *o, char *why, size_t cap)
{
	uint32_t v;
	int p = sds_port(h, d, o), r;

	if (p != 1) {
		snprintf(why, cap, "port %s", p ? "unreadable" : "down");
		return 0;
	}
	r = sds_reg(h, d, o, &v);
	if (r < 0)
		snprintf(why, cap, "port up, SerDes status unreadable");
	else
		snprintf(why, cap, "port up, SerDes status 0x%08x", (unsigned)v);
	return r == 1;
}

/* boa's step: the next of 1, 3, 4, 7, with the register write that
 * comes with 1; 4 and 7 are forced modes, which boa keeps checking
 * while linked. */
static void sds_step(const struct hw *h, struct dstate *d, FILE *o, const char *why)
{
	uint8_t b[RT_BUF_MAX];
	char num[4], e[48];
	int m = sds_auto_cycle[d->sds_idx], rc;

	sds_say(o, "no host link in LAN_SDS_MODE %d (%s): LAN_SDS_MODE %d", d->sds_mode, why, m);
	snprintf(num, sizeof(num), "%d", m);
	if ((rc = h->write_proc(h->ctx, "/proc/lan_sds/lan_sds_cfg", num)))
		sds_say(o, "/proc/lan_sds/lan_sds_cfg %s: %s", num, strerror(-rc));
	if (m == 1) {
		rt_enc_reg_set(b, RT_SDS_FIBER_REG, RT_SDS_FIBER_VAL);
		if ((rc = rt_do_set(&h->rt, RT_REG_SET, b)))
			sds_say(o, "register 0x%08x = 0x%x: %s", RT_SDS_FIBER_REG, RT_SDS_FIBER_VAL,
				rt_strerr(rc, e, sizeof(e)));
	}
	d->sds_mode = m;
	d->sds_force = m == 4 || m == 7;
	d->sds_idx = (d->sds_idx + 1) % SDS_AUTO_N;
}

/* host.sds_mode = auto, every 2 s: stock boa's host SerDes search (2IY3
 * boa main loop 40bff4..40c334), on the daemon's own clock from its
 * start (boa counts from its own start, one SIGALRM a second).
 *
 * Linked: the port link is read each pass; a port that goes down is a
 * lost link, and the search starts over at 1 (boa also resets port 0's
 * MIB counters there; odi does not: they are its counters too). Every
 * 61 s, a port that says up while the SerDes status register says not
 * linked is turned off and on (rtk_port_adminEnable_set 0, 1 s, 1).
 *
 * Every 21 s while not linked, or linked in a forced mode (4, 7): the
 * two-part check; linked, or the next step.
 *
 * Nothing while the host link drop holds the port down (pon.link_drop):
 * that down is odi's own, not the host's. */
static void pass_sds(const struct hw *h, struct dstate *d, FILE *o)
{
	char why[64];
	uint32_t v;

	if (strcmp(cfg_str(&ca, K("host.sds_mode")), "auto") || ev_stat.link_dropped)
		return;
	d->sds_now += 2;
	if (d->sds_link) {
		int p = sds_port(h, d, o);

		if (p == 0) {
			sds_say(o, "host link lost in LAN_SDS_MODE %d; the search starts over at 1",
				d->sds_mode);
			d->sds_link = 0;
			d->sds_idx = 0;
		} else if (p == 1 && d->sds_now - d->sds_t_reg >= SDS_AUTO_FLAP_S) {
			/* boa flaps on anything but 0x111, a failed read too */
			if (sds_reg(h, d, o, &v) != 1) {
				sds_say(o,
					"host port up but SerDes status 0x%08x: port 0 off and on "
					"(LAN_SDS_MODE %d)",
					(unsigned)v, d->sds_mode);
				if (ev_port_admin(h, 0) == 0) {
					if (d->tick_ms) {
						struct timespec ts = { 1, 0 };

						nanosleep(&ts, NULL);
					}
					if (ev_port_admin(h, 1))
						sds_say(o, "port 0 could not be turned back on");
				}
			}
			d->sds_t_reg = d->sds_now;
		}
	}
	if (d->sds_now - d->sds_t_mode < SDS_AUTO_STEP_S || (d->sds_link && !d->sds_force))
		return;
	d->sds_t_mode = d->sds_now;
	if (sds_linked(h, d, o, why, sizeof(why))) {
		if (!d->sds_link)
			sds_say(o, "host link up in LAN_SDS_MODE %d", d->sds_mode);
		d->sds_link = 1;
		return;
	}
	if (d->sds_link)
		sds_say(o, "host link down in LAN_SDS_MODE %d (%s)", d->sds_mode, why);
	d->sds_link = 0;
	sds_step(h, d, o, why);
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

	if (readds >= TRAP_READDS) {
		DNOTE(DN_TRAP, DN_QUIET, "check: the management trap is no longer checked");
		return;
	}
#ifdef ODI_DEBUG
	/* skip-rg: odi init added no trap (boot.c) */
	if (dbg_skip_rg())
		return;
#endif
	r = mgmt_trap_check(h, o);
	if (r == 0) {
		readds = 0;
		DNOTE(DN_TRAP, DN_QUIET, "check: the management trap is there (or off)");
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

	if (!cfg_int(&ca, K("switch.enforce_storm_control"))) {
		DNOTE(DN_STORM, DN_QUIET,
		      "check: storm control not enforced (switch.enforce_storm_control off)");
		return;
	}
	if ((n = storm_drift(&ca, &h->rt.ro)) > 0) {
		fprintf(o, "odi daemon: %d storm-control setting%s changed (OMCI?); re-asserting\n",
			n, n == 1 ? "" : "s");
		DNOTE(DN_STORM, DN_ACTION, "storm control: %d setting%s changed (OMCI?); re-asserted",
		      n, n == 1 ? "" : "s");
		apply_storm(&ca, &h->rt, o);
	} else {
		DNOTE(DN_STORM, DN_QUIET, "check: storm control as configured, nothing to restore");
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
	guard_health(&ro, &g, NULL, &x);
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
		DNOTE(DN_L2, DN_ACTION, "MAC table: %d setting%s changed (OMCI?); re-asserted", n,
		      n == 1 ? "" : "s");
		apply_l2(cfg_defaults(), &ca, &h->rt, o);
	}
}

/* The ARP copy (pin.h), every 10 s: added again when RG's table lacks
 * it. A failed add is retried at the next check, whatever came before;
 * one that worked but did not stay, 3 times in a row, stops the checks
 * (as the trap's), so RG never gets a new copy every 10 s. */
static void pass_arp(const struct hw *h, struct dstate *d, FILE *o)
{
	int r, n;

	if (pin_arp_off())
		return;
	if (d->arp_readds >= TRAP_READDS) {
		DNOTE(DN_ARP, DN_QUIET, "check: the ARP copy is no longer checked");
		return;
	}
	/* a failure is said when the count is a power of two */
	n = pin_arp_fails() + 1;
	r = pin_arp(h, 0, "odi daemon: ", (n & (n - 1)) ? NULL : o);
	if (r > 0) {
		fprintf(o, "odi daemon: the ARP copy RG ACL was gone; added again\n");
		DNOTE(DN_ARP, DN_ACTION, "the ARP copy RG ACL was gone; added again");
		if (++d->arp_readds == TRAP_READDS) {
			fprintf(o,
				"odi daemon: the ARP copy did not stay after %d tries; no longer "
				"checked\n",
				TRAP_READDS);
			DNOTE(DN_ARP, DN_ACTION, "the ARP copy did not stay after %d tries",
			      TRAP_READDS);
		}
	} else if (r == 0) {
		d->arp_readds = 0;
		DNOTE(DN_ARP, DN_QUIET, "check: the ARP copy RG ACL is there");
	} else {
		DNOTE(DN_ARP, DN_ACTION,
		      "the ARP copy RG ACL is gone and could not be added (%d "
		      "failed adds)",
		      n);
	}
}

/* The management pins (pin.h). Every 2 s the LAN port's PVID: a new
 * one is pinned at once. full (every 10 s): every pin is checked and
 * what is gone added again. */
static void pass_pins(const struct hw *h, struct dstate *d, int full, FILE *o)
{
	uint32_t pvid, svc = pin_svc_vid(&ca);
	char what[96];
	const char *act;
	int r, moved;

	if (full)
		pass_arp(h, d, o);
	if (!pin_enabled() || pin_lan_pvid(&h->rt.ro, &pvid))
		return;
	moved = d->pin_have && pvid != d->pin_pvid;
	if (moved) {
		act = pvid == svc ? "the PON's VLAN (vlan.vid): not pinned there"
				  : "pinning br0's MAC there";
		fprintf(o, "odi daemon: the LAN port's PVID changed %u -> %u (OMCI?): %s\n",
			(unsigned)d->pin_pvid, (unsigned)pvid, act);
#ifdef ODI_DEBUG
		dbg_note("daemon: the LAN port's PVID changed %u -> %u: %s", (unsigned)d->pin_pvid,
			 (unsigned)pvid, act);
#endif
	}
	if (!full && !moved && d->pin_have)
		return;
	d->pin_pvid = pvid;
	d->pin_have = 1;
	r = pin_l2(h, pvid, svc, "odi daemon: ", o, what, sizeof(what));
	if (r > 0) {
		fprintf(o, "odi daemon: management pin: %d L2 entr%s for br0's MAC added (VLAN %s)\n",
			r, r == 1 ? "y" : "ies", what);
		DNOTE(DN_PIN, DN_ACTION, "management pin: %d L2 entr%s added (VLAN %s)", r,
		      r == 1 ? "y" : "ies", what);
	} else if (r == 0) {
		DNOTE(DN_PIN, DN_QUIET, "check: management pins there (VLAN %s)", what);
	} else {
		DNOTE(DN_PIN, DN_ACTION, "management pin: an L2 add failed (VLAN %s)", what);
	}
}

/* The scans of the OLT's VLAN rules: their start in s after O5, then
 * every L2_SCAN_EVERY; the kernel lines reach logd within L2_SCAN_WAIT. */
static const int l2_scan_at[] = { 15, 45, 120 };
#define L2_SCAN_N 3
#define L2_SCAN_EVERY 600
#define L2_SCAN_WAIT 3

/* A finished scan: kept for show status and probe, and said when the
 * rules are not the last scan's. */
static void l2_scan_done(FILE *o)
{
	struct l2rule r[L2_MAX], was[L2_MAX];
	char lead[64];
	int vid = !strcmp(cfg_str(&ca, K("vlan.mode")), "pvid") ? (int)cfg_int(&ca, K("vlan.vid"))
								: 0;
	int was_vid, n = l2_scan_end(r), k = n < L2_MAX ? n : L2_MAX, m = l2_load(was, &was_vid);

	if (n < 0)
		return;
	if (n == m && vid == was_vid && !memcmp(r, was, (size_t)k * sizeof(r[0])))
		return;
	if (l2_save(r, n, vid))
		fprintf(o, "odi daemon: keeping the OLT's VLAN rules: %s\n", strerror(errno));
	snprintf(lead, sizeof(lead), "odi daemon: vlan %s: ", cfg_str(&ca, K("vlan.mode")));
	l2_hint(lead, o);
}

static void pass_l2scan(const struct hw *h, struct dstate *d, int n, FILE *o)
{
	struct l2rule none[L2_MAX];
	char buf[64];
	int age;

	if (d->pon_state != 5) {
		if (d->scan_at)
			(void)l2_scan_end(none);
		d->o5_at = d->scan_at = d->scan_k = 0;
		return;
	}
	if (!d->o5_at)
		d->o5_at = n;
	age = n - d->o5_at;
	if (d->scan_at) {
		if (n - d->scan_at >= L2_SCAN_WAIT) {
			d->scan_at = 0;
			l2_scan_done(o);
		}
		return;
	}
	if (age < (d->scan_k < L2_SCAN_N
		       ? l2_scan_at[d->scan_k]
		       : l2_scan_at[L2_SCAN_N - 1] + (d->scan_k - L2_SCAN_N + 1) * L2_SCAN_EVERY))
		return;
	d->scan_k++;
	d->scan_at = n;
	l2_scan_start();
	/* the read makes pf_rg print the rules (printk); what it returns is
	 * not the text */
	(void)h->read_file(h->ctx, "/proc/omci/l2", buf, sizeof(buf));
}

/* The kernel's packet redirect to user app 5, stock sfpapp (hw.h
 * sfp_app_recv): with no one registered it says "send to user app (5)
 * fail (-1)" every 1.2 s. The daemon takes app 5 and drops what comes.
 * Stock sfpapp's commands, the payload's first byte (libpr's receive
 * strips only the 16-byte netlink header, libpr 1064..10a4): 1 set the
 * LOID and its password (the 24 + 12 bytes after it, a payload of at
 * least 37; flash set, then omcicli set loid), 2 `flash default cs`, 3
 * the LOID auth status, which it answers with one byte to user app 7
 * (ptk_redirect_userApp_sendPkt(sock, 7, 0, 1, &status), sfpapp
 * 400b40..400be4): the first digit `omcicli get loidauth` prints, the
 * OLT's ONT-G credentials status. odi holds no LOID auth status and
 * offers none of the three in-band: the LOID is identity.loid, a reset
 * is odi's own, and a host that asks 3 gets no answer. Every pass (a
 * failed registration every 60), the count to P_SFPAPP for show status:
 * "<count> <last command> <errno>". */
static void pass_sfp_app(const struct hw *h, int n)
{
	static long long count;
	static int last = -1, err = -1; /* -1: not tried yet */
	unsigned char b[1];
	char line[64];
	int k, e;
	long r = 0;

	if (!h->sfp_app_recv || (err > 0 && n % 60))
		return;
	for (k = 0; k < 16 && (r = h->sfp_app_recv(h->ctx, b, sizeof(b))) > 0; k++) {
		count++;
		last = b[0];
	}
	e = r < 0 ? (int)-r : 0;
	if (e && e != err)
		odi_log(LS_WARNING, "sfpapp", NULL,
			"user app 5 (stock sfpapp) not taken: %s; the kernel's sends to it fail",
			strerror(e));
	if (!k && e == err)
		return;
	err = e;
	snprintf(line, sizeof(line), "%lld %d %d\n", count, last, err);
	atomic_write(odi_path(P_SFPAPP), line, strlen(line));
}

/* /proc/lan_sds/eeprom read back from the kernel log (l2hint.h): once,
 * EEP_AT passes after the daemon starts (logd reads the kernel log by
 * then), kept L2_SCAN_WAIT passes later. */
#define EEP_AT 5
static void pass_eeprom(const struct hw *h, int n)
{
	char buf[64];

	if (n == EEP_AT) {
		eep_scan_start();
		/* the read makes the driver print the page; what it returns
		 * is nothing */
		(void)h->read_file(h->ctx, "/proc/lan_sds/eeprom", buf, sizeof(buf));
	} else if (n == EEP_AT + L2_SCAN_WAIT) {
		(void)eep_scan_end();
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
		/* br0's port first: without it nothing else reaches the host */
		(void)pin_port(h, "odi daemon: ", o, &d->port_fails);
		if (n % 2 == 0) {
			pass_link(h, d, o);
			pass_pon_state(h, d);
			pass_sds(h, d, o);
			pass_pins(h, d, n % 10 == 0, o);
		}
		pass_l2scan(h, d, n, o);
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
#ifdef ODI_DEBUG
		ladder_pass(h, &d->ladder, 1, o);
#endif
		unlock_run();
	}
#ifdef ODI_DEBUG
	else
		ladder_pass(h, &d->ladder, 0, o);
#endif
	pass_sfp_app(h, n);
	pass_eeprom(h, n);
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
	d.sds_mode = sds_mode_value("auto"); /* what odi init wrote */
	d.tick_ms = tick;
	pr_init(&d.rec);
#ifdef ODI_DEBUG
	ladder_init(&d.ladder);
#endif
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
	if (load_running(&ca) < 0)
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
