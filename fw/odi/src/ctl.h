/* Plumbing shared by the commands, `odi init` and `odi daemon`. */
#ifndef ODI_CTL_H
#define ODI_CTL_H

#include <stdio.h>

#include "cfg.h"
#include "confirm.h"

/* Two working configs and a write buffer, shared so that no command
 * needs more than these (each struct cfg is about 12 KB). */
extern struct cfg ca, cb;
extern char wbuf[CFG_FILE_MAX + 1];

/* "odi: <message>" on stderr; returns 1. */
int err1(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* The run-directory lock (flock), held until exit or unlock_run().
 * lock_try_run() does not wait: 0 locked, 1 busy, -1 error. */
int lock_run(void);
int lock_try_run(void);
void unlock_run(void);

/* Load a config copy: 0 loaded, 1 missing, -1 error (printed). */
int load(struct cfg *c, int which);
/* applied.toml, else the startup config, else defaults. 0 or -1. */
int load_applied(struct cfg *c);
/* pending.toml (*have = 1), else as load_applied; in safe mode, else
 * the startup config (safe.h). 0 or -1. */
int load_pending(struct cfg *c, int *have);
/* Atomic write of a config copy; 0 or 1 (printed). */
int write_cfg(int which, const struct cfg *c);

void state_load(struct cstate *s);
int state_save(const struct cstate *s);
/* Carry out confirm actions; 0 or the number of failures. */
int run_actions(const struct cstate *s, unsigned act, FILE *o);
int do_rollback(FILE *o);
/* One confirm check (MAC check, then deadline). */
int do_tick(FILE *o);
/* At boot: an armed confirm becomes a trial, an unconfirmed trial
 * restores the old startup config and reboots. 0, 1 error, 2 rebooted. */
int do_boot(FILE *o);
/* The confirm timer: a forked child, unless `odi daemon` runs. */
void spawn_timer(unsigned id);
/* PID of the running `odi daemon` (from its pid file), or 0. */
int daemon_pid(void);

#endif
