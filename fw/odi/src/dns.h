/* A small non-blocking DNS client (A records, IPv4) for odi daemon: NTP
 * servers, syslog targets and trap receivers may be host names, and the
 * daemon's loop must never block in getaddrinfo().
 *
 * Each query goes out on its own UDP socket, bound to a random source
 * port and connected to the resolver (the kernel drops datagrams from
 * anyone else), with a random ID. An answer must echo the ID and the
 * question and stay in bounds; anything else is ignored. Answers are
 * cached for their TTL, clamped to DNS_TTL_MIN..DNS_TTL_MAX; when a
 * refresh fails the last good address is kept. Resolvers come from
 * management.dns, else management.gateway. */
#ifndef ODI_DNS_H
#define ODI_DNS_H

#include <poll.h>
#include <stddef.h>

#include "cfg.h"

#define DNS_NAME_MAX 253
#define DNS_MAX_NAMES 12
#define DNS_MAX_SERVERS 3
#define DNS_TTL_MIN 60
#define DNS_TTL_MAX 3600
#define DNS_TIMEOUT_MS 2000

/* dns_answer() results */
enum { DNS_OK = 0, DNS_NXDOMAIN = 1, DNS_NODATA = 2, DNS_FAIL = 3, DNS_BAD = -1 };

/* A query for name's A record into b: its length, or -1. */
int dns_query(unsigned char *b, size_t cap, unsigned id, const char *name);
/* Check an answer to that query and take the first A record of name
 * (following CNAMEs inside the answer). DNS_BAD: not an answer to it
 * (wrong ID, question or flags, or malformed): ignore it. */
int dns_answer(const unsigned char *p, size_t n, unsigned id, const char *name, unsigned long *addr,
	       unsigned *ttl);

struct dns_ent {
	char name[DNS_NAME_MAX + 1];
	unsigned long addr;   /* the last good address (host order) */
	int have;
	long long next_ms;    /* when to (re)query */
	long long used_ms;    /* last asked for */
	int fd;               /* the query in flight, or -1 */
	unsigned id;
	long long deadline_ms;
	int server, tries, fails;
	char err[48];
};

struct dnsc {
	struct dns_ent e[DNS_MAX_NAMES];
	unsigned long srv[DNS_MAX_SERVERS];
	unsigned short port[DNS_MAX_SERVERS];
	int nsrv;
};

void dns_init(struct dnsc *d);
/* Resolvers from the config. */
void dns_config(struct dnsc *d, const struct cfg *c);
/* The address of name (a host name or an IPv4 address): 0 and *addr
 * (perhaps the last good one while a refresh runs), 1 while the first
 * query is out, -1 if it failed (why in err, if not NULL). Starts a
 * query when one is due. */
int dns_get(struct dnsc *d, const char *name, unsigned long *addr, long long now, const char **err);
/* Query name again at the next dns_get (the last good address stays
 * until the answer), e.g. after a send to it failed. */
void dns_expire(struct dnsc *d, const char *name);
/* Time out queries (trying the next resolver). */
void dns_tick(struct dnsc *d, long long now);
/* The sockets to poll, and one readable. */
int dns_pollfds(const struct dnsc *d, struct pollfd *pf, int max);
void dns_input(struct dnsc *d, int fd, long long now);
void dns_close(struct dnsc *d);
/* resolv.conf (the resolvers on port 53) for the rest of the system. */
int dns_write_resolv(const struct dnsc *d);

/* For a command: resolve name once, waiting at most timeout_ms. 0 and
 * *addr, or -1 with err. */
int dns_resolve_once(const struct cfg *c, const char *name, int timeout_ms, unsigned long *addr,
		     char *err, size_t cap);

/* A non-blocking UDP socket on a random source port, connected to
 * addr:port (host order); -1 with errno. */
int udp_open(unsigned long addr, unsigned port);

/* "a.b.c.d" */
void fmt_ipv4(unsigned long a, char *buf, size_t cap);

#endif
