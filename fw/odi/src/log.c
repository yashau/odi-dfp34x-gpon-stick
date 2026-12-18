/* The log record, ring, formats and parsers; see log.h. */
#include "log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "util.h"

#define BARRIER() __asm__ __volatile__("" ::: "memory")

/* ---- the ring ---- */

#define RING_MAGIC 0x6f64694cu /* "odiL" */
#define REC_HDR 16

struct rhdr {
	uint32_t magic, size;
	volatile uint32_t head, tail;
	uint32_t pad[4];
};

#define HDR(r) ((struct rhdr *)(r)->map)
#define DATA(r) ((unsigned char *)(r)->map + sizeof(struct rhdr))

static int pow2_ok(uint32_t size)
{
	return size >= RING_MIN && size <= RING_MAX && !(size & (size - 1));
}

static void put32(unsigned char *b, uint32_t v)
{
	b[0] = (unsigned char)(v >> 24);
	b[1] = (unsigned char)(v >> 16);
	b[2] = (unsigned char)(v >> 8);
	b[3] = (unsigned char)v;
}

static uint32_t get32(const unsigned char *b)
{
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static void wr(struct ring *r, uint32_t pos, const unsigned char *src, size_t n)
{
	uint32_t o = pos & (r->size - 1);
	size_t first = n < r->size - o ? n : r->size - o;

	memcpy(DATA(r) + o, src, first);
	memcpy(DATA(r), src + first, n - first);
}

static void rd(const struct ring *r, uint32_t pos, unsigned char *dst, size_t n)
{
	uint32_t o = pos & (r->size - 1);
	size_t first = n < r->size - o ? n : r->size - o;

	memcpy(dst, DATA(r) + o, first);
	memcpy(dst + first, DATA(r), n - first);
}

static size_t putstr(unsigned char *b, size_t o, const char *s, size_t max)
{
	size_t n = strnlen(s, max);

	memcpy(b + o, s, n);
	b[o + n] = 0;
	return o + n + 1;
}

static size_t enc(const struct lrec *x, unsigned char *b)
{
	long long sec = x->real_us < 0 ? 0 : x->real_us / 1000000;
	size_t o;

	b[2] = (unsigned char)x->pri;
	b[3] = (unsigned char)x->tq;
	put32(b + 4, (uint32_t)sec);
	put32(b + 8, (uint32_t)(x->real_us < 0 ? 0 : x->real_us % 1000000));
	put32(b + 12, x->mono_ms);
	o = putstr(b, REC_HDR, x->app, LOG_APP_MAX);
	o = putstr(b, o, x->procid, LOG_PROCID_MAX);
	o = putstr(b, o, x->msgid, LOG_MSGID_MAX);
	o = putstr(b, o, x->sd, LOG_SD_MAX);
	o = putstr(b, o, x->msg, LOG_MSG_MAX);
	b[0] = (unsigned char)(o >> 8);
	b[1] = (unsigned char)o;
	return o;
}

static const unsigned char *getstr(const unsigned char *p, const unsigned char *end, char *dst,
				   size_t max)
{
	size_t n = 0;

	while (p < end && *p && n < max)
		dst[n++] = (char)*p++;
	dst[n] = 0;
	while (p < end && *p)
		p++;
	return p < end ? p + 1 : end;
}

static void dec(const unsigned char *b, size_t len, struct lrec *x)
{
	const unsigned char *p = b + REC_HDR, *end = b + len;

	x->pri = b[2];
	x->tq = b[3];
	x->real_us = (long long)get32(b + 4) * 1000000 + get32(b + 8);
	x->mono_ms = get32(b + 12);
	p = getstr(p, end, x->app, LOG_APP_MAX);
	p = getstr(p, end, x->procid, LOG_PROCID_MAX);
	p = getstr(p, end, x->msgid, LOG_MSGID_MAX);
	p = getstr(p, end, x->sd, LOG_SD_MAX);
	getstr(p, end, x->msg, LOG_MSG_MAX);
}

int ring_attach(struct ring *r, void *mem, uint32_t size, int init)
{
	if (!pow2_ok(size)) {
		errno = EINVAL;
		return -1;
	}
	r->map = mem;
	r->maplen = sizeof(struct rhdr) + size;
	r->size = size;
	r->fd = -1;
	if (init) {
		memset(mem, 0, sizeof(struct rhdr));
		HDR(r)->magic = RING_MAGIC;
		HDR(r)->size = size;
	}
	return 0;
}

uint32_t ring_head(const struct ring *r)
{
	return HDR(r)->head;
}

uint32_t ring_tail(const struct ring *r)
{
	return HDR(r)->tail;
}

/* pos is before end, positions counting mod 2^32 */
static int pos_before(uint32_t pos, uint32_t end)
{
	return ((pos - end) & 0x80000000u) != 0;
}

int ring_get_until(const struct ring *r, uint32_t *pos, uint32_t end, struct lrec *rec, int *lost)
{
	if (!pos_before(*pos, end))
		return 0;
	return ring_get(r, pos, rec, lost);
}

uint32_t ring_last(const struct ring *r, uint32_t end, long n)
{
	static struct lrec x;
	uint32_t pos = ring_tail(r);
	long total = 0;

	while (ring_get_until(r, &pos, end, &x, NULL))
		total++;
	pos = ring_tail(r);
	for (; total > n && ring_get_until(r, &pos, end, &x, NULL); total--)
		;
	return pos;
}

void ring_put(struct ring *r, const struct lrec *rec)
{
	unsigned char b[LOG_REC_MAX];
	struct rhdr *h = HDR(r);
	uint32_t n = (uint32_t)enc(rec, b), head = h->head, tail = h->tail;

	while (head - tail + n > r->size) {
		unsigned char l[2];
		uint32_t len;

		rd(r, tail, l, 2);
		len = (uint32_t)l[0] << 8 | l[1];
		if (len < REC_HDR || len > head - tail) {
			tail = head; /* damaged: start over */
			break;
		}
		tail += len;
	}
	h->tail = tail;
	BARRIER();
	wr(r, head, b, n);
	BARRIER();
	h->head = head + n;
}

int ring_get(const struct ring *r, uint32_t *pos, struct lrec *rec, int *lost)
{
	const struct rhdr *h = HDR(r);
	unsigned char b[LOG_REC_MAX];
	int tries;

	for (tries = 0; tries < 8; tries++) {
		uint32_t tail = h->tail, head, len;

		BARRIER();
		head = h->head;
		BARRIER();
		if (*pos - tail > head - tail) { /* behind the tail, or not written */
			*pos = tail;
			if (lost)
				*lost = 1;
		}
		if (*pos == head)
			return 0;
		rd(r, *pos, b, 2);
		len = (uint32_t)b[0] << 8 | b[1];
		if (len < REC_HDR || len > LOG_REC_MAX || len > head - *pos) {
			/* the writer (another process) moved the tail meanwhile */
			/* cppcheck-suppress knownConditionTrueFalse */
			if (h->tail != tail)
				continue;
			*pos = head; /* damaged: skip to the end */
			return 0;
		}
		rd(r, *pos, b, len);
		BARRIER();
		if (*pos - h->tail > head - h->tail)
			continue; /* overwritten while copying */
		memset(rec, 0, sizeof(*rec));
		dec(b, len, rec);
		*pos += len;
		return 1;
	}
	return 0;
}

static int map_fd(struct ring *r, int fd, int rw)
{
	struct stat st;
	void *m;

	if (fstat(fd, &st) < 0)
		return -1;
	if ((size_t)st.st_size < sizeof(struct rhdr) + RING_MIN ||
	    !pow2_ok((uint32_t)((size_t)st.st_size - sizeof(struct rhdr)))) {
		errno = EINVAL;
		return -1;
	}
	m = mmap(NULL, (size_t)st.st_size, rw ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd,
		 0);
	if (m == MAP_FAILED)
		return -1;
	r->map = m;
	r->maplen = (size_t)st.st_size;
	r->size = (uint32_t)(r->maplen - sizeof(struct rhdr));
	r->fd = fd;
	if (HDR(r)->magic != RING_MAGIC || HDR(r)->size != r->size ||
	    HDR(r)->head - HDR(r)->tail > r->size) {
		munmap(m, r->maplen);
		r->map = NULL;
		r->fd = -1; /* still the caller's to close */
		errno = EINVAL;
		return -1;
	}
	return 0;
}

void ring_close(struct ring *r)
{
	if (r->map && r->fd >= 0)
		munmap(r->map, r->maplen);
	if (r->fd >= 0)
		close(r->fd);
	r->map = NULL;
	r->fd = -1;
}

int ring_open_ro(struct ring *r, const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC), e;

	if (fd < 0)
		return -1;
	if (map_fd(r, fd, 0) < 0) {
		e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	return 0;
}

int ring_open(struct ring *r, const char *path, uint32_t size, int *fresh)
{
	struct ring old = { NULL, 0, 0, -1 };
	char tmp[160];
	int fd, e;

	if (!pow2_ok(size)) {
		errno = EINVAL;
		return -1;
	}
	if ((fd = open(path, O_RDWR | O_CLOEXEC)) >= 0) {
		if (map_fd(&old, fd, 1) == 0 && old.size == size) {
			*r = old;
			*fresh = 0;
			return 0;
		}
		if (!old.map)
			close(fd);
	}
	/* a new ring beside it, the old one's records copied in, renamed
	 * over it: `odi log -f` notices the new file */
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	unlink(tmp);
	if ((fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644)) < 0)
		goto fail;
	if (ftruncate(fd, (off_t)(sizeof(struct rhdr) + size)) < 0) {
		e = errno;
		close(fd);
		errno = e;
		goto fail;
	}
	r->map = mmap(NULL, sizeof(struct rhdr) + size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (r->map == MAP_FAILED) {
		e = errno;
		close(fd);
		errno = e;
		goto fail;
	}
	ring_attach(r, r->map, size, 1);
	r->fd = fd;
	if (old.map) {
		struct lrec x;
		uint32_t pos = ring_tail(&old);

		while (ring_get(&old, &pos, &x, NULL))
			ring_put(r, &x);
	}
	if (rename(tmp, path) < 0) {
		e = errno;
		ring_close(r);
		errno = e;
		goto fail;
	}
	*fresh = !old.map;
	ring_close(&old);
	return 0;
fail:
	e = errno;
	unlink(tmp);
	ring_close(&old);
	errno = e;
	return -1;
}

/* ---- formats ---- */

static const char *const fac_names[24] = { "kern",     "user",   "mail",   "daemon", "auth",
					   "syslog",   "lpr",    "news",   "uucp",   "cron",
					   "authpriv", "ftp",    "ntp",    "audit",  "alert",
					   "clock",    "local0", "local1", "local2", "local3",
					   "local4",   "local5", "local6", "local7" };
static const char *const sev_names[8] = { "emerg",   "alert",  "crit", "err",
					  "warning", "notice", "info", "debug" };

const char *log_facility_name(int f)
{
	return f >= 0 && f < 24 ? fac_names[f] : "?";
}

const char *log_severity_name(int s)
{
	return sev_names[s & 7];
}

struct ob {
	char *p;
	size_t cap, n;
};

static void put(struct ob *o, const char *s, size_t n)
{
	if (o->n + n >= o->cap)
		n = o->cap - 1 - o->n;
	memcpy(o->p + o->n, s, n);
	o->n += n;
	o->p[o->n] = 0;
}

static void puts_(struct ob *o, const char *s)
{
	put(o, s, strlen(s));
}

static void putf(struct ob *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void putf(struct ob *o, const char *fmt, ...)
{
	char t[96];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(t, sizeof(t), fmt, ap);
	va_end(ap);
	if (n > 0)
		put(o, t, (size_t)n < sizeof(t) ? (size_t)n : sizeof(t) - 1);
}

/* An RFC 5424 header field: PRINTUSASCII (33..126), max bytes, "-" if
 * empty. */
static void put_field(struct ob *o, const char *s, size_t max)
{
	char t[256];
	size_t n;

	for (n = 0; n < max && n < sizeof(t) && s[n]; n++) {
		t[n] = s[n];
		if ((unsigned char)s[n] <= 32 || (unsigned char)s[n] >= 127)
			t[n] = '_';
	}
	if (!n)
		t[n++] = '-';
	put(o, t, n);
}

/* Free text: control characters become spaces. */
static void put_text(struct ob *o, const char *s)
{
	char t[LOG_MSG_MAX + 1];
	size_t n;

	for (n = 0; n < LOG_MSG_MAX && s[n]; n++) {
		t[n] = s[n];
		if ((unsigned char)s[n] < 32 || s[n] == 127)
			t[n] = ' ';
	}
	if (n)
		put(o, t, n);
}

size_t log_fmt5424(const struct lrec *r, const char *host, char *out, size_t cap)
{
	struct ob o = { out, cap, 0 };
	char t[40];

	out[0] = 0;
	putf(&o, "<%d>1 ", r->pri);
	if (r->tq & LT_SYNCED) {
		fmt_time(r->real_us / 1000000, TF_ISO, t, sizeof(t));
		putf(&o, "%s.%06dZ ", t, (int)(r->real_us % 1000000));
	} else {
		puts_(&o, "- ");
	}
	put_field(&o, host, 255);
	puts_(&o, " ");
	put_field(&o, r->app, LOG_APP_MAX);
	puts_(&o, " ");
	put_field(&o, r->procid, LOG_PROCID_MAX);
	puts_(&o, " ");
	put_field(&o, r->msgid, LOG_MSGID_MAX);
	puts_(&o, " ");
	puts_(&o, r->sd);
	if (!(r->tq & LT_SYNCED))
		putf(&o, "[timeQuality tzKnown=\"1\" isSynced=\"0\"][meta sysUpTime=\"%u\"]",
		     r->mono_ms / 10);
	else if (!r->sd[0])
		puts_(&o, "-");
	if (r->msg[0]) {
		puts_(&o, " ");
		put_text(&o, r->msg);
	}
	return o.n;
}

static void put_tag(struct ob *o, const struct lrec *r)
{
	char t[33];
	size_t n;

	for (n = 0; n < 32 && r->app[n]; n++) {
		unsigned char c = (unsigned char)r->app[n];

		t[n] = r->app[n];
		if (c <= 32 || c >= 127 || c == ':' || c == '[')
			t[n] = '_';
	}
	t[n] = 0;
	puts_(o, n ? t : "odi");
	if (r->procid[0]) {
		puts_(o, "[");
		put_field(o, r->procid, LOG_PROCID_MAX);
		puts_(o, "]");
	}
	puts_(o, ": ");
}

size_t log_fmt3164(const struct lrec *r, const char *host, char *out, size_t cap)
{
	struct ob o = { out, cap, 0 };
	char t[24];

	out[0] = 0;
	fmt_time(r->real_us / 1000000, TF_BSD, t, sizeof(t));
	putf(&o, "<%d>%s ", r->pri, t);
	put_field(&o, host, 255);
	puts_(&o, " ");
	put_tag(&o, r);
	if (!(r->tq & LT_SYNCED))
		putf(&o, "[%u.%03u] ", r->mono_ms / 1000, r->mono_ms % 1000);
	put_text(&o, r->msg);
	if (r->sd[0]) {
		puts_(&o, " ");
		puts_(&o, r->sd);
	}
	return o.n;
}

size_t log_fmt_local(const struct lrec *r, char *out, size_t cap)
{
	struct ob o = { out, cap, 0 };
	char t[24];

	out[0] = 0;
	if (r->tq & (LT_SYNCED | LT_RESTORED)) {
		fmt_time(r->real_us / 1000000, TF_DATE, t, sizeof(t));
		putf(&o, "%s%s ", r->tq & LT_SYNCED ? "" : "~", t);
	}
	if (!(r->tq & LT_SYNCED))
		putf(&o, "[%5u.%03u] ", r->mono_ms / 1000, r->mono_ms % 1000);
	putf(&o, "%s.%s ", log_facility_name(r->pri >> 3), log_severity_name(r->pri & 7));
	put_tag(&o, r);
	if (r->sd[0]) {
		puts_(&o, r->sd);
		puts_(&o, " ");
	}
	put_text(&o, r->msg);
	return o.n;
}

/* ---- parsers ---- */

static void cpy(char *dst, size_t max, const char *s, size_t n)
{
	if (n > max)
		n = max;
	memcpy(dst, s, n);
	dst[n] = 0;
}

/* "<N>" at s: N (0..191) and the length, or -1. */
static int pri_of(const char *s, size_t *len)
{
	int v = 0, d = 0;

	if (*s != '<')
		return -1;
	for (s++; *s >= '0' && *s <= '9' && d < 3; s++, d++)
		v = v * 10 + (*s - '0');
	if (!d || *s != '>' || v > 191)
		return -1;
	*len = (size_t)d + 2;
	return v;
}

void log_parse_kmsg(const char *s, struct lrec *r, long long *kts_ms)
{
	size_t n;
	int v = pri_of(s, &n), fac = LF_KERN;

	memset(r, 0, sizeof(*r));
	*kts_ms = -1;
	if (v >= 0) {
		fac = v >> 3;
		s += n;
	} else {
		v = LS_WARNING; /* the kernel's default_message_loglevel */
	}
	if (*s == '[') {
		const char *p = s + 1;
		long long sec = 0, frac = 0;
		int d = 0, fd = 0;

		while (*p == ' ')
			p++;
		for (; *p >= '0' && *p <= '9' && d < 12; p++, d++)
			sec = sec * 10 + (*p - '0');
		if (*p == '.')
			for (p++; *p >= '0' && *p <= '9' && fd < 9; p++, fd++)
				if (fd < 3)
					frac = frac * 10 + (*p - '0');
		if (d && *p == ']') {
			for (; fd < 3; fd++)
				frac *= 10;
			*kts_ms = sec * 1000 + frac;
			s = p + 1;
			if (*s == ' ')
				s++;
		}
	}
	if (!strncmp(s, "odi", 3) && (s[3] == ' ' || s[3] == ':')) {
		strcpy(r->app, "odi");
		if (fac == LF_KERN)
			fac = LF_DAEMON;
	} else if (fac == LF_KERN) {
		strcpy(r->app, "kernel");
	}
	r->pri = fac << 3 | (v & 7);
	cpy(r->msg, LOG_MSG_MAX, s, strlen(s));
}

/* A space-separated RFC 5424 header field into dst ("-" is empty). */
static const char *field(const char *p, char *dst, size_t max)
{
	const char *e = strchr(p, ' ');

	if (!e)
		return NULL;
	if (dst)
		cpy(dst, max, p, e - p == 1 && *p == '-' ? 0 : (size_t)(e - p));
	return e + 1;
}

/* STRUCTURED-DATA at p: its end, or NULL if it is not well formed. */
static const char *sd_end(const char *p)
{
	if (*p == '-')
		return p + 1;
	if (*p != '[')
		return NULL;
	while (*p == '[') {
		for (p++; *p && *p != ']';) {
			if (*p == '"') {
				for (p++; *p && *p != '"'; p++)
					if (*p == '\\' && p[1])
						p++;
				if (!*p)
					return NULL;
			}
			p++;
		}
		if (*p != ']')
			return NULL;
		p++;
	}
	return p;
}

static int parse5424(const char *p, struct lrec *r)
{
	const char *e;

	if (!(p = field(p, NULL, 0)) || !(p = field(p, NULL, 0)) || /* TIMESTAMP, HOSTNAME */
	    !(p = field(p, r->app, LOG_APP_MAX)) || !(p = field(p, r->procid, LOG_PROCID_MAX)) ||
	    !(p = field(p, r->msgid, LOG_MSGID_MAX)) || !(e = sd_end(p)) || (*e && *e != ' '))
		return -1;
	if (*p == '[')
		cpy(r->sd, (size_t)(e - p) <= LOG_SD_MAX ? LOG_SD_MAX : 0, p, (size_t)(e - p));
	if (*e == ' ')
		e++;
	if (!strncmp(e, "\xef\xbb\xbf", 3))
		e += 3;
	cpy(r->msg, LOG_MSG_MAX, e, strlen(e));
	return 0;
}

static int is_3164_ts(const char *p)
{
	return strlen(p) >= 16 && p[3] == ' ' && p[6] == ' ' && p[9] == ':' && p[12] == ':' &&
	       p[15] == ' ';
}

void log_parse_local(const char *buf, size_t n, struct lrec *r)
{
	char t[LOG_LINE_MAX];
	const char *p = t, *q;
	size_t len;
	int v;

	memset(r, 0, sizeof(*r));
	if (n >= sizeof(t))
		n = sizeof(t) - 1;
	memcpy(t, buf, n);
	t[n] = 0;
	n = strlen(t);
	while (n && (t[n - 1] == '\n' || t[n - 1] == '\r'))
		t[--n] = 0;
	r->pri = LF_USER << 3 | LS_NOTICE;
	if ((v = pri_of(p, &len)) >= 0) {
		r->pri = v;
		p += len;
	}
	if (p[0] == '1' && p[1] == ' ') {
		if (parse5424(p + 2, r) == 0)
			return;
		r->app[0] = r->procid[0] = r->msgid[0] = r->sd[0] = 0;
	}
	if (is_3164_ts(p))
		p += 16;
	for (q = p; *q && *q != ':' && *q != '[' && *q != ' ' && q - p < LOG_APP_MAX; q++)
		;
	if (q > p && (*q == ':' || *q == '[')) {
		const char *tag = p, *tagend = q, *pid = NULL, *pidend = NULL;

		if (*q == '[') {
			pid = q + 1;
			for (pidend = pid;
			     *pidend && *pidend != ']' && pidend - pid < LOG_PROCID_MAX;)
				pidend++;
			q = *pidend == ']' ? pidend + 1 : pidend;
		}
		if (*q == ':' && (!pid || *pidend == ']')) {
			cpy(r->app, LOG_APP_MAX, tag, (size_t)(tagend - tag));
			if (pid)
				cpy(r->procid, LOG_PROCID_MAX, pid, (size_t)(pidend - pid));
			p = q + 1;
			if (*p == ' ')
				p++;
		}
	}
	cpy(r->msg, LOG_MSG_MAX, p, strlen(p));
}

void log_sd(char *sd, size_t cap, const char *id, ...)
{
	size_t n0 = strlen(sd);
	struct ob o = { sd, cap, n0 };
	const char *k, *v;
	va_list ap;

	puts_(&o, "[");
	puts_(&o, id);
	puts_(&o, "@" LOG_SD_PEN);
	va_start(ap, id);
	while ((k = va_arg(ap, const char *)) && (v = va_arg(ap, const char *))) {
		puts_(&o, " ");
		puts_(&o, k);
		puts_(&o, "=\"");
		for (; *v; v++) {
			if (*v == '"' || *v == '\\' || *v == ']')
				put(&o, "\\", 1);
			put(&o, v, 1);
		}
		puts_(&o, "\"");
	}
	va_end(ap);
	puts_(&o, "]");
	if (o.n >= cap - 1) /* did not fit: leave sd as it was */
		sd[n0] = 0;
}

/* ---- odi's own events ---- */

void (*odi_log_sink)(struct lrec *r);

void odi_log(int sev, const char *msgid, const char *sd, const char *fmt, ...)
{
	struct lrec r;
	struct sockaddr_un a;
	char line[LOG_LINE_MAX];
	va_list ap;
	int fd, n;

	memset(&r, 0, sizeof(r));
	r.pri = LF_DAEMON << 3 | (sev & 7);
	memcpy(r.app, "odi", 4);
	snprintf(r.procid, sizeof(r.procid), "%d", (int)getpid());
	cpy(r.msgid, LOG_MSGID_MAX, msgid ? msgid : "", msgid ? strlen(msgid) : 0);
	if (sd && strlen(sd) <= LOG_SD_MAX && sd_end(sd) && !*sd_end(sd))
		memcpy(r.sd, sd, strlen(sd) + 1);
	va_start(ap, fmt);
	vsnprintf(r.msg, sizeof(r.msg), fmt, ap);
	va_end(ap);
	if (odi_log_sink) {
		odi_log_sink(&r);
		return;
	}
	/* to odi daemon, which stamps it on arrival */
	n = snprintf(line, sizeof(line), "<%d>1 - - odi %s %s %s %s", r.pri, r.procid,
		     r.msgid[0] ? r.msgid : "-", r.sd[0] ? r.sd : "-", r.msg);
	if (n >= (int)sizeof(line))
		n = (int)sizeof(line) - 1;
	memset(&a, 0, sizeof(a));
	a.sun_family = AF_UNIX;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", sys_path(SP_DEVLOG));
	if ((fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0)) < 0)
		return;
	if (sendto(fd, line, (size_t)n, MSG_DONTWAIT | MSG_NOSIGNAL, (struct sockaddr *)&a,
		   sizeof(a)) < 0) {
		/* no daemon: best effort */
	}
	close(fd);
}
