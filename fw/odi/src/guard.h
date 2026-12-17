/* The trial guard: a new bank boots once (U-Boot's sw_tryactive), and
 * if its userland is broken the stick must not sit there until someone
 * power-cycles it. On a trial boot (the running bank is not sw_commit)
 * `odi init` forks a small guard process first thing. It reboots, which
 * returns to the committed bank, unless the boot proves healthy within
 * system.trial_timeout seconds:
 *
 *   - `odi init` finished with status 0 (if it dies or fails: reboot at
 *     the next check, without waiting for the deadline);
 *   - something listens on ssh.port (dropbear);
 *   - `odi daemon` is alive;
 *   - omci_app runs (system.trial_omci, default on);
 *   - the host link is up (rt_host_link);
 *   - br0 has received a unicast frame to its own MAC (once is enough):
 *     the proof that the host's traffic reaches the IP stack.
 *
 * Healthy means all of them at two checks in a row (5 s apart); the guard
 * then stands down and the trial stays running until a power cycle, or
 * until `odi system firmware install --commit` makes it permanent (which
 * also stops an armed guard). The state is in /var/run/odi/trial-guard. */
#ifndef ODI_GUARD_H
#define ODI_GUARD_H

#include <stddef.h>
#include <stdio.h>

#include "hw.h"

enum { G_NONE, G_ARMED, G_HEALTHY, G_COMMITTED, G_REBOOT };

struct gstate {
	int st;
	int bank;            /* the trial bank */
	long long armed;     /* monotonic seconds when armed */
	unsigned timeout;
	int omci;            /* omci_app required */
	int port;            /* ssh.port */
	int initpid;
	int unicast;         /* br0 has received a unicast frame to its MAC */
	char why[320];       /* G_REBOOT: the reason */
};

/* What the guard has read from br0 (guard_frames). */
struct gframes {
	int seen;            /* a frame to br0's own MAC, delivered to this host */
	unsigned long other; /* frames on br0 that were not */
	int err;             /* the last read's error (-errno), or 0 */
};

struct ghealth {
	int init_done, init_rc, ssh, daemon, omci;
	int link;           /* the host link, read as the SerDes search does */
	char link_why[48];  /* what the read saw (rt_host_link) */
	int unicast;        /* br0 has received a unicast frame to its MAC */
	char uni_why[80];   /* what the guard saw on br0 instead */
};

enum { GA_WAIT, GA_OK, GA_REBOOT };

/* 1 if the running bank is a trial (not sw_commit), 0 if not, -1 if it
 * can't be told (err set). bank: the running bank. */
int guard_trial(const struct hw_ro *h, int *bank, char *err, size_t cap);

/* 0, or -1 if there is no (readable) state file. */
int guard_load(struct gstate *g);
int guard_save(const struct gstate *g);

/* Reads the frames pending on br0, without waiting (h->frame_recv),
 * until one counts: delivered to this host (PACKET_HOST) with br0's
 * current MAC (/sys/class/net/br0/address) as its destination.
 * Broadcasts, multicasts and frames to another MAC (a bridge port's)
 * don't. Then fr->seen is set and the socket closed. */
void guard_frames(const struct hw *h, struct gframes *fr);

/* fr: the guard's reads of br0, or NULL (only g->unicast counts). */
void guard_health(const struct hw_ro *h, const struct gstate *g, const struct gframes *fr,
		  struct ghealth *x);

/* One check: GA_OK when healthy now, GA_REBOOT with why set, else
 * GA_WAIT. init_gone: `odi init` exited (its pid is gone). */
int guard_decide(const struct gstate *g, const struct ghealth *x, int init_gone, long long now,
		 char *why, size_t cap);

/* Write the state and fork the guard (called by `odi init`). 0 or -1. */
int guard_arm(const struct hw *h, int bank, unsigned timeout, int omci, int port);
/* `odi init` once the config is loaded: its timeout, omci and port. */
void guard_configure(unsigned timeout, int omci, int port);
/* `odi init`'s last act: its exit status for the guard. */
void guard_init_done(int rc);
/* `--commit`: stop an armed guard. 1 if one was stopped. */
int guard_stop(void);

/* Lines for `odi system firmware status`. */
void guard_status(const struct hw_ro *h, int running, int commit, FILE *o);

#endif
