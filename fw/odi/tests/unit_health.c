/* PON stall recovery and /metrics tests; included by unit.c after
 * unit_snmp.c (shares its helpers: tst, ctx_init, oid_is, sm, evs). */
#include <netinet/in.h>
#include <poll.h>
#include <time.h>

#include "../src/boot.h"
#include "../src/metrics.h"

/* "1.3.6.1.4.1.<ODI_PEN>" + rest */
static const char *pen(const char *rest)
{
	static char b[4][96];
	static int i;

	i = (i + 1) % 4;
	snprintf(b[i], sizeof(b[i]), "1.3.6.1.4.1.%u%s", (unsigned)ODI_PEN, rest);
	return b[i];
}

/* ---- the recovery state machine ---- */

static int prs(struct prec *p, uint32_t pon, long long t)
{
	return pr_step(p, 1, 1, pon, 1, 0, t, 300, 1000);
}

/* What keeps recovery's hands off, as odi daemon composes it. */
static void test_recovery_blocked(void)
{
	struct cstate s;
	struct gstate g;

	memset(&s, 0, sizeof(s));
	memset(&g, 0, sizeof(g));
	s.st = CS_IDLE;
	CHECK(!rec_blocked("ABCD00000001", &s, NULL));
	CHECK(rec_blocked("", &s, NULL));
	CHECK(rec_blocked(NULL, &s, NULL));
	/* a MAC trial, not any trial */
	s.st = CS_TRIAL;
	CHECK(!rec_blocked("ABCD00000001", &s, NULL));
	s.mac = 1;
	CHECK(rec_blocked("ABCD00000001", &s, NULL));
	s.st = CS_ARMED;
	CHECK(!rec_blocked("ABCD00000001", &s, NULL));
	/* the trial guard: only while armed */
	s.st = CS_IDLE;
	s.mac = 0;
	g.st = G_ARMED;
	CHECK(rec_blocked("ABCD00000001", &s, &g));
	g.st = G_HEALTHY;
	CHECK(!rec_blocked("ABCD00000001", &s, &g));
	g.st = G_COMMITTED;
	CHECK(!rec_blocked("ABCD00000001", &s, &g));
}

