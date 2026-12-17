/* The SNMP agent and event reporting inside `odi daemon`: no extra
 * process, no threads. The daemon calls agent_pass() once per 1-second
 * pass, polls agent_fd() with its other sockets and calls agent_input()
 * when it is readable. Events go to the log through odi_log().
 *
 * Settings ([snmp], [pon.link_drop] in odi.toml) apply live: each pass
 * reads them from the applied config, and the socket is reopened when
 * the listen address or port changes. */
#ifndef ODI_SNMP_AGENT_H
#define ODI_SNMP_AGENT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "confirm.h"
#include "hw.h"

/* o: the daemon's output (start-up and link-drop messages). */
void agent_start(const struct hw *h, FILE *o);
/* s: the confirm state read this pass, or NULL when the lock was busy;
 * reloaded: applied.toml changed this pass. */
void agent_pass(const struct hw *h, int pass, const struct cstate *s, int reloaded, FILE *o);
/* The UDP socket to poll, or -1 (SNMP off, or not bound). */
int agent_fd(void);
/* The socket is readable: answer what is queued (bounded). */
void agent_input(void);
void agent_stop(const struct hw *h, FILE *o);
/* The daemon's DNS client, for trap receivers given as host names. */
struct dnsc;
void agent_dns(struct dnsc *d);

/* Value checks for the registry. */
int chk_community(const char *s, char *m, size_t cap);
int chk_source(const char *s, char *m, size_t cap);
int chk_receiver(const char *s, char *m, size_t cap);
int chk_dbm(const char *s, char *m, size_t cap);

/* "a.b.c.d" or "a.b.c.d/n" -> network and mask (host order). 0 or -1. */
int parse_source(const char *s, uint32_t *net, uint32_t *mask);
/* "a.b.c.d" or "a.b.c.d:port" (default 162). 0 or -1. */
int parse_receiver(const char *s, char *host, size_t hcap, unsigned *port);
/* "-28" or "-28.5" (dBm, -50..10) -> 0.01 dBm. 0 or -1. */
int parse_dbm(const char *s, int *cdbm);

#endif
