/* The daemon side of logging; see logd.h. */
#include "logd.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "clock.h"
#include "l2hint.h"
#include "util.h"

static struct logd *cur; /* the sink's */

static void stamp(struct logd *l, struct lrec *r, long long kts_ms)
{
	long long now = l->h->clock_now(l->h->ctx), m = mono_ms();

	r->tq = l->tq;
	if (kts_ms >= 0 && kts_ms <= m) { /* the kernel's own time of the line */
		r->mono_ms = (unsigned)kts_ms;
		r->real_us = now - (m - kts_ms) * 1000;
	} else {
		r->mono_ms = (unsigned)m;
		r->real_us = now;
	}
}

static FILE *echo_to;

static void sink(struct lrec *r)
{
	if (echo_to) { /* --foreground, --passes: what goes in, on stderr */
		fprintf(echo_to, "%s%s%s\n", r->msg, r->sd[0] ? " " : "", r->sd);
		fflush(echo_to);
	}
	if (!cur || !cur->ring.map)
		return;
	stamp(cur, r, -1);
	ring_put(&cur->ring, r);
	cur->lines++;
}

static int open_devlog(const char *path, FILE *err)
{
	struct sockaddr_un a;
	int fd;

	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof(a.sun_path)) {
		fprintf(err, "odi daemon: %s: path too long\n", path);
		return -1;
	}
	memcpy(a.sun_path, path, strlen(path) + 1);
	unlink(path);
	if ((fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) < 0 ||
	    bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		fprintf(err, "odi daemon: %s: %s; local syslog is not collected\n", path,
			strerror(errno));
		if (fd >= 0)
			close(fd);
		return -1;
	}
	chmod(path, 0666);
	return fd;
}

int logd_start(struct logd *l, const struct hw *h, const struct cfg *c, FILE *err)
{
	struct tstate t;
	const char *p;

	memset(l, 0, sizeof(*l));
	l->h = h;
	l->devlog = l->kmsg = l->omci = l->udp = -1;
	l->ring.fd = -1;
	tstate_load(&t);
	l->tq = t.st == TS_SYNCED ? LT_SYNCED : t.st == TS_RESTORED ? LT_RESTORED : 0;
	l->ring_kb = (unsigned)cfg_int(c, K("log.ring_kb"));
	cur = l;
	odi_log_sink = sink; /* also without a ring: the echo, and no loop through /dev/log */
	if (ring_open(&l->ring, odi_path(P_LOGRING), l->ring_kb * 1024, &l->fresh) < 0) {
		fprintf(err, "odi daemon: %s: %s; no log ring\n", odi_path(P_LOGRING),
			strerror(errno));
		l->ring.map = NULL;
		return -1;
	}
	l->devlog = open_devlog(sys_path(SP_DEVLOG), err);
	p = sys_path(SP_PROCKMSG);
	if ((l->kmsg = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC)) < 0 && errno != ENOENT)
		fprintf(err, "odi daemon: %s: %s; the kernel log is not collected\n", p,
			strerror(errno));
	p = odi_path(P_OMCIOUT);
	if ((mkfifo(p, 0600) < 0 && errno != EEXIST) ||
	    (l->omci = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC)) < 0)
		fprintf(err, "odi daemon: %s: %s; omci_app's output is not collected\n", p,
			strerror(errno));
	if ((l->udp = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) < 0)
		fprintf(err, "odi daemon: syslog socket: %s\n", strerror(errno));
	logd_config(l, c);
	return 0;
}