static void test_recovery(void)
{
	struct prec p;
	int k;

	pr_init(&p);
	CHECK(p.state == PRS_IDLE && p.since == -1);
	/* O5: nothing; O3 counts from its first sight; act at the stall */
	CHECK(prs(&p, 5, 0) == PR_NONE && p.state == PRS_IDLE);
	CHECK(prs(&p, 3, 100) == PR_NONE && p.state == PRS_STALLED && p.since == 100);
	CHECK(prs(&p, 4, 399) == PR_NONE && p.state == PRS_STALLED);
	CHECK(prs(&p, 2, 400) == PR_OMCI && p.attempt == 1 && p.state == PRS_RECOVERING);
	CHECK(p.next == 700 && p.backoff == 300);
	/* then the PON, the wait doubling, alternating, capped at 1000 */
	CHECK(prs(&p, 3, 699) == PR_NONE && p.state == PRS_RECOVERING);
	CHECK(prs(&p, 3, 700) == PR_PON && p.attempt == 2 && p.next == 1300);
	CHECK(prs(&p, 3, 1300) == PR_OMCI && p.attempt == 3 && p.next == 2300);
	CHECK(prs(&p, 3, 2300) == PR_PON && p.next == 3300);
	CHECK(prs(&p, 3, 3300) == PR_OMCI && p.next == 4300);
	/* O5 ends the episode, once */
	CHECK(prs(&p, 5, 3400) == PR_RECOVERED && p.attempt == 0 && p.state == PRS_IDLE);
	CHECK(prs(&p, 5, 3401) == PR_NONE);
	/* the next stall starts over, from the omci_app restart */
	CHECK(prs(&p, 3, 4000) == PR_NONE && prs(&p, 3, 4300) == PR_OMCI && p.backoff == 300);

	/* O1 (no signal), O6, O7 (the OLT stopped us): never an action,
	 * and the stall clock restarts when O2..O4 comes back */
	pr_init(&p);
	CHECK(prs(&p, 2, 0) == PR_NONE);
	for (k = 1; k <= 7; k++)
		if (k < 2 || k > 5)
			CHECK(prs(&p, (uint32_t)k, 10000 + k) == PR_NONE && p.since == -1 &&
			      p.state == PRS_IDLE);
	CHECK(prs(&p, 2, 20000) == PR_NONE && p.since == 20000);
	CHECK(prs(&p, 2, 20299) == PR_NONE && prs(&p, 2, 20300) == PR_OMCI);
	/* stuck in O7 during an episode: no action, still recovering */
	CHECK(prs(&p, 7, 30000) == PR_NONE && p.state == PRS_RECOVERING);

	/* blocked (trial guard, MAC trial), omci_app gone, disabled, unknown */
	pr_init(&p);
	CHECK(pr_step(&p, 1, 1, 3, 1, 1, 0, 300, 1000) == PR_NONE && p.state == PRS_BLOCKED);
	CHECK(pr_step(&p, 1, 1, 3, 1, 1, 5000, 300, 1000) == PR_NONE && p.state == PRS_BLOCKED);
	CHECK(pr_step(&p, 1, 1, 3, 0, 0, 5000, 300, 1000) == PR_NONE && p.state == PRS_BLOCKED);
	CHECK(pr_step(&p, 0, 1, 3, 1, 0, 5000, 300, 1000) == PR_NONE && p.state == PRS_DISABLED);
	CHECK(pr_step(&p, 1, 0, 3, 1, 0, 5000, 300, 1000) == PR_NONE && p.state == PRS_DISABLED);
	/* unblocked: the time stuck already counts */
	CHECK(pr_step(&p, 1, 1, 3, 1, 0, 5000, 300, 1000) == PR_OMCI);
	pr_init(&p);
	CHECK(pr_step(&p, 0, 1, 5, 1, 0, 0, 300, 1000) == PR_NONE && p.state == PRS_DISABLED);
	/* a cap below the stall: the waits never exceed it after the first */
	pr_init(&p);
	CHECK(pr_step(&p, 1, 1, 3, 1, 0, 0, 300, 100) == PR_NONE);
	CHECK(pr_step(&p, 1, 1, 3, 1, 0, 300, 300, 100) == PR_OMCI && p.next == 600);
	CHECK(pr_step(&p, 1, 1, 3, 1, 0, 600, 300, 100) == PR_PON && p.next == 700);
	/* a large cap does not overflow */
	pr_init(&p);
	p.attempt = 1;
	p.last = PR_OMCI;
	p.backoff = 0x80000000u;
	p.since = 0;
	CHECK(pr_step(&p, 1, 1, 3, 1, 0, 0, 300, 86400) == PR_PON && p.backoff == 86400);
}

