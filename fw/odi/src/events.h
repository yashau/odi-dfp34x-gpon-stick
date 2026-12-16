/* "Fail loudly": what odi daemon watches every pass, the events it
 * raises (SNMPv2 traps and syslog), and the optional host link drop.
 *
 * ev_collect() reads the stick into a snapshot (struct odi_stat); the
 * SNMP agent answers from that snapshot, so a request never touches the
 * hardware except for the two PON octet counters. ev_detect() and
 * ld_step() are pure state machines over snapshots, tested on the host.
 * See docs/custom-firmware.md, "SNMP and events". */
#ifndef ODI_EVENTS_H
#define ODI_EVENTS_H

#include <stdint.h>

#include "hw.h"

/* Seconds after daemon start before "not in O5" counts as a GPON
 * failure when O5 has not been seen yet (AGENTS.md: about 3 minutes
 * from power-up to a working WAN). */
#define EV_BOOT_GRACE 180
/* RX power must climb this far above the threshold to clear (0.01 dB). */
#define EV_RX_HYST 100
/* After the host link comes back, wait this long before the restored
 * trap so the host has linked and can receive it. */
#define EV_LINK_SETTLE 5

struct odi_stat {
	long long t;               /* monotonic seconds of the last pass */
	int pon_rc;                /* rtdrv result of the reads below; 0 ok */
	uint32_t pon;              /* 0..7: O1..O7 */
	int pon_known;             /* pon was read at least once */
	long long pon_since;       /* when pon last changed */
	uint32_t pon_change;       /* sysUpTime ticks at that change; 0 none */
	int alarm_rc;
	unsigned alarms;           /* bit t: rtk alarm type t raised (1..7) */
	int link_rc;
	uint32_t sd, sync;
	int optics_rc;
	int temp_dc;               /* 0.1 degC, the module's word as is */
	int volt_mv, bias_ua;
	int tx_cdbm, rx_cdbm;      /* 0.01 dBm */
	int omci_pid;              /* at the last check: -1 unknown, 0 not running */
	unsigned omci_checks;      /* counts the daemon's omci_app checks */
	unsigned omci_restarts;
	int cfg_state;             /* CS_* */
	int cfg_event;             /* CFGEV_* */
	uint32_t cfg_event_ticks;
	unsigned cfg_rollbacks;    /* rollbacks seen by the daemon */
	int bank_running, bank_committed; /* -1 unknown */
	int link_dropped;          /* host link down by odi (until it settles) */
	int safe_mode;             /* this boot runs in boot-loop safe mode (safe.h) */
	int safe_boots;            /* the boot-loop count when it started */
};

enum { CFGEV_NONE, CFGEV_APPLIED, CFGEV_CONFIRMED, CFGEV_ROLLEDBACK };

extern struct odi_stat ev_stat;

/* Notifications: the last arc under odiNotifications.0 (ODI-MIB). */
enum {
	TRAP_COLDSTART = 0, /* SNMPv2-MIB coldStart, not ours */
	TRAP_GPON_DOWN = 1, TRAP_GPON_UP, TRAP_ALARM_RAISED, TRAP_ALARM_CLEARED,
	TRAP_OMCI_DOWN, TRAP_OMCI_UP, TRAP_CONFIG_ROLLBACK, TRAP_RX_LOW, TRAP_RX_NORMAL,
	TRAP_LINK_DROPPED, TRAP_LINK_RESTORED, TRAP_SAFE_MODE, TRAP_N
};

struct ev {
	uint8_t trap;
	uint8_t arg;      /* alarm type for the alarm traps */
	uint32_t repeat;  /* 0 first report, n the n-th repeat */
};

/* Conditions with a raised/cleared state. */
enum { EC_GPON, EC_ALARM, EC_OMCI = EC_ALARM + 7, EC_RXLOW, EC_LINK, EC_SAFE, EC_N };

struct ev_det {
	int started, seen_o5;
	long long start;
	struct {
		uint8_t active;
		uint32_t repeats;
		long long sent;
	} c[EC_N];
	int omci_pid;
	unsigned omci_checks, rollbacks;
};

struct ev_cfg {
	unsigned repeat;  /* seconds; 0 = never repeat */
	int rx_low_on;
	int rx_low;       /* 0.01 dBm */
};

#define EV_MAX 16

void ev_init(struct ev_det *d, long long now);
/* Events for this snapshot, in order; returns how many (<= max). */
int ev_detect(struct ev_det *d, const struct odi_stat *s, const struct ev_cfg *c, long long now,
	      struct ev *out, int max);

/* Host link drop: down after `grace` seconds out of O5, back on O5;
 * at least `hold` seconds between changes; only once O5 was seen since
 * the daemon started (a stick that never reaches O5, e.g. after a bad
 * serial, stays reachable; a power cycle during an outage too). */
struct ld {
	int down, seen_o5, bad, changed;
	long long bad_since, change;
};
enum { LD_NONE, LD_DROP, LD_RESTORE };
int ld_step(struct ld *l, int enabled, int pon_known, uint32_t pon, long long now, unsigned grace,
	    unsigned hold);

/* Fill the snapshot: PON state every pass, alarms and link every pass,
 * optics every 5th. pass counts from 1. now in monotonic seconds,
 * ticks the current sysUpTime. */
void ev_collect(const struct hw_ro *h, struct odi_stat *s, int pass, long long now, uint32_t ticks);

/* SFF-8472 words -> the snapshot's units. */
int ev_power_cdbm(unsigned w);

/* Port 0 (the SFP host side) admin enable, rtk_port_adminEnable_get/set. */
int ev_port_admin(const struct hw *h, int enable);
int ev_port_admin_get(const struct hw_ro *h, uint32_t *en);

#endif
