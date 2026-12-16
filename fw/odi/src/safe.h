/* Boot-loop safe mode. A config that crashes or hangs the stick on every
 * boot (a bad management address with no console at hand, a key that
 * trips a driver) must not need a serial cable to undo.
 *
 * /var/config/odi.boots counts the boots in a row that did not become
 * healthy. `odi init` adds one at each boot; `odi daemon` sets it back to
 * 0 once the boot is healthy: the daemon has run SAFE_HEALTHY_S seconds
 * and something listens on ssh.port. When system.safe_mode.boots (default
 * SAFE_AFTER; 0 = never, the counter still counts) boots in a row were
 * not healthy, `odi init` ignores odi.toml and runs on the built-in
 * defaults (management on the default address, only the SSH keys baked
 * into the image, omci_app not started: the identity is in odi.toml).
 * Only the [log] and [snmp] tables are taken from odi.toml, if they are
 * valid, so the alarm reaches the syslog server and trap receivers.
 *
 * Safe mode lasts until `odi system safe-mode off` (or a power cycle
 * after the counter was cleared): a healthy boot in safe mode does not
 * clear it, or the stick would loop again. In safe mode the config
 * commands edit odi.toml (pending starts from it) and `config save`
 * writes it; `config apply` is refused, the running config being the
 * defaults. The marker /var/run/odi/safe-mode holds the reason. */
#ifndef ODI_SAFE_H
#define ODI_SAFE_H

#include <stddef.h>
#include <stdio.h>

#include "cfg.h"

#define SAFE_AFTER 3
#define SAFE_HEALTHY_S 120

/* system.safe_mode.boots from odi.toml: unhealthy boots in a row before
 * safe mode, 0 = never. SAFE_AFTER if the file is missing, does not
 * parse, or the value is bad: never 0 by accident. */
int safe_threshold(void);

/* The counter: boots in a row that were not healthy (0 if no file). */
int safe_boots(void);

/* `odi init`, with the config partition mounted: count this boot.
 * Returns 1 when this boot must run in safe mode (why filled), else 0. */
int safe_boot(FILE *o, char *why, size_t cap);

/* 1 if this boot runs in safe mode (why filled when non-NULL). */
int safe_active(char *why, size_t cap);
/* Mark this boot as being in safe mode (the reason). 0 or -1. */
int safe_mark(const char *why);

/* The defaults, plus [log] and [snmp] from startup if they are valid. */
void safe_config(struct cfg *c, const struct cfg *startup, FILE *o);

/* odi daemon: this boot is healthy; clears the counter (not in safe
 * mode). 1 if it was cleared, 0 if nothing to do, -1 on error. */
int safe_healthy(void);

/* `odi system safe-mode off`: clear the counter; the next boot is a
 * normal one. 0 or -1. */
int safe_off(void);

#endif