/* The recovery's traps, the planned omci_app restart, and the MIB. */
static void test_recovery_events(void)
{
	static uint8_t out[SNMP_MSG_MAX], in[200];
	struct ev_det d;
	struct odi_stat s;
	struct ev_cfg c = { 0, 0, 0 };
	struct mib_ctx mc;
	struct ev ev = { TRAP_PON_RECOVERY, PR_PON, 2 };
	struct snmp_oid o;
	size_t n, r;

	memset(&s, 0, sizeof(s));
	s.pon = 5;
	s.pon_known = 1;
	s.omci_pid = 10;
	s.omci_checks = 1;
	ev_init(&d, 0);
	CHECK(detect(&d, &s, &c, 1) == 1 && evs[0].trap == TRAP_COLDSTART);
	s.omci_checks++; /* the daemon's checks have seen omci_app's pid */
	CHECK(detect(&d, &s, &c, 1) == 0);
	/* an action: one trap with the action and its attempt */
	s.rec_actions = 1;
	s.rec_last = PR_OMCI;
	s.rec_attempt = 1;
	s.omci_planned = 1;
	CHECK(detect(&d, &s, &c, 2) == 1 && evs[0].trap == TRAP_PON_RECOVERY &&
	      evs[0].arg == PR_OMCI && evs[0].repeat == 1);
	CHECK(detect(&d, &s, &c, 3) == 0);
	/* the planned restart's new pid at the next check: no omciAppUp */
	s.omci_pid = 11;
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 4) == 0);
	/* a new pid nobody planned: omciAppUp, as before */
	s.omci_pid = 12;
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 5) == 1 && evs[0].trap == TRAP_OMCI_UP);
	/* planned, but omci_app is then gone: down is still reported, and
	 * the skip does not swallow a later crash */
	s.omci_planned++;
	s.omci_pid = 0;
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 6) == 1 && evs[0].trap == TRAP_OMCI_DOWN);
	s.omci_pid = 13;
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 7) == 1 && evs[0].trap == TRAP_OMCI_UP);
	s.omci_pid = 14;
	s.omci_checks++;
	CHECK(detect(&d, &s, &c, 8) == 1 && evs[0].trap == TRAP_OMCI_UP);
	/* two actions between passes: one trap, the latest */
	s.rec_actions = 3;
	s.rec_last = PR_PON;
	s.rec_attempt = 3;
	CHECK(detect(&d, &s, &c, 9) == 1 && evs[0].repeat == 3 && evs[0].arg == PR_PON);

	/* odiPonRecovery: the action, the attempt, odiEventRepeat 0 */
	ctx_init(&mc);
	n = snmp_trap(out, sizeof(out), &mc, &ev, 7);
	CHECK(n > 0 && snmp_parse(out, n, &sm) == 0 && sm.nvb == 5);
	{
		struct snmp_oid t;

		CHECK(snmp_oid_dec(sm.vb[1].v.s, sm.vb[1].v.len, &t) == 0 &&
		      oid_is(&t, pen(".2.0.12")));
	}
	CHECK(oid_is(&sm.vb[2].oid, pen(".1.4.3.0")) && sm.vb[2].v.type == SNMP_INTEGER &&
	      sm.vb[2].v.i == PR_PON);
	CHECK(oid_is(&sm.vb[3].oid, pen(".1.4.4.0")) && sm.vb[3].v.type == SNMP_GAUGE32 &&
	      sm.vb[3].v.u == 2);
	CHECK(oid_is(&sm.vb[4].oid, pen(".1.4.2.0")) && sm.vb[4].v.u == 0);

	/* odiGponRecoveryState/Actions: absent before the first recovery
	 * pass, then the state and the count */
	tst.rec_actions = 4;
	tst.rec_state = 0;
	oidv(&o, pen(".1.1.17.0"));
	n = req(in, sizeof(in), "public", SNMP_PDU_GET, 0, 0, pen(".1.1.17.0"), pen(".1.1.18.0"),
		OIDS_END);
	r = snmp_answer(in, n, out, sizeof(out), &mc);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.nvb == 2);
	CHECK(sm.vb[0].v.type == SNMP_NOSUCHINSTANCE);
	CHECK(sm.vb[1].v.type == SNMP_COUNTER32 && sm.vb[1].v.u == 4);
	tst.rec_state = PRS_RECOVERING;
	r = snmp_answer(in, n, out, sizeof(out), &mc);
	CHECK(r > 0 && snmp_parse(out, r, &sm) == 0 && sm.vb[0].v.type == SNMP_INTEGER &&
	      sm.vb[0].v.i == PRS_RECOVERING && oid_is(&sm.vb[0].oid, pen(".1.1.17.0")));
}

/* The PON re-activation's buffers: stock boa's deActivate, activate O1. */
static void test_rt_gpon(void)
{
	uint8_t b[RT_BUF_MAX];

	CHECK(rt_calls[RT_GPON_DEACT].dir == 's' && rt_calls[RT_GPON_DEACT].opt == 12520 &&
	      rt_calls[RT_GPON_DEACT].len == 4);
	CHECK(rt_calls[RT_GPON_ACT].dir == 's' && rt_calls[RT_GPON_ACT].opt == 12519 &&
	      rt_calls[RT_GPON_ACT].len == 4);
	memset(b, 0xaa, sizeof(b));
	rt_enc_gpon_activate(b, RT_GPON_INIT_O1);
	CHECK(!memcmp(b, "\0\0\0\0", 4) && b[4] == 0xaa);
	rt_enc_gpon_activate(b, 1);
	CHECK(!memcmp(b, "\0\0\0\1", 4));
}

