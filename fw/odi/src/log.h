/* Logging: odi daemon owns /dev/log and /proc/kmsg (there is no syslogd
 * or klogd) and keeps every line in a fixed ring in RAM, a file in
 * /var/run/odi that it maps shared. `odi log` maps the same file
 * read-only: no socket to serve, a slow reader can't stall the daemon,
 * the ring outlives a daemon restart, and nothing reaches flash.
 *
 * This file: the record, the ring, the RFC 5424 / RFC 3164 / local
 * formats and the parsers for kernel and local syslog lines. All pure,
 * no I/O except mapping the ring. logd.c is the daemon side. */
#ifndef ODI_LOG_H
#define ODI_LOG_H

#include <stddef.h>
#include <stdint.h>

/* Facilities (RFC 5424 6.2.1) and severities (0 emerg .. 7 debug). */
enum { LF_KERN = 0, LF_USER = 1, LF_DAEMON = 3, LF_SYSLOG = 5 };
enum { LS_EMERG, LS_ALERT, LS_CRIT, LS_ERR, LS_WARNING, LS_NOTICE, LS_INFO, LS_DEBUG };

/* Time quality of a record: the wall clock was synced by NTP, or set
 * from the fake-hwclock file (an estimate); neither: 1970 plus uptime. */
#define LT_SYNCED 1
#define LT_RESTORED 2

#define LOG_APP_MAX 48
#define LOG_PROCID_MAX 16
#define LOG_MSGID_MAX 32
#define LOG_SD_MAX 256
#define LOG_MSG_MAX 480
#define LOG_REC_MAX 1024 /* encoded, in the ring */
#define LOG_LINE_MAX 1024 /* one formatted line or datagram */

struct lrec {
	int pri;            /* facility * 8 + severity */
	int tq;             /* LT_* */
	long long real_us;  /* wall clock, microseconds since the epoch */
	unsigned mono_ms;   /* monotonic clock (uptime), milliseconds */
	char app[LOG_APP_MAX + 1];
	char procid[LOG_PROCID_MAX + 1];
	char msgid[LOG_MSGID_MAX + 1];
	char sd[LOG_SD_MAX + 1]; /* RFC 5424 STRUCTURED-DATA, "" for none */
	char msg[LOG_MSG_MAX + 1];
};

/* ---- the ring ----
 * A header, then size bytes of records. head and tail count bytes ever
 * written (mod 2^32; size is a power of two, so pos & (size - 1) is the
 * offset). The writer drops whole records from the tail before it
 * overwrites them and publishes head last; a reader copies a record,
 * then checks the tail has not passed it. One writer: the stick has one
 * CPU, so compiler barriers are enough. */
struct ring {
	void *map; /* header + data */
	size_t maplen;
	uint32_t size;
	int fd;
};

#define RING_MIN 2048 /* two of the largest records */
#define RING_MAX 65536

/* Use mem (sizeof header + size bytes) as a ring; init: empty it. */
int ring_attach(struct ring *r, void *mem, uint32_t size, int init);
/* The daemon's ring file: created, or kept if it is a ring of this size
 * (*fresh = 0), or re-made at the new size keeping the newest records.
 * 0 or -1 (errno). */
int ring_open(struct ring *r, const char *path, uint32_t size, int *fresh);
/* `odi log`: map an existing ring read-only. 0 or -1 (errno). */
int ring_open_ro(struct ring *r, const char *path);
void ring_close(struct ring *r);
void ring_put(struct ring *r, const struct lrec *rec);
/* The record at *pos into rec, *pos moved past it: 1. *pos is moved up
 * to the tail first if the record was overwritten (*lost set to 1 if
 * lost is non-NULL). 0 when *pos is the head. */
int ring_get(const struct ring *r, uint32_t *pos, struct lrec *rec, int *lost);
uint32_t ring_head(const struct ring *r);
uint32_t ring_tail(const struct ring *r);
/* ring_get, but 0 once *pos has reached end, a ring_head() taken
 * earlier: what a reader prints of a ring the writer keeps adding to. */
int ring_get_until(const struct ring *r, uint32_t *pos, uint32_t end, struct lrec *rec, int *lost);
/* Where the last n records before end start (the tail if there are
 * fewer): `odi log -n`. */
uint32_t ring_last(const struct ring *r, uint32_t end, long n);

/* ---- formats ----
 * Each writes one line without a newline (at most LOG_LINE_MAX - 1
 * bytes, cut if longer) and returns its length. */
/* <PRI>1 TIMESTAMP HOSTNAME APP-NAME PROCID MSGID SD MSG. Before the
 * first sync TIMESTAMP is the nil "-" and SD carries
 * [timeQuality tzKnown="1" isSynced="0"][meta sysUpTime="..."]. */
size_t log_fmt5424(const struct lrec *r, const char *host, char *out, size_t cap);
/* <PRI>Mmm dd hh:mm:ss HOSTNAME TAG[PID]: MSG, the uptime in front of
 * MSG before the first sync, SD after it. */
size_t log_fmt3164(const struct lrec *r, const char *host, char *out, size_t cap);
/* `odi log`: time, facility.severity, app[procid]: msgid sd msg */
size_t log_fmt_local(const struct lrec *r, char *out, size_t cap);

const char *log_facility_name(int f);
const char *log_severity_name(int s);

/* ---- parsers ---- */
/* One /proc/kmsg line (no newline): "<N>[ secs.usecs] text". Severity
 * from the printk level, facility kern; lines odi wrote itself ("odi
 * ...") become app-name odi, facility daemon. *kts_ms: the printk
 * timestamp, or -1 if the line has none. */
void log_parse_kmsg(const char *s, struct lrec *r, long long *kts_ms);
/* One /dev/log datagram: RFC 5424, or what syslog(3) sends
 * ("<PRI>Mmm dd hh:mm:ss TAG[PID]: MSG"), or bare text (user.notice). */
void log_parse_local(const char *buf, size_t n, struct lrec *r);

/* odi's own SD-IDs are name@LOG_SD_PEN (RFC 5424 6.3.2: an SD-ID without
 * an "@" is reserved for IANA, like timeQuality and meta); the number is
 * odi's enterprise number, ODI_PEN (snmp_mib.h; a unit test checks they
 * agree). */
#define LOG_SD_PEN "1187710599"
/* log_sd()'s last argument: a typed null pointer, which a variadic
 * function can read as const char *, unlike a bare NULL. */
#define LOG_SD_END ((const char *)0)

/* Append [id@LOG_SD_PEN name="value" ...] to sd (cap bytes), the values
 * escaped as RFC 5424 wants; the arguments are name, value pairs ending in
 * NULL. */
void log_sd(char *sd, size_t cap, const char *id, ...);

/* ---- odi's own events ----
 * In odi daemon odi_log_sink stamps and stores the record; in any other
 * odi process it is NULL and the line goes to /dev/log as RFC 5424
 * (sys_path(SP_DEVLOG)), best effort. app-name odi, facility
 * daemon. sd: STRUCTURED-DATA or NULL. */
extern void (*odi_log_sink)(struct lrec *r);
void odi_log(int sev, const char *msgid, const char *sd, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

#endif
