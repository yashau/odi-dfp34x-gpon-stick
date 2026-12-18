/* The debug build's management ladder (docs/first-flash.md, "Debug
 * image"): when management is lost after the PON reaches O5, odi daemon
 * tries one change to the LAN side of the switch at a time and logs
 * which one brings it back. Only in a debug build (make DEBUG=1), like
 * dbg.h; the daemon calls it every pass. Off unless <config
 * dir>/odi-debug/ladder exists: the loss it was made for turned out to
 * be stock's mib_EthUni.so taking eth0.2 out of br0, which none of its
 * steps touches, so it is kept only for a loss of another kind.
 *
 * Armed once the PON reached O5 and br0 has received unicast to
 * its own MAC since the daemon started (management worked once). It
 * starts at O5 + LADDER_AFTER_O5 s once br0 has had no unicast to its
 * own MAC (PACKET_HOST frames, as the trial guard counts them, or a new
 * ICMP echo request in /proc/net/snmp) for LADDER_QUIET s. Then, one
 * step at a time: the change, with the state it touches before and
 * after; LADDER_WAIT s; whether unicast to br0 came back, with the ICMP
 * echo counters and eth0.2's packet counters; a step that did not help
 * is undone before the next. The first step that helps stays and ends
 * the ladder ("ladder: step N restored management"); so does the last
 * one failing. The steps touch only the LAN port, the CPU port and RG's
 * LAN side, never the PON:
 *
 *   1 rg-trap    the RG management trap (boot.c), added again if gone
 *   2 acl-trap   an RG ACL at weight LADDER_ACL_WEIGHT, above every
 *                other: ingress port 0 and DMAC br0's MAC, trap to the
 *                CPU (action 2; the 2IY3 refuses raw switch ACL adds
 *                while RG runs). An undo deletes it only while the
 *                index still holds the ladder's rule
 *   3 vlan-off   VLAN function off, PVID 0 on ports 0 and 3 (the 2C3's
 *                pf_rtk.ko way)
 *   4 vlan-4009  port 0 an untagged member of VLAN 4009, the CPU port a
 *                member (diagnostic)
 *   5 pvid-4009  port 0's PVID back to 4009 (diagnostic)
 *   6 meters     port 0's storm control off, every RG share meter at
 *                rate 0 at the maximum (diagnostic)
 *
 * With no unicast seen by O5 + LADDER_AFTER_O5 s it says once that it
 * is not armed, and arms at the first. The management pins (pin.h) stay
 * throughout: no step and no undo removes them.
 *
 * Every line goes to odi's log, to pon-<n>.log once the O5 capture
 * started it, and, rate-limited, to boot-<n>.log. Without
 * odi-debug/ladder it says "off" once and does nothing more; removing the
 * file turns a running ladder off (a step in place is undone first). */
#ifndef ODI_LADDER_H
#define ODI_LADDER_H

#ifdef ODI_DEBUG

#include <stdint.h>
#include <stdio.h>

#include "hw.h"

#define LADDER_AFTER_O5 15 /* s after O5 before the ladder may start */
#define LADDER_QUIET 5     /* s without unicast to br0 that start it */
#define LADDER_WAIT 15     /* s each step is given */
#define LADDER_STEPS 6
#define LADDER_RG_METERS 32 /* RG share meters looked at by step 6 */
#define LADDER_ACL_WEIGHT 1000 /* step 2's RG ACL, above odi's 500 and 400 */

enum { LD_WAIT_O5, LD_WATCH, LD_STEP, LD_DONE, LD_OFF };

/* A step's saved state, for its undo. */
struct ld_save {
	int trap_added;
	int32_t acl_idx; /* -1: none added */
	uint32_t vlan_en, pvid_lan, pvid_cpu;
	uint32_t member, untag;
	uint32_t storm[4]; /* port 0's enable per storm type, uc umc mc bc */
	unsigned nmeters;
	uint32_t meter[LADDER_RG_METERS], ifg[LADDER_RG_METERS];
};

struct ladder {
	int st;
	int now;     /* the ladder's clock: s (daemon passes) since start */
	int t5;      /* when O5 was first seen */
	int last_uni; /* the last unicast to br0 (or new echo request) */
	int seen;    /* unicast to br0 seen since the daemon started */
	int unarmed; /* 1: "not armed" said (none seen by O5+15 s); 2: armed since */
	int step;    /* the step in place (0-based) */
	int t_step;  /* when it was put in place */
	unsigned uni; /* unicast to br0 since then */
	unsigned long other; /* other frames since the last line that said */
	int br0_err; /* br0 unreadable, said once */
	unsigned char mac[6];
	int have_mac;
	long long echos, replies, rx, tx; /* at the step; -1 unknown */
	long long last_echos;
	/* boot-<n>.log rate limit: tokens and lines held back */
	int tokens, t_token;
	unsigned held;
	struct ld_save sv;
};

void ladder_init(struct ladder *l);
/* One daemon pass (1 s). locked: the run-directory lock is held, so the
 * hardware may be touched; otherwise only br0's frames are counted. */
void ladder_pass(const struct hw *h, struct ladder *l, int locked, FILE *o);

#endif
#endif