/* The PON reset, in stock boa's order: deActivate, `omcicli mib reset`'s
 * message, activate O1. */
static void test_pon_reset(void)
{
	FILE *null = fopen("/dev/null", "w");

	if (!null) {
		perror("/dev/null");
		abort();
	}
	fake_reset();
	rec_pon_reset(fake_hw(), null);
	fclose(null);
	CHECK(fake.nlog == 3 && !strcmp(fake.log[0], "set 12520 len 4") &&
	      !strcmp(fake.log[1], "omci_send mtype 2 type 4 len 260 cmd 32") &&
	      !strcmp(fake.log[2], "set 12519 len 4"));
}

/* ---- /metrics: the request parser ---- */

static int hp(const char *s)
{
	return http_parse(s, strlen(s));
}

static void test_http_parse(void)
{
	/* what Prometheus 2.x sends */
	static const char prom[] =
	    "GET /metrics HTTP/1.1\r\nHost: 10.0.2.1:9100\r\n"
	    "User-Agent: Prometheus/2.53.0\r\n"
	    "Accept: "
	    "application/openmetrics-text;version=1.0.0;q=0.5,text/plain;version=0.0.4;q=0.3\r\n"
	    "Accept-Encoding: gzip\r\nX-Prometheus-Scrape-Timeout-Seconds: 10\r\n\r\n";
	static char big[HTTP_REQ_MAX + 8];
	static const char start[] = "GET /metrics HTTP/1.1\r\nX: ";
	char hdrs[1200];
	size_t k, hl;
	int i;

	CHECK(hp(prom) == HTTP_OK);
	CHECK(hp("GET /metrics HTTP/1.0\r\n\r\n") == HTTP_OK);
	CHECK(hp("GET /metrics HTTP/1.1\r\nContent-Length: 0\r\n\r\n") == HTTP_OK);
	CHECK(hp("GET /metrics HTTP/1.1\r\ncontent-length:   0\r\nX:\r\n\r\n") == HTTP_OK);
	CHECK(hp("GET /metrics HTTP/1.1\r\nX-Odd: \x80\xff obs-text\t\r\n\r\n") == HTTP_OK);
	/* every prefix: wait for more, never decide early */
	for (k = 0; k + 1 < sizeof(prom) - 1; k++)
		CHECK(http_parse(prom, k) == HTTP_MORE);
	/* the answers that are not 200 */
	CHECK(hp("GET / HTTP/1.1\r\n\r\n") == HTTP_NOT_FOUND);
	CHECK(hp("GET /metrics?x=1 HTTP/1.1\r\n\r\n") == HTTP_NOT_FOUND);
	CHECK(hp("GET /metricsx HTTP/1.1\r\n\r\n") == HTTP_NOT_FOUND);
	CHECK(hp("POST /metrics HTTP/1.1\r\n\r\n") == HTTP_METHOD);
	CHECK(hp("get /metrics HTTP/1.1\r\n\r\n") == HTTP_METHOD);
	CHECK(hp("HEAD /metrics HTTP/1.1\r\n\r\n") == HTTP_METHOD);
	CHECK(hp("GET /metrics HTTP/2.0\r\n\r\n") == HTTP_VERSION);
	CHECK(hp("GET /metrics HTTP/1.2\r\n\r\n") == HTTP_VERSION);
	/* malformed */
	{
		static const char *const bad[] = {
			"GET /metrics HTTP/1.1\n\n",              /* bare LF */
			"GET /metrics HTTP/1.1\r\nHost: a\n\r\n",  /* bare LF in a header */
			"GET /metrics HTTP/1.1\rX\r\n\r\n",        /* CR without LF */
			"GET  /metrics HTTP/1.1\r\n\r\n",          /* two spaces */
			"GET /metrics  HTTP/1.1\r\n\r\n",
			"GET /metrics HTTP/1.1 \r\n\r\n",
			" GET /metrics HTTP/1.1\r\n\r\n",
			"GET\r\n\r\n",
			"GET /metrics\r\n\r\n",                    /* HTTP/0.9 */
			"GET metrics HTTP/1.1\r\n\r\n",            /* not origin-form */
			"GET http://a/metrics HTTP/1.1\r\n\r\n",
			"GET /met\x7frics HTTP/1.1\r\n\r\n",
			"G(T /metrics HTTP/1.1\r\n\r\n",           /* not a token */
			"GET /metrics HTTP/1.1x\r\n\r\n",
			"GET /metrics http/1.1\r\n\r\n",
			"GET /metrics HTTP/11\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nHost\r\n\r\n",   /* no colon */
			"GET /metrics HTTP/1.1\r\n: x\r\n\r\n",    /* empty name */
			"GET /metrics HTTP/1.1\r\nHo st: x\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nHost : x\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nA: b\r\n folded\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nA: b\x01\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nA: b\rc\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nContent-Length: 5\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nContent-Length: 00\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nContent-Length:\r\n\r\n",
			"GET /metrics HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n",
			"\r\n\r\n",
			"\r\nGET /metrics HTTP/1.1\r\n\r\n",
			NULL
		};

		for (i = 0; bad[i]; i++)
			CHECK(hp(bad[i]) == HTTP_BAD);
	}
	CHECK(http_parse("GET /metrics HTTP/1.1\r\n\0\r\n\r\n", 27) == HTTP_BAD);
	/* bytes after the head: a body or a second request */
	CHECK(hp("GET /metrics HTTP/1.1\r\n\r\nX") == HTTP_BAD);
	CHECK(hp("GET /metrics HTTP/1.1\r\n\r\nGET /metrics HTTP/1.1\r\n\r\n") == HTTP_BAD);
	/* 32 headers are fine, 33 are not */
	hl = (size_t)snprintf(hdrs, sizeof(hdrs), "GET /metrics HTTP/1.1\r\n");
	for (i = 0; i < 32; i++)
		hl += (size_t)snprintf(hdrs + hl, sizeof(hdrs) - hl, "A: b\r\n");
	snprintf(hdrs + hl, sizeof(hdrs) - hl, "\r\n");
	CHECK(hp(hdrs) == HTTP_OK);
	snprintf(hdrs + hl, sizeof(hdrs) - hl, "A: b\r\n\r\n");
	CHECK(hp(hdrs) == HTTP_BAD);
	/* the buffer full without a blank line */
	memset(big, 'a', sizeof(big));
	for (i = 0; start[i]; i++) /* no NUL: big is not a string */
		big[i] = start[i];
	CHECK(http_parse(big, HTTP_REQ_MAX - 1) == HTTP_MORE);
	CHECK(http_parse(big, HTTP_REQ_MAX) == HTTP_TOO_BIG);
	CHECK(http_parse(NULL, 0) == HTTP_MORE);
}

