/* The `apply --confirm` state machine (pure: no I/O). The caller does
 * what the returned action bits say. See docs/custom-firmware.md, "CLI".
 *
 *   idle  --apply --confirm T-->  armed   (rollback point saved, timer)
 *   armed --confirm-->            idle    (rollback point dropped)
 *   armed --rollback / expiry-->  idle    (applied restored; startup too
 *                                          if the apply wrote it)
 *   armed (wrote startup) --boot-->  trial (timer restarts: T from boot)
 *   armed (live only)     --boot-->  idle  (the reboot already undid it)
 *   trial --confirm-->            idle
 *   trial --rollback / expiry-->  idle    (startup restored, reboot)
 *   trial --boot-->               idle    (startup restored before the
 *                                          config is loaded)
 */
#ifndef ODI_CONFIRM_H
#define ODI_CONFIRM_H

enum { CS_IDLE, CS_ARMED, CS_TRIAL };
enum { CE_APPLY, CE_CONFIRM, CE_ROLLBACK, CE_TICK, CE_BOOT };

#define CA_REFUSE           0x01 /* not allowed in this state */
#define CA_SAVE_POINT       0x02 /* keep applied (and startup) to roll back to */
#define CA_START_TIMER      0x04
#define CA_RESTORE_APPLIED  0x08 /* re-apply the saved applied config */
#define CA_RESTORE_STARTUP  0x10 /* put the saved startup file back */
#define CA_REBOOT           0x20
#define CA_DROP_POINT       0x40 /* delete the rollback point and state */

struct cstate {
	int st;
	int reboot;              /* the apply wrote the startup config */
	long long deadline;      /* monotonic seconds; valid within a boot */
	unsigned timeout;        /* seconds */
	unsigned id;             /* which apply this is (timer identity) */
	int mac;                 /* the apply changed identity.mac/mac_key */
	int misses;              /* consecutive checks without omci_app */
};

/* How many consecutive checks (5 s apart) without omci_app, in a trial
 * boot after a MAC change, count as the MAC check failing. */
#define CONFIRM_MAC_MISSES 3

/* For CE_APPLY: timeout 0 means a plain apply (no confirm); reboot says
 * whether the apply writes the startup config. */
unsigned confirm_step(struct cstate *s, int ev, long long now, unsigned timeout,
		      int reboot);

/* In a trial boot after a MAC change, omci_app exits when the MAC and
 * MAC_KEY don't match ("mac_check fail"). Call once per check with
 * whether omci_app runs; returns the rollback actions once it has been
 * gone CONFIRM_MAC_MISSES times in a row, else 0. */
unsigned confirm_omci_check(struct cstate *s, int omci_running);

const char *confirm_state_name(int st);

/* "5m", "300", "90s", "1h" -> seconds; -1 if invalid or out of 30s..1d. */
long confirm_parse_time(const char *s);

#endif
