/* Non-blocking A-record client; see dns.h. */
#include "dns.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "util.h"

void fmt_ipv4(unsigned long a, char *buf, size_t cap)
{
	snprintf(buf, cap, "%lu.%lu.%lu.%lu", (a >> 24) & 255, (a >> 16) & 255, (a >> 8) & 255,
		 a & 255);
}

int udp_open(unsigned long addr, unsigned port)
{
	struct sockaddr_in sa;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), k;

	if (fd < 0)
		return -1;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	for (k = 0; k < 8; k++) { /* a random source port of our own */
		unsigned short r;

		rand_bytes(&r, sizeof(r));
		sa.sin_port = htons((unsigned short)(1024 + r % (65536 - 1024)));
		if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0)
			break;
	}
	if (k == 8) { /* the kernel's choice, then */
		sa.sin_port = 0;
		if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
			goto fail;
	}
	sa.sin_addr.s_addr = htonl((uint32_t)addr);
	sa.sin_port = htons((unsigned short)port);
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0)
		goto fail;
	return fd;
fail:
	k = errno;
	close(fd);
	errno = k;
	return -1;
}

/* ---- the wire format ---- */

static int lower(int c)
{
	return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

int dns_query(unsigned char *b, size_t cap, unsigned id, const char *name)
{
	size_t o = 12, n = strlen(name);
	const char *p = name;

	if (n == 0 || n > DNS_NAME_MAX || 12 + n + 2 + 4 > cap)
		return -1;
	memset(b, 0, 12);
	b[0] = (unsigned char)(id >> 8);
	b[1] = (unsigned char)id;
	b[2] = 0x01; /* RD */
	b[5] = 1;    /* QDCOUNT */
	while (*p) {
		const char *dot = strchr(p, '.');
		size_t l = dot ? (size_t)(dot - p) : strlen(p);

		if (l == 0 || l > 63)
			return -1;
		b[o++] = (unsigned char)l;
		memcpy(b + o, p, l);
		o += l;
		p += l;
		if (*p == '.') {
			p++;
			if (!*p)
				break; /* a trailing dot */
		}
	}
	b[o++] = 0;
	b[o++] = 0;
	b[o++] = 1; /* QTYPE A */
	b[o++] = 0;
	b[o++] = 1; /* QCLASS IN */
	return (int)o;
}

/* The name at off, lower case, dotted, into out; *next: the offset just
 * past it where it starts. 0, or -1 if malformed. */
static int name_at(const unsigned char *p, size_t n, size_t off, char *out, size_t cap, size_t *next)
{
	size_t o = 0;
	int jumps = 0, jumped = 0;

	for (;;) {
		unsigned l;

		if (off >= n)
			return -1;
		l = p[off];
		if ((l & 0xc0) == 0xc0) {
			if (off + 1 >= n || ++jumps > 16)
				return -1;
			if (!jumped)
				*next = off + 2;
			jumped = 1;
			off = (l & 0x3f) << 8 | p[off + 1];
			continue;
		}
		if (l & 0xc0)
			return -1;
		if (l == 0) {
			if (!jumped)
				*next = off + 1;
			if (o == 0 && cap)
				out[0] = 0;
			return 0;
		}
		if (off + 1 + l > n || o + l + 2 > cap)
			return -1;
		if (o)
			out[o++] = '.';
		for (off++; l; l--, off++)
			out[o++] = (char)lower(p[off]);
		out[o] = 0;
	}
}

static int same_name(const char *a, const char *b)
{
	size_t na = strlen(a), nb = strlen(b);

	if (nb && b[nb - 1] == '.')
		nb--;
	if (na != nb)
		return 0;
	for (; na; na--, a++, b++)
		if (lower((unsigned char)*a) != lower((unsigned char)*b))
			return 0;
	return 1;
}

static unsigned get16(const unsigned char *p)
{
	return (unsigned)p[0] << 8 | p[1];
}

int dns_answer(const unsigned char *p, size_t n, unsigned id, const char *name, unsigned long *addr,
	       unsigned *ttl)
{
	char cur[DNS_NAME_MAX + 2], owner[DNS_NAME_MAX + 2];
	size_t off, next;
	unsigned an, k, minttl = 0xffffffffu;

	if (n < 12 || get16(p) != (id & 0xffff) || !(p[2] & 0x80) || (p[2] & 0x78))
		return DNS_BAD; /* not a reply, or not a standard query */
	if (get16(p + 4) != 1)
		return DNS_BAD;
	if (name_at(p, n, 12, owner, sizeof(owner), &next) || !same_name(owner, name) ||
	    next + 4 > n || get16(p + next) != 1 || get16(p + next + 2) != 1)
		return DNS_BAD; /* the question is not ours */
	if (p[2] & 0x02)
		return DNS_FAIL; /* truncated: an A answer always fits */
	if ((p[3] & 0x0f) == 3)
		return DNS_NXDOMAIN;
	if (p[3] & 0x0f)
		return DNS_FAIL;
	snprintf(cur, sizeof(cur), "%s", owner);
	an = get16(p + 6);
	off = next + 4;
	for (k = 0; k < an && k < 32; k++) {
		unsigned type, cls, rdlen;
		unsigned long t;

		if (name_at(p, n, off, owner, sizeof(owner), &next) || next + 10 > n)
			return DNS_BAD;
		type = get16(p + next);
		cls = get16(p + next + 2);
		t = (unsigned long)get16(p + next + 4) << 16 | get16(p + next + 6);
		rdlen = get16(p + next + 8);
		off = next + 10;
		if (off + rdlen > n)
			return DNS_BAD;
		if (cls == 1 && same_name(owner, cur)) {
			if (t > 0x7fffffffUL)
				t = 0; /* RFC 2181 8 */
			if (type == 5) { /* CNAME */
				if (name_at(p, n, off, cur, sizeof(cur), &next))
					return DNS_BAD;
				minttl = t < minttl ? (unsigned)t : minttl;
			} else if (type == 1 && rdlen == 4) {
				*addr = (unsigned long)p[off] << 24 |
					(unsigned long)p[off + 1] << 16 |
					(unsigned long)p[off + 2] << 8 | p[off + 3];
				*ttl = t < minttl ? (unsigned)t : minttl;
				return DNS_OK;
			}
		}
		off += rdlen;
	}
	return DNS_NODATA;
}

/* ---- the client ---- */

void dns_init(struct dnsc *d)
{
	int k;

	memset(d, 0, sizeof(*d));
	for (k = 0; k < DNS_MAX_NAMES; k++)
		d->e[k].fd = -1;
}

void dns_config(struct dnsc *d, const struct cfg *c)
{
	unsigned i, n = cfg_list_n(c, K("management.dns"));
	unsigned long a;

	d->nsrv = 0;
	for (i = 0; i < n && d->nsrv < DNS_MAX_SERVERS; i++) {
		char h[64];
		unsigned port = 53;

		if (parse_host_port(cfg_list_item(c, K("management.dns"), i), h, sizeof(h), &port) ||
		    parse_ipv4(h, &a))
			continue;
		d->srv[d->nsrv] = a;
		d->port[d->nsrv++] = (unsigned short)port;
	}
	if (!d->nsrv && !parse_ipv4(cfg_str(c, K("management.gateway")), &a)) {
		d->srv[0] = a;
		d->port[0] = 53;
		d->nsrv = 1;
	}
}

static void stop_query(struct dns_ent *e)
{
	if (e->fd >= 0)
		close(e->fd);
	e->fd = -1;
}

static void send_query(const struct dnsc *d, struct dns_ent *e, long long now)
{
	unsigned char b[300];
	unsigned short id;
	int n;

	stop_query(e);
	rand_bytes(&id, sizeof(id));
	e->id = id;
	e->deadline_ms = now + DNS_TIMEOUT_MS;
	if ((n = dns_query(b, sizeof(b), e->id, e->name)) < 0)
		return;
	if ((e->fd = udp_open(d->srv[e->server], d->port[e->server])) < 0)
		return; /* times out: the next resolver */
	if (send(e->fd, b, (size_t)n, MSG_NOSIGNAL) < 0)
		stop_query(e);
}

/* A failed attempt: the next resolver (unless the name does not exist:
 * every resolver would say so), or give up for a while. */
static void attempt_failed(const struct dnsc *d, struct dns_ent *e, long long now, const char *why,
			   int final)
{
	stop_query(e);
	snprintf(e->err, sizeof(e->err), "%s", why);
	if (!final && ++e->tries < 2 * d->nsrv) {
		e->server = (e->server + 1) % d->nsrv;
		send_query(d, e, now);
		return;
	}
	e->tries = 0;
	e->fails++;
	/* 10 s, 20 s, ... up to 5 minutes */
	e->next_ms = now + 1000LL * (e->fails > 5 ? 300 : 10 << (e->fails - 1));
}

static void start(const struct dnsc *d, struct dns_ent *e, long long now)
{
	if (!d->nsrv) {
		snprintf(e->err, sizeof(e->err), "no DNS resolver (management.dns, gateway)");
		e->fails++;
		e->next_ms = now + 10000;
		return;
	}
	e->tries = 0;
	e->server %= d->nsrv;
	send_query(d, e, now);
}

int dns_get(struct dnsc *d, const char *name, unsigned long *addr, long long now, const char **err)
{
	struct dns_ent *e = NULL, *spare = NULL;
	char m[8];
	int k;

	if (!parse_ipv4(name, addr))
		return 0;
	if (chk_hostname(name, m, sizeof(m))) {
		if (err)
			*err = "not a host name";
		return -1;
	}
	for (k = 0; k < DNS_MAX_NAMES && !e; k++) {
		struct dns_ent *x = &d->e[k];

		if (x->name[0] && same_name(x->name, name))
			e = x;
		else if ((!x->name[0] && !spare) ||
			 (x->name[0] && !x->deadline_ms && now - x->used_ms > 600000 &&
			  (!spare || (spare->name[0] && x->used_ms < spare->used_ms))))
			spare = x; /* a free slot, or one unused for 10 minutes */
	}
	if (!e) {
		if (!spare) {
			if (err)
				*err = "too many host names";
			return -1;
		}
		e = spare;
		stop_query(e);
		memset(e, 0, sizeof(*e));
		e->fd = -1;
		snprintf(e->name, sizeof(e->name), "%s", name);
	}
	e->used_ms = now;
	if (!e->deadline_ms && now >= e->next_ms)
		start(d, e, now);
	if (err)
		*err = e->err[0] ? e->err : "resolving";
	if (e->have) {
		*addr = e->addr;
		return 0;
	}
	return e->fails ? -1 : 1;
}

void dns_tick(struct dnsc *d, long long now)
{
	int k;

	for (k = 0; k < DNS_MAX_NAMES; k++) {
		struct dns_ent *e = &d->e[k];

		if (e->deadline_ms && now >= e->deadline_ms) {
			e->deadline_ms = 0;
			attempt_failed(d, e, now, "no answer", 0);
		}
	}
}

int dns_pollfds(const struct dnsc *d, struct pollfd *pf, int max)
{
	int k, n = 0;

	for (k = 0; k < DNS_MAX_NAMES && n < max; k++)
		if (d->e[k].fd >= 0) {
			pf[n].fd = d->e[k].fd;
			pf[n].events = POLLIN;
			pf[n++].revents = 0;
		}
	return n;
}

void dns_input(struct dnsc *d, int fd, long long now)
{
	unsigned char b[1500];
	unsigned long a;
	unsigned ttl;
	ssize_t n;
	int k, r;

	if (fd < 0)
		return;
	for (k = 0; k < DNS_MAX_NAMES; k++) {
		struct dns_ent *e = &d->e[k];

		if (e->fd != fd)
			continue;
		while ((n = recv(fd, b, sizeof(b), 0)) >= 0 || errno == EINTR) {
			if (n < 0)
				continue;
			r = dns_answer(b, (size_t)n, e->id, e->name, &a, &ttl);
			if (r == DNS_BAD)
				continue; /* not ours: keep waiting */
			e->deadline_ms = 0;
			if (r != DNS_OK) {
				attempt_failed(d, e, now,
					       r == DNS_NXDOMAIN ? "no such name"
					       : r == DNS_NODATA ? "no IPv4 address"
								 : "the resolver failed",
					       r == DNS_NXDOMAIN || r == DNS_NODATA);
				return;
			}
			stop_query(e);
			ttl = ttl < DNS_TTL_MIN   ? DNS_TTL_MIN
			      : ttl > DNS_TTL_MAX ? DNS_TTL_MAX
						  : ttl;
			e->addr = a;
			e->have = 1;
			e->fails = e->tries = 0;
			e->err[0] = 0;
			e->next_ms = now + 1000LL * ttl;
			return;
		}
		if (errno != EAGAIN) { /* EWOULDBLOCK is EAGAIN; e.g. ICMP refused */
			e->deadline_ms = 0;
			attempt_failed(d, e, now, strerror(errno), 0);
		}
		return;
	}
}

void dns_close(struct dnsc *d)
{
	int k;

	for (k = 0; k < DNS_MAX_NAMES; k++)
		stop_query(&d->e[k]);
}

int dns_write_resolv(const struct dnsc *d)
{
	char b[160], a[16];
	size_t o = 0;
	int k;

	b[0] = 0;
	for (k = 0; k < d->nsrv; k++)
		if (d->port[k] == 53) {
			fmt_ipv4(d->srv[k], a, sizeof(a));
			o += (size_t)snprintf(b + o, sizeof(b) - o, "nameserver %s\n", a);
		}
	return atomic_write(odi_path(P_RESOLV), b, o) < 0 ? -1 : 0;
}

int dns_resolve_once(const struct cfg *c, const char *name, int timeout_ms, unsigned long *addr,
		     char *err, size_t cap)
{
	static struct dnsc d;
	long long end = mono_ms() + timeout_ms, now;
	const char *why = NULL;
	int r;

	dns_init(&d);
	dns_config(&d, c);
	while ((r = dns_get(&d, name, addr, now = mono_ms(), &why)) == 1 && now < end) {
		struct pollfd pf[1];
		int n = dns_pollfds(&d, pf, 1);
		long long wait = end - now < 200 ? end - now : 200;

		if (n && poll(pf, (nfds_t)n, (int)wait) > 0)
			dns_input(&d, pf[0].fd, mono_ms());
		else if (!n)
			poll(NULL, 0, (int)wait);
		dns_tick(&d, mono_ms());
	}
	dns_close(&d);
	if (r == 0)
		return 0;
	snprintf(err, cap, "%s: %s", name, r == 1 ? "no answer in time" : why);
	return -1;
}

void dns_expire(struct dnsc *d, const char *name)
{
	int k;

	for (k = 0; k < DNS_MAX_NAMES; k++)
		if (d->e[k].name[0] && same_name(d->e[k].name, name))
			d->e[k].next_ms = 0;
}