/* ---- /metrics: the exposition ---- */

static int has_line(const char *text, const char *line)
{
	size_t l = strlen(line);
	const char *p = text;

	while ((p = strstr(p, line))) {
		if ((p == text || p[-1] == '\n') && p[l] == '\n')
			return 1;
		p++;
	}
	return 0;
}

/* Every line: a comment, or name{labels} value, with a known name. */
static int well_formed(const char *t)
{
	while (*t) {
		const char *e = strchr(t, '\n');
		const char *sp;

		if (!e)
			return 0;
		if (*t != '#') {
			if (strncmp(t, "odi_", 4))
				return 0;
			sp = memchr(t, ' ', (size_t)(e - t));
			if (!sp || sp + 1 == e || memchr(sp + 1, ' ', (size_t)(e - sp - 1)))
				return 0;
		}
		t = e + 1;
	}
	return 1;
}

static void test_metrics_render(void)
{
	static char out[METRICS_OUT_MAX], small[64];
	struct mib_ctx mc;
	struct metrics_in m;
	size_t n;

	ctx_init(&mc);
	tst.rec_state = PRS_STALLED;
	tst.rec_actions = 3;
	tst.omci_restarts = 2;
	tst.link_dropped = 1;
	memset(&m, 0, sizeof(m));
	m.st = &tst;
	m.odi_version = "dev";
	m.stock_base = "V2\"x\\y\nz";
	m.uptime = 61;
	m.octets = fake_octets;
	n = metrics_render(out, sizeof(out), &m);
	CHECK(n > 0 && n == strlen(out) && well_formed(out));
	CHECK(has_line(out, "odi_info{version=\"dev\",stock_base=\"V2\\\"x\\\\yz\"} 1"));
	CHECK(has_line(out, "odi_daemon_uptime_seconds 61"));
	CHECK(has_line(out, "odi_gpon_state 5"));
	CHECK(has_line(out, "odi_gpon_state_seconds 60"));
	CHECK(has_line(out, "odi_gpon_alarm{alarm=\"sd\"} 1"));
	CHECK(has_line(out, "odi_gpon_alarm{alarm=\"los\"} 0"));
	CHECK(has_line(out, "odi_gpon_signal_detect 0") && has_line(out, "odi_gpon_sync 0"));
	CHECK(has_line(out, "odi_gpon_recovery_state{state=\"stalled\"} 1"));
	CHECK(has_line(out, "odi_gpon_recovery_state{state=\"idle\"} 0"));
	CHECK(has_line(out, "odi_gpon_recovery_actions_total 3"));
	CHECK(has_line(out, "odi_optics_temperature_celsius 45.5"));
	CHECK(has_line(out, "odi_optics_voltage_volts 3.300"));
	CHECK(has_line(out, "odi_optics_bias_amperes 0.014000"));
	CHECK(has_line(out, "odi_optics_tx_power_dbm 3.01"));
	CHECK(has_line(out, "odi_optics_rx_power_dbm -20.00"));
	CHECK(has_line(out, "odi_omci_app_up 1"));
	CHECK(has_line(out, "odi_omci_app_restarts_total 2"));
	CHECK(has_line(out, "odi_host_link_dropped 1"));
	CHECK(has_line(out, "odi_firmware_bank{bank=\"running\"} 1"));
	CHECK(has_line(out, "odi_firmware_bank{bank=\"committed\"} 0"));
	CHECK(has_line(out, "# TYPE odi_gpon_receive_bytes_total counter"));
	/* small negatives and zero keep their sign and digits */
	tst.rx_cdbm = -5;
	tst.temp_dc = -3;
	tst.tx_cdbm = 0;
	CHECK(metrics_render(out, sizeof(out), &m) > 0);
	CHECK(has_line(out, "odi_optics_rx_power_dbm -0.05"));
	CHECK(has_line(out, "odi_optics_temperature_celsius -0.3"));
	CHECK(has_line(out, "odi_optics_tx_power_dbm 0.00"));
	/* unreadable: left out, like noSuchInstance */
	tst.optics_rc = -1;
	tst.alarm_rc = 5;
	tst.pon_rc = 1;
	tst.omci_pid = -1;
	tst.rec_state = 0;
	tst.bank_running = tst.bank_committed = -1;
	m.octets = NULL;
	n = metrics_render(out, sizeof(out), &m);
	CHECK(n > 0 && well_formed(out));
	CHECK(!strstr(out, "odi_optics_") && !strstr(out, "odi_gpon_alarm") &&
	      !strstr(out, "odi_gpon_state ") && !strstr(out, "odi_omci_app_up") &&
	      !strstr(out, "odi_gpon_recovery_state") && !strstr(out, "odi_firmware_bank") &&
	      !strstr(out, "bytes_total"));
	/* too small: 0, never a cut-off text */
	CHECK(metrics_render(small, sizeof(small), &m) == 0);
	CHECK(metrics_render(small, 0, &m) == 0);
	/* the full text fits the response with room to spare */
	ctx_init(&mc);
	tst.rec_state = PRS_RECOVERING;
	m.octets = fake_octets;
	m.stock_base = "V2.0.0-odi-a-long-version-string-of-forty-bytes";
	n = metrics_render(out, sizeof(out), &m);
	CHECK(n > 0 && n + HTTP_HEAD_MAX < METRICS_OUT_MAX);

	/* responses: the body is rendered at HTTP_HEAD_MAX and moved up */
	memcpy(out + HTTP_HEAD_MAX, "a 1\n", 5);
	n = http_response(out, sizeof(out), HTTP_OK, 4);
	CHECK(n > 0 && !strncmp(out, "HTTP/1.1 200 OK\r\n", 17) &&
	      strstr(out, "Content-Type: text/plain; version=0.0.4; charset=utf-8\r\n") &&
	      strstr(out, "Content-Length: 4\r\n") && !memcmp(out + n - 8, "\r\n\r\na 1\n", 8));
	memcpy(out + HTTP_HEAD_MAX, "ignored", 8);
	n = http_response(out, sizeof(out), HTTP_METHOD, 7);
	out[n] = 0;
	CHECK(strstr(out, "405 Method Not Allowed\r\n") && strstr(out, "Allow: GET\r\n") &&
	      strstr(out, "Content-Length: 0\r\n") && !strstr(out, "ignored"));
	n = http_response(out, sizeof(out), HTTP_BAD, 0);
	out[n] = 0;
	CHECK(strstr(out, "400 Bad Request") && !strstr(out, "Content-Type"));
	CHECK(http_response(small, 20, HTTP_OK, 1) == 0);
	/* a body that fills the buffer behind the reserve exactly */
	memset(out + HTTP_HEAD_MAX, 'z', METRICS_OUT_MAX - HTTP_HEAD_MAX);
	CHECK(http_response(out, METRICS_OUT_MAX, HTTP_OK, METRICS_OUT_MAX - HTTP_HEAD_MAX) > 0);
	CHECK(http_response(out, METRICS_OUT_MAX, HTTP_OK, METRICS_OUT_MAX - HTTP_HEAD_MAX + 1) == 0);
}

