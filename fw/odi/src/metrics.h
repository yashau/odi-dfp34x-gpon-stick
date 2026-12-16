/* Prometheus /metrics inside `odi daemon`: plain HTTP, GET /metrics
 * only, one connection at a time, non-blocking, answered from the same
 * snapshot as SNMP (events.h). Off by default ([metrics] in odi.toml).
 *
 * http_parse() and metrics_render() are pure functions over buffers
 * (host tests, fuzzing); the rest is the socket, driven by
 * agent_wait()'s poll. */
#ifndef ODI_METRICS_H
#define ODI_METRICS_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <poll.h>

#include "events.h"

/* The whole request (line and headers) must fit. */
#define HTTP_REQ_MAX 1024
/* The response, headers included. */
#define METRICS_OUT_MAX 6144
/* Room for the response headers in front of the body (one buffer). */
#define HTTP_HEAD_MAX 192
/* A connection gets this long for its request and our answer. */
#define METRICS_TIMEOUT_MS 3000

/* http_parse() results: HTTP_MORE (no blank line yet), or the status to
 * answer with. 200 only for GET /metrics with HTTP/1.0 or 1.1 and
 * well-formed headers; no body allowed. */
enum {
	HTTP_MORE = 0,
	HTTP_OK = 200,
	HTTP_BAD = 400,
	HTTP_NOT_FOUND = 404,
	HTTP_METHOD = 405,
	HTTP_TOO_BIG = 431,
	HTTP_VERSION = 505
};
int http_parse(const char *buf, size_t len);

struct metrics_in {
	const struct odi_stat *st;
	const char *odi_version, *fw_version;
	long long uptime;          /* seconds since odi daemon started */
	/* PON octets: dir 0 in, 1 out; 0 or -1 */
	int (*octets)(void *ctx, int dir, uint64_t *v);
	void *octx;
};

/* The exposition text (format 0.0.4); its length, or 0 if it did not
 * fit in cap. Unreadable values are left out, as SNMP leaves them. */
size_t metrics_render(char *buf, size_t cap, const struct metrics_in *m);

/* A full response for status in out; its length, or 0. With 200, the
 * blen-byte body is already at out + HTTP_HEAD_MAX (metrics_render()
 * wrote it there) and is moved up behind the headers; other statuses
 * have no body. */
size_t http_response(char *out, size_t cap, int status, size_t blen);

/* Daemon glue. sync: (re)open or close the listener from the applied
 * config; m stays referenced. pollfd: fill p with the one descriptor
 * to wait on (fd -1 when none, and close a connection past its time).
 * io: serve what poll reported in p. stop: close everything. */
void metrics_sync(FILE *o, const struct metrics_in *m);
void metrics_pollfd(struct pollfd *p);
void metrics_io(const struct pollfd *p);
void metrics_stop(void);

#endif