void logd_config(struct logd *l, const struct cfg *c)
{
	struct logd_target nt[LOGD_TARGETS];
	unsigned kb = (unsigned)cfg_int(c, K("log.ring_kb")), i, n;
	const char *hn = cfg_str(c, K("log.hostname"));
	int k, first = !l->nt && !l->host[0];

	if (kb != l->ring_kb && l->ring.map) {
		struct ring nr;
		int fresh;

		if (ring_open(&nr, odi_path(P_LOGRING), kb * 1024, &fresh) == 0) {
			ring_close(&l->ring);
			l->ring = nr;
			l->ring_kb = kb;
			for (k = 0; k < l->nt; k++)
				l->t[k].pos = ring_head(&l->ring);
			odi_log(LS_NOTICE, "log", NULL, "log ring is now %u KiB", kb);
		}
	}
	l->fmt = enum_index(en_log_format, cfg_str(c, K("log.format")));
	l->level = enum_index(en_log_level, cfg_str(c, K("log.level")));
	/* never the GPON serial: it would go to every collector */
	snprintf(l->host, sizeof(l->host), "%s", *hn ? hn : "odi");
	n = cfg_list_n(c, K("log.targets"));
	memset(nt, 0, sizeof(nt));
	for (i = 0; i < n && i < LOGD_TARGETS; i++) {
		struct logd_target *t = &nt[i];

		snprintf(t->spec, sizeof(t->spec), "%s", cfg_list_item(c, K("log.targets"), i));
		t->port = 514;
		if (parse_host_port(t->spec, t->host, sizeof(t->host), &t->port))
			t->host[0] = 0;
		/* a target this daemon already had keeps its place; at boot
		 * (the daemon's first config, a fresh ring) a target starts
		 * with what the ring holds, so the boot's lines reach it;
		 * otherwise with new lines only: after a restart the old ones
		 * went out before, and a target added by config apply would
		 * get the whole ring at once */
		t->pos = first && l->fresh ? ring_tail(&l->ring) : ring_head(&l->ring);
		for (k = 0; k < l->nt; k++)
			if (!strcmp(l->t[k].spec, t->spec))
				*t = l->t[k];
	}
	memcpy(l->t, nt, sizeof(nt));
	l->nt = (int)i;
}

int logd_pollfds(const struct logd *l, struct pollfd *pf, int max)
{
	const int fds[3] = { l->devlog, l->kmsg, l->omci };
	int k, n = 0;

	for (k = 0; k < 3 && n < max; k++)
		if (fds[k] >= 0) {
			pf[n].fd = fds[k];
			pf[n].events = POLLIN;
			pf[n++].revents = 0;
		}
	return n;
}

/* read_lines() callback: omci_line_in edits its line, so s is not const */
/* cppcheck-suppress constParameterCallback */
static void kmsg_line_in(struct logd *l, char *s)
{
	struct lrec r;
	long long kts;

	l2_kmsg(s);  /* the scan of the OLT's VLAN rules (l2hint.h) */
	eep_kmsg(s); /* /proc/lan_sds/eeprom's dump (l2hint.h) */
	log_parse_kmsg(s, &r, &kts);
	stamp(l, &r, kts);
	ring_put(&l->ring, &r);
	l->lines++;
}

static void omci_line_in(struct logd *l, char *s)
{
	struct lrec r;
	long long now = mono_ms();
	size_t n = strlen(s);

	while (n && (s[n - 1] == '\r' || s[n - 1] == ' '))
		s[--n] = 0;
	if (!n)
		return;
	if (!l->omci_pid_ms || now - l->omci_pid_ms > 5000) {
		l->omci_pid = l->h->find_pid(l->h->ctx, "omci_app");
		l->omci_pid_ms = now;
	}
	memset(&r, 0, sizeof(r));
	r.pri = LF_DAEMON << 3 | LS_INFO;
	strcpy(r.app, "omci_app");
	if (l->omci_pid > 0)
		snprintf(r.procid, sizeof(r.procid), "%d", l->omci_pid);
	snprintf(r.msg, sizeof(r.msg), "%s", s);
	stamp(l, &r, -1);
	ring_put(&l->ring, &r);
	l->lines++;
}

/* Read what fd has and hand each line to fn. -1 at end of file. */
static int read_lines(struct logd *l, int fd, char *buf, size_t *n, size_t cap,
		      void (*fn)(struct logd *, char *))
{
	int k;

	for (k = 0; k < 16; k++) {
		ssize_t r = read(fd, buf + *n, cap - 1 - *n);
		char *s, *nl;

		if (r < 0) {
			if (errno == EINTR)
				continue;
			return 0;
		}
		if (r == 0) {
			if (*n) {
				buf[*n] = 0;
				fn(l, buf);
				*n = 0;
			}
			return -1;
		}
		*n += (size_t)r;
		buf[*n] = 0;
		for (s = buf; (nl = memchr(s, '\n', (size_t)(buf + *n - s))); s = nl + 1) {
			*nl = 0;
			fn(l, s);
		}
		*n = (size_t)(buf + *n - s);
		memmove(buf, s, *n);
		if (*n == cap - 1) { /* a line too long: cut */
			buf[*n] = 0;
			fn(l, buf);
			*n = 0;
		}
	}
	return 0;
}

