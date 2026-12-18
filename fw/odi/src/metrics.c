/* Prometheus /metrics for `odi daemon`; see metrics.h. All state is
 * static: one listening socket, at most one connection, two buffers. */
#include "metrics.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <time.h>
#include <unistd.h>

#include "ctl.h"
#include "snmp_agent.h"
#include "util.h"

/* ---- request ---- */

static int tchar(unsigned char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       (c && strchr("!#$%&'*+-.^_`|~", c));
}

/* Field-value bytes: visible ASCII, space, tab, obs-text. */
static int vchar(unsigned char c)
{
	return c == '\t' || (c >= 0x20 && c != 0x7f);
}

static int ieq(const char *a, size_t n, const char *b)
{
	size_t k;

	if (strlen(b) != n)
		return 0;
	for (k = 0; k < n; k++)
		if ((a[k] | 0x20) != (b[k] | 0x20))
			return 0;
	return 1;
}

int http_parse(const char *buf, size_t len)
{
	const char *p = buf, *end, *sp1, *sp2, *eol;
	size_t k, mlen, tlen;
	int nh = 0;

	/* the head ends at the first blank line; CR LF only */
	for (k = 0; k < len; k++) {
		if (buf[k] == '\n' && (k == 0 || buf[k - 1] != '\r'))
			return HTTP_BAD;
		if (buf[k] == '\0')
			return HTTP_BAD;
		if (k >= 3 && !memcmp(buf + k - 3, "\r\n\r\n", 4))
			break;
	}
	if (k == len)
		return len >= HTTP_REQ_MAX ? HTTP_TOO_BIG : HTTP_MORE;
	if (k + 1 != len)
		return HTTP_BAD; /* bytes after the head: a body, or pipelining */
	end = buf + k - 1;   /* the final CR LF */

	/* request line: method SP target SP version CR LF */
	eol = memchr(p, '\r', (size_t)(end - p));
	if (!eol || eol[1] != '\n')
		return HTTP_BAD;
	sp1 = memchr(p, ' ', (size_t)(eol - p));
	if (!sp1 || sp1 == p)
		return HTTP_BAD;
	sp2 = memchr(sp1 + 1, ' ', (size_t)(eol - sp1 - 1));
	if (!sp2 || sp2 == sp1 + 1 || memchr(sp2 + 1, ' ', (size_t)(eol - sp2 - 1)))
		return HTTP_BAD;
	mlen = (size_t)(sp1 - p);
	tlen = (size_t)(sp2 - sp1 - 1);
	for (k = 0; k < mlen; k++)
		if (!tchar((unsigned char)p[k]))
			return HTTP_BAD;
	if (sp1[1] != '/')
		return HTTP_BAD;
	for (k = 0; k < tlen; k++)
		if ((unsigned char)sp1[1 + k] <= 0x20 || (unsigned char)sp1[1 + k] >= 0x7f)
			return HTTP_BAD;
	if ((size_t)(eol - sp2 - 1) != 8 || memcmp(sp2 + 1, "HTTP/", 5) || sp2[6] < '0' ||
	    sp2[6] > '9' || sp2[7] != '.' || sp2[8] < '0' || sp2[8] > '9')
		return HTTP_BAD;

	/* headers: name ":" value, no folding, no body */
	for (p = eol + 2; p < end; p = eol + 2) {
		const char *colon;

		eol = memchr(p, '\r', (size_t)(end - p) + 1);
		if (!eol || eol[1] != '\n' || ++nh > 32)
			return HTTP_BAD;
		colon = memchr(p, ':', (size_t)(eol - p));
		if (!colon || colon == p)
			return HTTP_BAD;
		for (k = 0; p + k < colon; k++)
			if (!tchar((unsigned char)p[k]))
				return HTTP_BAD;
		for (k = 1; colon + k < eol; k++)
			if (!vchar((unsigned char)colon[k]))
				return HTTP_BAD;
		if (ieq(p, (size_t)(colon - p), "transfer-encoding"))
			return HTTP_BAD;
		if (ieq(p, (size_t)(colon - p), "content-length")) {
			const char *v = colon + 1;

			while (v < eol && (*v == ' ' || *v == '\t'))
				v++;
			if (v + 1 != eol || *v != '0')
				return HTTP_BAD;
		}
	}

	if (sp2[6] != '1' || (sp2[8] != '0' && sp2[8] != '1'))
		return HTTP_VERSION;
	if (mlen != 3 || memcmp(buf, "GET", 3))
		return HTTP_METHOD;
	if (tlen != 8 || memcmp(sp1 + 1, "/metrics", 8))
		return HTTP_NOT_FOUND;
	return HTTP_OK;
}

