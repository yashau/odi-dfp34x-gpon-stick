/* Clock state, fake-hwclock and the reboot path; see clock.h. */
#include "clock.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

static const char *const tsname[] = { "unsynced", "restored", "synced" };

const char *tstate_name(int st)
{
	return st >= TS_UNSYNCED && st <= TS_SYNCED ? tsname[st] : "?";
}

void tstate_load(struct tstate *t)
{
	char line[128];
	FILE *f = fopen(odi_path(P_TIME), "r");
	int k;

	memset(t, 0, sizeof(*t));
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		char *v = strchr(line, '=');

		if (!v)
			continue;
		*v++ = 0;
		v[strcspn(v, "\n")] = 0;
		if (!strcmp(line, "state")) {
			for (k = TS_UNSYNCED; k <= TS_SYNCED; k++)
				if (!strcmp(v, tsname[k]))
					t->st = k;
		} else if (!strcmp(line, "restored")) {
			t->restored = str_num(v, LLONG_MIN, LLONG_MAX);
		} else if (!strcmp(line, "server")) {
			snprintf(t->server, sizeof(t->server), "%s", v);
		} else if (!strcmp(line, "addr")) {
			snprintf(t->addr, sizeof(t->addr), "%s", v);
		} else if (!strcmp(line, "offset_us")) {
			t->offset_us = str_num(v, LLONG_MIN, LLONG_MAX);
		} else if (!strcmp(line, "stepped")) {
			t->stepped = (int)str_num(v, 0, INT_MAX);
		} else if (!strcmp(line, "sync_real")) {
			t->sync_real = str_num(v, LLONG_MIN, LLONG_MAX);
		} else if (!strcmp(line, "sync_mono")) {
			t->sync_mono = str_num(v, LLONG_MIN, LLONG_MAX);
		} else if (!strcmp(line, "next_mono")) {
			t->next_mono = str_num(v, LLONG_MIN, LLONG_MAX);
		} else if (!strcmp(line, "fails")) {
			t->fails = (int)str_num(v, 0, INT_MAX);
		} else if (!strcmp(line, "err")) {
			snprintf(t->err, sizeof(t->err), "%s", v);
		}
	}
	fclose(f);
}

int tstate_save(const struct tstate *t)
{
	char b[512];
	int n = snprintf(b, sizeof(b),
			 "state=%s\nrestored=%lld\nserver=%s\naddr=%s\noffset_us=%lld\nstepped=%d\n"
			 "sync_real=%lld\nsync_mono=%lld\nnext_mono=%lld\nfails=%d\nerr=%s\n",
			 tstate_name(t->st), t->restored, t->server, t->addr, t->offset_us,
			 t->stepped, t->sync_real, t->sync_mono, t->next_mono, t->fails, t->err);

	if (ensure_dir(odi_path(P_RUNDIR)))
		return -1;
	return atomic_write(odi_path(P_TIME), b, (size_t)n) < 0 ? -1 : 0;
}

int clock_should_save(int st, long long now, long long saved, int periodic)
{
	if (st == TS_UNSYNCED || now < CLOCK_MIN || now > CLOCK_MAX)
		return 0; /* the clock is still 1970 plus uptime */
	if (!periodic)
		return now != saved;
	if (saved < 0 || now - saved >= CLOCK_SAVE_EVERY)
		return 1;
	/* the file is ahead of the real time: correct it once */
	return st == TS_SYNCED && now < saved;
}

long long clock_saved(void)
{
	char b[32], *end;
	FILE *f = fopen(odi_path(P_CLOCK), "r");
	long long v;
	size_t n;

	if (!f)
		return -1;
	n = fread(b, 1, sizeof(b) - 1, f);
	fclose(f);
	b[n] = 0;
	v = strtoll(b, &end, 10);
	if (end == b || (*end && *end != '\n') || v < CLOCK_MIN || v > CLOCK_MAX)
		return -1;
	return v;
}