int logd_input(struct logd *l, int fd)
{
	if (!l->ring.map)
		return 0;
	if (fd == l->devlog) {
		char b[LOG_LINE_MAX];
		int k;

		for (k = 0; k < 32; k++) {
			struct lrec r;
			ssize_t n = recv(fd, b, sizeof(b), 0);

			if (n < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			log_parse_local(b, (size_t)n, &r);
			stamp(l, &r, -1);
			ring_put(&l->ring, &r);
			l->lines++;
		}
		return 1;
	}
	if (fd == l->kmsg) {
		if (read_lines(l, fd, l->kbuf, &l->kn, sizeof(l->kbuf), kmsg_line_in) < 0) {
			close(l->kmsg); /* /proc/kmsg never ends; a test's file does */
			l->kmsg = -1;
		}
		return 1;
	}
	if (fd == l->omci) {
		read_lines(l, fd, l->obuf, &l->on, sizeof(l->obuf), omci_line_in);
		return 1;
	}
	return 0;
}

void logd_forward(struct logd *l, struct dnsc *d, long long now)
{
	char line[LOG_LINE_MAX];
	struct lrec r;
	int k;

	if (l->udp < 0 || !l->ring.map)
		return;
	for (k = 0; k < l->nt; k++) {
		struct logd_target *t = &l->t[k];
		struct sockaddr_in to;
		const char *why = NULL;
		int sent = 0;

		if (!t->host[0] || dns_get(d, t->host, &t->addr, now, &why) != 0) {
			t->ok = 0;
			snprintf(t->err, sizeof(t->err), "%s",
				 !t->host[0] ? "bad target"
				 : why       ? why
					     : "resolving");
			continue;
		}
		memset(&to, 0, sizeof(to));
		to.sin_family = AF_INET;
		to.sin_addr.s_addr = htonl((uint32_t)t->addr);
		to.sin_port = htons((unsigned short)t->port);
		while (sent < LOGD_BURST) {
			uint32_t p = t->pos;
			size_t n;

			if (!ring_get(&l->ring, &p, &r, NULL))
				break;
			if ((r.pri & 7) > l->level) {
				t->pos = p;
				continue;
			}
			n = l->fmt == 1 ? log_fmt3164(&r, l->host, line, sizeof(line))
					: log_fmt5424(&r, l->host, line, sizeof(line));
			if (sendto(l->udp, line, n, MSG_DONTWAIT | MSG_NOSIGNAL,
				   (struct sockaddr *)&to, sizeof(to)) < 0) {
				t->ok = 0;
				snprintf(t->err, sizeof(t->err), "%s", strerror(errno));
				break; /* again later, from the same line */
			}
			t->pos = p;
			t->ok = 1;
			sent++;
		}
	}
}

void logd_stop(struct logd *l)
{
	int *fds[4] = { &l->devlog, &l->kmsg, &l->omci, &l->udp }, k;

	if (l->devlog >= 0)
		unlink(sys_path(SP_DEVLOG));
	for (k = 0; k < 4; k++)
		if (*fds[k] >= 0) {
			close(*fds[k]);
			*fds[k] = -1;
		}
	if (cur == l) {
		odi_log_sink = NULL;
		cur = NULL;
	}
	ring_close(&l->ring);
}

/* ---- the daemon's stdout ----
 * The stream's buffer is ours (sio), as with odi init's tee (boot.c):
 * MemorySanitizer cannot see glibc fill a buffer it malloc'd itself. */

static char sio[1024];
static char sbuf[LOG_MSG_MAX + 1];
static size_t sn;

static ssize_t swrite(void *c, const char *b, size_t n)
{
	size_t k;

	(void)c;
	for (k = 0; k < n; k++) {
		if (b[k] != '\n' && sn < sizeof(sbuf) - 1) {
			sbuf[sn++] = b[k];
			if (sn < sizeof(sbuf) - 1)
				continue;
		}
		sbuf[sn] = 0;
		odi_log(LS_INFO, NULL, NULL, "%s", sbuf);
		sn = 0;
	}
	return (ssize_t)n;
}

FILE *logd_stream(FILE *echo)
{
	cookie_io_functions_t io = { NULL, swrite, NULL, NULL };
	FILE *f;

	echo_to = echo;
	sn = 0;
	if ((f = fopencookie(NULL, "w", io)))
		setvbuf(f, sio, _IOLBF, sizeof(sio));
	return f;
}