/* ---- exposition ---- */

struct out {
	char *p;
	size_t n, cap;
	int full;
};

static void put(struct out *o, const char *s)
{
	size_t l = strlen(s);

	if (o->full || o->n + l >= o->cap) {
		o->full = 1;
		return;
	}
	memcpy(o->p + o->n, s, l + 1);
	o->n += l;
}

/* An integer as text, with dec implied decimals (value 455, dec 1:
 * "45.5"). */
static void fixed(char *b, long long v, int dec)
{
	char t[32];
	int k = 0, i = 0;
	unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : (unsigned long long)v;

	do {
		t[k++] = (char)('0' + u % 10);
		u /= 10;
	} while (u || k <= dec);
	if (v < 0)
		b[i++] = '-';
	while (k > 0) {
		if (k == dec)
			b[i++] = '.';
		b[i++] = t[--k];
	}
	b[i] = 0;
}

static void head(struct out *o, const char *name, const char *type, const char *help)
{
	put(o, "# HELP ");
	put(o, name);
	put(o, " ");
	put(o, help);
	put(o, "\n# TYPE ");
	put(o, name);
	put(o, " ");
	put(o, type);
	put(o, "\n");
}

/* name{label} value, label may be "". */
static void sample(struct out *o, const char *name, const char *label, long long v, int dec)
{
	char b[32];

	fixed(b, v, dec);
	put(o, name);
	put(o, label);
	put(o, " ");
	put(o, b);
	put(o, "\n");
}

static void metric(struct out *o, const char *name, const char *type, const char *help, long long v,
		   int dec)
{
	head(o, name, type, help);
	sample(o, name, "", v, dec);
}

/* A label value: \, " and newline escaped; only printable ASCII kept. */
static void label_value(struct out *o, const char *s)
{
	char b[3] = "";

	for (; s && *s; s++) {
		unsigned char c = (unsigned char)*s;

		if (c < 0x20 || c >= 0x7f)
			continue;
		if (c == '\\' || c == '"') {
			b[0] = '\\';
			b[1] = *s;
		} else {
			b[0] = *s;
			b[1] = 0;
		}
		put(o, b);
	}
}