int clock_save(const struct hw *h, int periodic)
{
	struct tstate t;
	long long now = h->clock_now(h->ctx) / 1000000;
	char b[24];
	int n;

	tstate_load(&t);
	if (!clock_should_save(t.st, now, clock_saved(), periodic))
		return 0;
	if (access(odi_path(P_CFGFAIL), F_OK) == 0)
		return 0; /* /var/config is not mounted: it is a RAM directory */
	n = snprintf(b, sizeof(b), "%lld\n", now);
	return atomic_write(odi_path(P_CLOCK), b, (size_t)n) < 0 ? -1 : 1;
}

void fmt_utc(long long sec, char *buf, size_t cap)
{
	fmt_time(sec, TF_DATE, buf, cap);
}

int clock_restore(const struct hw *h, FILE *o)
{
	struct tstate t;
	long long saved = clock_saved(), now = h->clock_now(h->ctx);
	char d[32];
	int rc;

	memset(&t, 0, sizeof(t));
	if (saved < 0) {
		fprintf(o, "odi init:   no saved time: the clock starts at 1970 until NTP syncs\n");
		tstate_save(&t);
		return 0;
	}
	fmt_utc(saved, d, sizeof(d));
	if (saved * 1000000 > now) {
		if ((rc = h->clock_step(h->ctx, saved * 1000000 - now))) {
			fprintf(o, "odi init:   setting the clock to %s failed: %s\n", d,
				strerror(-rc));
			tstate_save(&t);
			return 1;
		}
		fprintf(o, "odi init:   clock restored to %s UTC (not synced)\n", d);
	} else {
		fprintf(o, "odi init:   clock already past the saved %s UTC; kept\n", d);
	}
	t.st = TS_RESTORED;
	t.restored = saved;
	tstate_save(&t);
	return 0;
}

int sys_reboot(const struct hw *h)
{
	clock_save(h, 0);
	sync();
	return h->reboot(h->ctx);
}

static void ago(long long s, char *b, size_t cap)
{
	if (s < 120)
		snprintf(b, cap, "%lld s", s);
	else if (s < 7200)
		snprintf(b, cap, "%lld min", s / 60);
	else
		snprintf(b, cap, "%lld h", s / 3600);
}

int show_time(const struct hw *h, const struct cfg *c, FILE *o)
{
	struct tstate t;
	long long now = h->clock_now(h->ctx) / 1000000, mono = mono_now();
	char d[32], a[24], off[32];

	tstate_load(&t);
	fmt_utc(now, d, sizeof(d));
	fprintf(o, "%-12s%s UTC\n", "clock", d);
	if (t.st == TS_SYNCED) {
		fprintf(o, "%-12ssynced\n", "state");
	} else if (t.st == TS_RESTORED) {
		fmt_utc(t.restored, d, sizeof(d));
		fprintf(o, "%-12srestored, not synced (saved time %s UTC)\n", "state", d);
	} else {
		fprintf(o, "%-12snot synced: no RTC and no saved time, it started at 1970\n",
			"state");
	}
	if (!cfg_list_n(c, K("ntp.servers"))) {
		fprintf(o, "%-12soff (ntp.servers is empty)\n", "ntp");
		return 0;
	}
	if (t.sync_real) {
		fprintf(o, "%-12s%s (%s)\n", "server", t.server, t.addr);
		fmt_secs(t.offset_us, 1, off, sizeof(off));
		fprintf(o, "%-12s%s s, %s\n", "offset", off, t.stepped ? "stepped" : "slewed");
		fmt_utc(t.sync_real, d, sizeof(d));
		ago(mono - t.sync_mono, a, sizeof(a));
		fprintf(o, "%-12s%s UTC, %s ago\n", "last sync", d, a);
	} else {
		fprintf(o, "%-12snever\n", "last sync");
	}
	if (t.fails || t.err[0])
		fprintf(o, "%-12s%s (%d failed round%s)\n", "error", t.err[0] ? t.err : "?",
			t.fails, t.fails == 1 ? "" : "s");
	if (t.next_mono) {
		ago(t.next_mono > mono ? t.next_mono - mono : 0, a, sizeof(a));
		fprintf(o, "%-12sin %s\n", "next", a);
	}
	return 0;
}
