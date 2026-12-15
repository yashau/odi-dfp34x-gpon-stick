/* The wall clock of a stick without an RTC: its state (unsynced, restored
 * from the fake-hwclock file, synced by SNTP), the fake-hwclock file
 * itself, and the reboot that saves the clock first.
 *
 * The state lives in /var/run/odi/time: `odi init` writes it after the
 * restore, odi daemon after each sync, `odi show time` reads it. */
#ifndef ODI_CLOCK_H
#define ODI_CLOCK_H

#include <stdio.h>

#include "cfg.h"
#include "hw.h"

enum { TS_UNSYNCED, TS_RESTORED, TS_SYNCED };

struct tstate {
	int st;
	long long restored;  /* the time restored at boot, s (0: none) */
	char server[81];     /* the server of the last sync, as configured */
	char addr[16];       /* and its address */
	long long offset_us; /* the offset measured then */
	int stepped;         /* corrected by a step (1) or a slew (0) */
	long long sync_real; /* wall time of the last sync, s */
	long long sync_mono; /* monotonic time of the last sync, s */
	long long next_mono; /* the next attempt, monotonic s (0: none) */
	int fails;           /* failed attempts since the last sync */
	char err[96];        /* why the last attempt failed */
};

void tstate_load(struct tstate *t);
int tstate_save(const struct tstate *t);
const char *tstate_name(int st);

/* The running clock is saved at most once a day, and only once it is
 * worth keeping (synced, or restored and moved on since). */
#define CLOCK_SAVE_EVERY 86400LL
/* Plausible saved times: 2020-01-01 .. 2100-01-01. */
#define CLOCK_MIN 1577836800LL
#define CLOCK_MAX 4102444800LL

/* Should now (s) replace saved (s, -1 if there is none)? periodic: the
 * daemon's daily save; else an orderly reboot. */
int clock_should_save(int st, long long now, long long saved, int periodic);
/* The saved time, or -1 (none, or not a plausible time). */
long long clock_saved(void);
/* Save the clock if clock_should_save says so: 1 saved, 0 not, -1 error. */
int clock_save(const struct hw *h, int periodic);
/* `odi init`: step the clock to the saved time (never back), mark it
 * restored. 0, or 1 if the step failed. */
int clock_restore(const struct hw *h, FILE *o);

/* Every reboot odi does: save the clock, then reboot. */
int sys_reboot(const struct hw *h);

/* `odi show time` */
int show_time(const struct hw *h, const struct cfg *c, FILE *o);

/* "2026-12-16 10:00:00" (UTC) */
void fmt_utc(long long sec, char *buf, size_t cap);

#endif