size_t metrics_render(char *buf, size_t cap, const struct metrics_in *m)
{
	static const char *const alarms[8] = { "",   "los", "lof",         "lom",
					       "sf", "sd",  "tx_too_long", "tx_mismatch" };
	static const char *const rstates[6] = { "",           "idle",    "stalled",
						"recovering", "blocked", "disabled" };
	const struct odi_stat *s = m->st;
	struct out o = { buf, 0, cap, 0 };
	char lab[48];
	uint64_t u;
	int t;

	if (!cap)
		return 0;
	buf[0] = 0;
	head(&o, "odi_info", "gauge", "odi's version and the stock release it is built on.");
	put(&o, "odi_info{version=\"");
	label_value(&o, m->odi_version);
	put(&o, "\",stock_base=\"");
	label_value(&o, m->stock_base);
	put(&o, "\"} 1\n");
	metric(&o, "odi_daemon_uptime_seconds", "gauge", "Seconds since odi daemon started.",
	       m->uptime, 0);

	if (s->pon_rc == 0 && s->pon_known) {
		metric(&o, "odi_gpon_state", "gauge", "ONU state: 1..7 for O1..O7; 5 is operation.",
		       s->pon, 0);
		metric(&o, "odi_gpon_state_seconds", "gauge", "Seconds in the current ONU state.",
		       s->t - s->pon_since, 0);
	}
	if (s->alarm_rc == 0) {
		head(&o, "odi_gpon_alarm", "gauge", "GPON alarm raised (1) or not (0).");
		for (t = 1; t <= 7; t++) {
			snprintf(lab, sizeof(lab), "{alarm=\"%s\"}", alarms[t]);
			sample(&o, "odi_gpon_alarm", lab, s->alarms >> t & 1, 0);
		}
	}
	if (s->link_rc == 0) {
		metric(&o, "odi_gpon_signal_detect", "gauge", "Optical signal detected.",
		       s->sd != 0, 0);
		metric(&o, "odi_gpon_sync", "gauge", "Downstream sync.", s->sync != 0, 0);
	}
	if (m->octets && !m->octets(m->octx, 0, &u))
		metric(&o, "odi_gpon_receive_bytes_total", "counter",
		       "Octets received on the PON port.", (long long)u, 0);
	if (m->octets && !m->octets(m->octx, 1, &u))
		metric(&o, "odi_gpon_transmit_bytes_total", "counter",
		       "Octets sent on the PON port.", (long long)u, 0);
	if (s->rec_state > 0 && s->rec_state < 6) {
		head(&o, "odi_gpon_recovery_state", "gauge",
		     "PON stall recovery state (pon.recovery).");
		for (t = 1; t < 6; t++) {
			snprintf(lab, sizeof(lab), "{state=\"%s\"}", rstates[t]);
			sample(&o, "odi_gpon_recovery_state", lab, s->rec_state == t, 0);
		}
	}
	metric(&o, "odi_gpon_recovery_actions_total", "counter",
	       "PON stall recovery actions (omci_app restarts, PON re-activations).",
	       s->rec_actions, 0);

	if (s->optics_rc == 0) {
		metric(&o, "odi_optics_temperature_celsius", "gauge", "Transceiver temperature.",
		       s->temp_dc, 1);
		metric(&o, "odi_optics_voltage_volts", "gauge", "Transceiver supply voltage.",
		       s->volt_mv, 3);
		metric(&o, "odi_optics_bias_amperes", "gauge", "Laser bias current.", s->bias_ua, 6);
		metric(&o, "odi_optics_tx_power_dbm", "gauge", "Optical TX power.", s->tx_cdbm, 2);
		metric(&o, "odi_optics_rx_power_dbm", "gauge", "Optical RX power.", s->rx_cdbm, 2);
	}

	if (s->omci_pid >= 0)
		metric(&o, "odi_omci_app_up", "gauge", "omci_app is running.", s->omci_pid > 0, 0);
	metric(&o, "odi_omci_app_restarts_total", "counter",
	       "omci_app restarts by odi daemon's supervision.", s->omci_restarts, 0);
	metric(&o, "odi_config_rollbacks_total", "counter", "Config applies rolled back.",
	       s->cfg_rollbacks, 0);
	metric(&o, "odi_host_link_dropped", "gauge",
	       "odi took the SFP host link down (pon.link_drop).", s->link_dropped != 0, 0);
	if (s->bank_running >= 0 || s->bank_committed >= 0) {
		head(&o, "odi_firmware_bank", "gauge", "Firmware bank, running and committed.");
		if (s->bank_running >= 0)
			sample(&o, "odi_firmware_bank", "{bank=\"running\"}", s->bank_running, 0);
		if (s->bank_committed >= 0)
			sample(&o, "odi_firmware_bank", "{bank=\"committed\"}", s->bank_committed, 0);
	}
	return o.full ? 0 : o.n;
}

size_t http_response(char *out, size_t cap, int status, size_t blen)
{
	char hdr[HTTP_HEAD_MAX];
	const char *reason = status == HTTP_OK          ? "OK"
			     : status == HTTP_NOT_FOUND ? "Not Found"
			     : status == HTTP_METHOD    ? "Method Not Allowed"
			     : status == HTTP_TOO_BIG   ? "Request Header Fields Too Large"
			     : status == HTTP_VERSION   ? "HTTP Version Not Supported"
			     : status == 500            ? "Internal Server Error"
							: "Bad Request";
	int n;

	if (status != HTTP_OK)
		blen = 0;
	if (blen && (cap < HTTP_HEAD_MAX || blen > cap - HTTP_HEAD_MAX))
		return 0;
	n = snprintf(hdr, sizeof(hdr),
		     "HTTP/1.1 %d %s\r\n%sContent-Length: %lu\r\nConnection: close\r\n%s\r\n",
		     status, reason,
		     status == HTTP_OK ? "Content-Type: text/plain; version=0.0.4; "
					 "charset=utf-8\r\n"
				       : "",
		     (unsigned long)blen, status == HTTP_METHOD ? "Allow: GET\r\n" : "");
	if (n < 0 || (size_t)n >= sizeof(hdr) || (size_t)n > cap)
		return 0;
	if (blen)
		memmove(out + n, out + HTTP_HEAD_MAX, blen);
	memcpy(out, hdr, (size_t)n);
	return (size_t)n + blen;
}

/* ---- socket ---- */

static int lfd = -1, cfd = -1, k_enable, k_listen, k_port, k_src, bind_failed;
static uint32_t cur_addr;
static unsigned cur_port;
static const struct metrics_in *mi;
static char req[HTTP_REQ_MAX], out[METRICS_OUT_MAX];
static size_t rlen, olen, opos;
static int writing;
static long long deadline;

static long long ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void client_close(void)
{
	if (cfd >= 0)
		close(cfd);
	cfd = -1;
	rlen = olen = opos = 0;
	writing = 0;
}

