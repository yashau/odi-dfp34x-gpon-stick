/* The SNMP agent and event reporting inside `odi daemon`: no extra
 * process, no threads. The daemon calls agent_pass() once per 1-second
 * pass and sleeps in agent_wait(), which answers requests on the UDP
 * socket (select with a timeout) until the next pass is due.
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

#ifndef ODI_DEVLOG
#define ODI_DEVLOG "/dev/log"
#endif

/* Where events are echoed besides syslog: the daemon's own log when it
 * is not the kernel log (klogd already copies that into syslog). */
extern FILE *ev_echo;

void agent_start(const struct hw *h, FILE *o);
/* s: the confirm state read this pass, or NULL when the lock was busy;
 * reloaded: applied.toml changed this pass. */
void agent_pass(const struct hw *h, int pass, const struct cstate *s, int reloaded, FILE *o);
/* Sleep ms, answering SNMP requests meanwhile; returns early on a signal. */
void agent_wait(long ms);
void agent_stop(const struct hw *h, FILE *o);

/* One event to syslog (facility daemon): sev is the syslog severity,
 * msgid a short tag ("gponDown"), sd RFC 5424 SD-PARAMs ("state=\"1\"")
 * or NULL. One datagram to /dev/log; the single place that writes
 * events to syslog. */
void event_log(int sev, const char *msgid, const char *sd, const char *fmt, ...)
	__attribute__((format(printf, 4, 5)));

/* Value checks for the registry. */
int chk_community(const char *s, char *msg, size_t cap);
int chk_source(const char *s, char *msg, size_t cap);
int chk_receiver(const char *s, char *msg, size_t cap);
int chk_dbm(const char *s, char *msg, size_t cap);

/* "a.b.c.d" or "a.b.c.d/n" -> network and mask (host order). 0 or -1. */
int parse_source(const char *s, uint32_t *net, uint32_t *mask);
/* "a.b.c.d" or "a.b.c.d:port" (default 162). 0 or -1. */
int parse_receiver(const char *s, uint32_t *addr, unsigned *port);
/* "-28" or "-28.5" (dBm, -50..10) -> 0.01 dBm. 0 or -1. */
int parse_dbm(const char *s, int *cdbm);

#endif