/* ---- /metrics: the socket, through the daemon's poll ---- */

static int connect_local(unsigned port)
{
	struct sockaddr_in sa;
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	sa.sin_addr.s_addr = htonl(0x7f000001);
	if (fd >= 0 && connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		close(fd);
		fd = -1;
	}
	return fd;
}

/* Turn the daemon's wheel until the client sees EOF or rounds run out. */
static size_t exchange(int fd, const char *send_, char *resp, size_t cap, int rounds)
{
	size_t got = 0;

	if (fd < 0 || (send_ && write(fd, send_, strlen(send_)) < 0))
		return 0;
	while (rounds-- > 0) {
		struct pollfd mp, cp;
		ssize_t n;

		metrics_pollfd(&mp);
		if (poll(&mp, 1, 20) > 0)
			metrics_io(&mp);
		cp.fd = fd;
		cp.events = POLLIN;
		cp.revents = 0;
		if (poll(&cp, 1, 0) > 0) {
			n = read(fd, resp + got, cap - 1 - got);
			if (n <= 0)
				break;
			got += (size_t)n;
		}
	}
	resp[got] = 0;
	return got;
}

static void test_metrics_socket(void)
{
	static char resp[METRICS_OUT_MAX + 1], log[512], err[128];
	struct metrics_in m;
	struct mib_ctx mc;
	struct timespec nap;
	unsigned port = 39100 + (unsigned)(getpid() % 500);
	char t[160];
	FILE *o;
	int fd, fd2;

	ctx_init(&mc);
	memset(&m, 0, sizeof(m));
	m.st = &tst;
	m.odi_version = "dev";
	m.stock_base = "V2";
	snprintf(t, sizeof(t), "[metrics]\nenable = true\nlisten = \"127.0.0.1\"\nport = %u\n", port);
	cfg_init(&ca);
	CHECK(cfg_load_text(&ca, t, strlen(t), "t", NULL, err, sizeof(err)) == 0);
	o = fmemopen(log, sizeof(log), "w");
	metrics_sync(o, &m);
	fflush(o);
	CHECK(strstr(log, "/metrics on tcp port") != NULL);

	/* a scrape */
	fd = connect_local(port);
	CHECK(fd >= 0);
	exchange(fd, "GET /metrics HTTP/1.1\r\nHost: x\r\n\r\n", resp, sizeof(resp), 50);
	CHECK(!strncmp(resp, "HTTP/1.1 200 OK\r\n", 17) && strstr(resp, "\nodi_gpon_state 5\n"));
	close(fd);
	/* the request in pieces */
	fd = connect_local(port);
	exchange(fd, "GET /metr", resp, sizeof(resp), 3);
	CHECK(resp[0] == 0);
	exchange(fd, "ics HTTP/1.0\r\n\r\n", resp, sizeof(resp), 50);
	CHECK(!strncmp(resp, "HTTP/1.1 200 OK\r\n", 17));
	close(fd);
	/* errors are answered and closed */
	fd = connect_local(port);
	exchange(fd, "GET /x HTTP/1.1\r\n\r\n", resp, sizeof(resp), 50);
	CHECK(!strncmp(resp, "HTTP/1.1 404 Not Found\r\n", 24));
	close(fd);
	fd = connect_local(port);
	exchange(fd, "GET /metrics HTTP/1.1\n\n", resp, sizeof(resp), 50);
	CHECK(!strncmp(resp, "HTTP/1.1 400 Bad Request\r\n", 26));
	close(fd);
	/* one at a time: a second client waits until the first is done */
	fd = connect_local(port);
	exchange(fd, NULL, resp, sizeof(resp), 3); /* accepted, says nothing */
	fd2 = connect_local(port);
	CHECK(fd >= 0 && fd2 >= 0);
	exchange(fd2, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp), 5);
	CHECK(resp[0] == 0);
	exchange(fd, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp), 50);
	CHECK(!strncmp(resp, "HTTP/1.1 200", 12));
	exchange(fd2, NULL, resp, sizeof(resp), 50);
	CHECK(!strncmp(resp, "HTTP/1.1 200", 12));
	close(fd);
	close(fd2);
	/* an idle client is dropped after METRICS_TIMEOUT_MS */
	fd = connect_local(port);
	exchange(fd, "GET /metrics HTTP/1.1\r\n", resp, sizeof(resp), 3);
	nap.tv_sec = (METRICS_TIMEOUT_MS + 100) / 1000;
	nap.tv_nsec = (METRICS_TIMEOUT_MS + 100) % 1000 * 1000000L;
	nanosleep(&nap, NULL);
	CHECK(exchange(fd, NULL, resp, sizeof(resp), 10) == 0);
	close(fd);
	/* a source outside allowed_sources: closed without an answer */
	snprintf(t, sizeof(t),
		 "[metrics]\nenable = true\nlisten = \"127.0.0.1\"\nport = %u\n"
		 "allowed_sources = [\"10.0.0.0/8\"]\n",
		 port);
	CHECK(cfg_load_text(&ca, t, strlen(t), "t", NULL, err, sizeof(err)) == 0);
	metrics_sync(o, &m);
	fd = connect_local(port);
	CHECK(exchange(fd, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp), 20) == 0);
	close(fd);
	/* disabled: the port is closed */
	cfg_init(&ca);
	metrics_sync(o, &m);
	fflush(o);
	CHECK(strstr(log, "/metrics stopped") != NULL);
	CHECK(connect_local(port) < 0);
	fclose(o);
	metrics_stop();
}

static void test_health(void)
{
	test_recovery();
	test_recovery_blocked();
	test_recovery_events();
	test_rt_gpon();
	test_pon_reset();
	test_http_parse();
	test_metrics_render();
	test_metrics_socket();
}