void metrics_stop(void)
{
	client_close();
	if (lfd >= 0)
		close(lfd);
	lfd = -1;
	cur_port = 0;
}

void metrics_sync(FILE *o, const struct metrics_in *m)
{
	unsigned long a = 0;
	unsigned port;
	struct sockaddr_in sa;
	int one = 1;

	mi = m;
	if (!k_enable) {
		k_enable = K("metrics.enable");
		k_listen = K("metrics.listen");
		k_port = K("metrics.port");
		k_src = K("metrics.allowed_sources");
	}
	port = (unsigned)cfg_int(&ca, k_port);
	if (!cfg_int(&ca, k_enable)) {
		if (lfd >= 0)
			fprintf(o, "odi daemon: /metrics stopped\n");
		metrics_stop();
		bind_failed = 0;
		return;
	}
	if (*cfg_str(&ca, k_listen))
		parse_ipv4(cfg_str(&ca, k_listen), &a);
	if (cur_addr == a && cur_port == port && (lfd >= 0 || bind_failed))
		return; /* a failed bind is retried when the settings change */
	metrics_stop();
	cur_addr = (uint32_t)a;
	cur_port = port;
	bind_failed = 0;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	sa.sin_addr.s_addr = htonl(cur_addr);
	if ((lfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)) < 0 ||
	    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0 ||
	    bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(lfd, 4) < 0) {
		fprintf(o, "odi daemon: /metrics on tcp port %u: %s\n", port, strerror(errno));
		if (lfd >= 0)
			close(lfd);
		lfd = -1;
		bind_failed = 1;
		return;
	}
	fprintf(o, "odi daemon: /metrics on tcp port %u\n", port);
}

static int allowed(uint32_t src)
{
	unsigned k, n = cfg_list_n(&ca, k_src);

	for (k = 0; k < n; k++) {
		uint32_t net, mask;

		if (!parse_source(cfg_list_item(&ca, k_src, k), &net, &mask) && (src & mask) == net)
			return 1;
	}
	return n == 0;
}

void metrics_pollfd(struct pollfd *p)
{
	if (cfd >= 0 && ms() >= deadline)
		client_close();
	p->fd = cfd >= 0 ? cfd : lfd;
	p->events = cfd >= 0 && writing ? POLLOUT : POLLIN;
	p->revents = 0;
}

/* EAGAIN only: on Linux EWOULDBLOCK is the same number. */
static void flush_out(void)
{
	while (opos < olen) {
		ssize_t n = send(cfd, out + opos, olen - opos, MSG_DONTWAIT | MSG_NOSIGNAL);

		if (n < 0) {
			if (errno != EAGAIN && errno != EINTR)
				client_close();
			return;
		}
		opos += (size_t)n;
	}
	client_close();
}

static void answer(int status)
{
	size_t blen = 0;

	if (status == HTTP_OK && mi &&
	    !(blen = metrics_render(out + HTTP_HEAD_MAX, sizeof(out) - HTTP_HEAD_MAX, mi)))
		status = 500; /* did not fit: a bug, not the client's fault */
	olen = http_response(out, sizeof(out), status, blen);
	opos = 0;
	writing = 1;
	if (!olen)
		client_close();
	else
		flush_out();
}

void metrics_io(const struct pollfd *p)
{
	/* POLLERR/POLLHUP: let recv or send find out what happened */
	int ready = p->fd >= 0 && (p->revents & (p->events | POLLERR | POLLHUP));

	if (cfd < 0) {
		struct sockaddr_in from = { 0 };
		socklen_t fl = sizeof(from);

		if (lfd < 0 || p->fd != lfd || !ready)
			return;
		cfd = accept4(lfd, (struct sockaddr *)&from, &fl, SOCK_NONBLOCK | SOCK_CLOEXEC);
		if (cfd < 0)
			return;
		if (fl != sizeof(from) || from.sin_family != AF_INET ||
		    !allowed(ntohl(from.sin_addr.s_addr))) {
			client_close();
			return;
		}
		deadline = ms() + METRICS_TIMEOUT_MS;
		rlen = 0;
		writing = 0;
		return; /* its request arrives on a later wake-up */
	}
	if (writing) {
		if (p->fd == cfd && ready)
			flush_out();
		return;
	}
	if (p->fd == cfd && ready) {
		ssize_t n = recv(cfd, req + rlen, sizeof(req) - rlen, MSG_DONTWAIT);
		int st;

		if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
			client_close();
			return;
		}
		if (n < 0)
			return;
		rlen += (size_t)n;
		if ((st = http_parse(req, rlen)) != HTTP_MORE)
			answer(st);
	}
}
