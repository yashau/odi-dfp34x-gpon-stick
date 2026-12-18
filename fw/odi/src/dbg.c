/* The debug build's persistent boot log; see dbg.h. Only built with
 * make DEBUG=1 (-DODI_DEBUG). */
#include "dbg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "ctl.h"
#include "hw.h"
#include "rtdrv.h"
#include "show.h"
#include "util.h"

#ifndef ODI_VERSION
#define ODI_VERSION "dev"
#endif

/* "<config dir>/odi-debug" or a file in it. */
static void dpath(char *b, size_t cap, const char *name)
{
	if (name)
		snprintf(b, cap, "%s/" DBG_DIR "/%s", odi_path(P_CFGDIR), name);
	else
		snprintf(b, cap, "%s/" DBG_DIR, odi_path(P_CFGDIR));
}

/* A file in the run directory (RAM). */
static void rpath(char *b, size_t cap, const char *name)
{
	snprintf(b, cap, "%s/%s", odi_path(P_RUNDIR), name);
}

/* This boot's log, from debug-boot in the run directory: 1 and *n set
 * when it is numbered, 0 when odi init found none this boot (debug-boot
 * holds 0), -1 when odi init has not decided yet (no debug-boot). */
static int boot_state(unsigned *n)
{
	char p[256], b[16];
	FILE *f;

	*n = 0;
	rpath(p, sizeof(p), "debug-boot");
	if (!(f = fopen(p, "r")))
		return -1;
	if (fgets(b, sizeof(b), f))
		*n = (unsigned)str_num(b, 0, 999999);
	fclose(f);
	return *n != 0;
}

static unsigned this_boot(void)
{
	unsigned n;

	(void)boot_state(&n);
	return n;
}

/* boot-<n>.log, snap-<n>.log, fast-<n>.log, link-<n>.log and a ring's
 * older file <kind>-<n>.log.1 (1), the same with .gz (2): *n set; 0 for
 * any other name. */
static int ring_name(const char *name, unsigned *n)
{
	const char *p = name + 5;
	unsigned long v = 0;

	if (strncmp(name, "boot-", 5) && strncmp(name, "snap-", 5) && strncmp(name, "fast-", 5) &&
	    strncmp(name, "link-", 5))
		return 0;
	if (*p < '0' || *p > '9')
		return 0;
	for (; *p >= '0' && *p <= '9'; p++)
		if ((v = v * 10 + (unsigned long)(*p - '0')) > 999999)
			return 0;
	*n = (unsigned)v;
	if (!strcmp(p, ".log") || !strcmp(p, ".log.1"))
		return 1;
	return !strcmp(p, ".log.gz") || !strcmp(p, ".log.1.gz") ? 2 : 0;
}

/* Bytes in regular files under odi-debug. With old (the ring, at boot):
 * the oldest ring boot in *old, and the earlier boots' plain logs counted
 * at an eighth of their size, as debug.sh is about to gzip them (the
 * snapshots repeat themselves line by line and pack to a tenth or less).
 * At a quarter, a full boot (56 KiB) would count 14 KiB and the next boot
 * would drop it before it is gzipped, losing the trial it recorded. An
 * estimate too low only costs this boot room: dbg_append's own total
 * keeps the true sizes. */
static unsigned long total_size(unsigned *old)
{
	char d[256];
	const struct dirent *e;
	struct stat st;
	unsigned long t = 0;
	unsigned n;
	int fd, ring;
	DIR *dir;

	dpath(d, sizeof(d), NULL);
	if (old)
		*old = 0;
	if (!(dir = opendir(d)))
		return 0;
	if ((fd = dirfd(dir)) < 0) {
		closedir(dir);
		return 0;
	}
	while ((e = readdir(dir))) {
		if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode))
			continue;
		if (old && (ring = ring_name(e->d_name, &n))) {
			t += (unsigned long)st.st_size / (ring == 1 ? 8 : 1);
			if (!*old || n < *old)
				*old = n;
			continue;
		}
		t += (unsigned long)st.st_size;
	}
	closedir(dir);
	return t;
}

/* Free bytes in the config partition. ODI_DEBUG_FREE stands in for it
 * in the host tests. */
static unsigned long long free_bytes(void)
{
	struct statvfs v;

#ifdef ODI_FAKE_HW
	const char *e = getenv("ODI_DEBUG_FREE");

	if (e)
		return (unsigned long long)str_num(e, 0, 1LL << 40);
#endif
	/* the partition's root: odi-debug may not exist yet */
	if (statvfs(odi_path(P_CFGDIR), &v))
		return 0;
	return (unsigned long long)v.f_bavail * v.f_frsize;
}

static void drop_boot(unsigned n)
{
	static const char *const kind[] = { "boot", "snap", "fast", "link" };
	static const char *const ext[] = { "", ".gz", ".1", ".1.gz" };
	char name[32], p[320];
	unsigned k;

	for (k = 0; k < 16; k++) {
		snprintf(name, sizeof(name), "%s-%u.log%s", kind[k / 4], n, ext[k % 4]);
		dpath(p, sizeof(p), name);
		unlink(p);
	}
}

static int write_all(int fd, const char *b, size_t n)
{
	ssize_t w;

	while (n) {
		if ((w = write(fd, b, n)) < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		b += w;
		n -= (size_t)w;
	}
	return 0;
}

static int append_raw(const char *path, const char *data, size_t len)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	int rc;

	if (fd < 0)
		return -1;
	rc = write_all(fd, data, len);
	if (!rc)
		rc = fsync(fd);
	if (close(fd) && !rc)
		rc = -1;
	return rc;
}

static const char *const kname[] = { "boot", "snap", "fast", "link" };
static const unsigned long kcap[] = { DBG_BOOT_MAX, DBG_SNAP_MAX, DBG_FAST_MAX, DBG_LINK_MAX };

/* Boot n's file of a kind: <kind>-<n>.log, or with old a ring's older
 * file, <kind>-<n>.log.1. */
static void kpath(char *b, size_t cap, int kind, unsigned n, int old)
{
	char name[32];

	snprintf(name, sizeof(name), "%s-%u.log%s", kname[kind], n, old ? ".1" : "");
	dpath(b, cap, name);
}

static unsigned long fsize(const char *path)
{
	struct stat st;

	return stat(path, &st) ? 0 : (unsigned long)st.st_size;
}

/* What a kind's files of boot n hold together. */
static unsigned long ksize(int kind, unsigned n)
{
	char p[320];
	unsigned long t;

	kpath(p, sizeof(p), kind, n, 0);
	t = fsize(p);
	if (kind != DBG_BOOT) {
		kpath(p, sizeof(p), kind, n, 1);
		t += fsize(p);
	}
	return t;
}

/* A stamped "debug: <what>, <len> bytes dropped" line into path, when it
 * fits in room. */
static void marker(const char *path, unsigned long room, const char *what, size_t len)
{
	char m[DBG_RESERVE];
	long long t = mono_ms();
	int k = snprintf(m, sizeof(m), "[%6lld.%03lld] debug: %s, %lu bytes dropped\n", t / 1000,
			 t % 1000, what, (unsigned long)len);

	if (k > 0 && (unsigned long)k <= room)
		(void)append_raw(path, m, (size_t)k);
}

/* A ring's append: into the newer file while it fits half the cap; else
 * (or first, when fresh) the newer file renamed over the older one and a
 * new one started. grow: what the ring may still grow by (its cap, the
 * total). */
static int ring_append(int kind, unsigned n, const char *data, size_t len, int fresh,
		       unsigned long grow)
{
	char p[320], o[320];
	unsigned long half = kcap[kind] / 2, cur, old;
	int turn;

	kpath(p, sizeof(p), kind, n, 0);
	kpath(o, sizeof(o), kind, n, 1);
	cur = fsize(p);
	old = fsize(o);
	if (len > half) /* never from odi debug-log: it reads at most 8 KiB */
		return 1;
	turn = cur && (fresh || cur + len > half);
	/* turning over grows the ring by len less what the older file
	 * held: short of room, turn over early */
	if (!turn && cur && len > grow)
		turn = 1;
	if (len > grow + (turn ? old : 0)) {
		marker(p, cur + DBG_RESERVE <= half && grow >= DBG_RESERVE ? DBG_RESERVE : 0,
		       "no room", len);
		return 1;
	}
	if (turn && rename(p, o))
		return -1;
	return append_raw(p, data, len) ? -1 : 0;
}

int dbg_append(int kind, const char *data, size_t len, int fresh)
{
	char p[320];
	unsigned long cap = kcap[kind], size, total, limit, room, keep = 0;
	unsigned n = this_boot();

	if (!n) {
		errno = ENOENT;
		return -1;
	}
	if (kind != DBG_BOOT) {
		/* boot-<n>.log's share: what it may still grow by under its
		 * own cap is not the snapshots' to take */
		size = ksize(DBG_BOOT, n);
		keep = size < DBG_BOOT_MAX ? DBG_BOOT_MAX - size : 0;
	}
	if (kind == DBG_SNAP || kind == DBG_FAST) {
		/* and link-<n>.log's: the state after the host link came up
		 * is not the earlier snapshots' to crowd out */
		size = ksize(DBG_LINK, n);
		keep += size < DBG_LINK_MAX ? DBG_LINK_MAX - size : 0;
	}
	total = total_size(NULL);
	/* what this kind may grow by under the total, less the shares */
	room = total >= DBG_TOTAL_MAX ? 0 : DBG_TOTAL_MAX - total;
	room = room > keep ? room - keep : 0;
	size = ksize(kind, n);
	if (size + room < cap)
		cap = size + room;
	/* never below the margin: stock's own files need the room, and a
	 * full JFFS2 is what stock "repairs" by erasing the partition */
	if (free_bytes() < DBG_FREE_MIN + len + DBG_RESERVE)
		return 1;
	if (kind != DBG_BOOT)
		return ring_append(kind, n, data, len, fresh, cap > size ? cap - size : 0);
	kpath(p, sizeof(p), kind, n, 0);
	limit = cap;
	if (limit >= DBG_RESERVE && size + len <= limit - DBG_RESERVE)
		return append_raw(p, data, len) ? -1 : 0;
	marker(p, limit > size ? limit - size : 0, "cap reached", len);
	return 1;
}

/* Boot lines before odi init decided: held in debug-pending (RAM),
 * dropped past DBG_PENDING_MAX. */
static int pending_append(const char *data, size_t len)
{
	char p[256];
	struct stat st;

	if (ensure_dir(odi_path(P_RUNDIR)))
		return -1;
	rpath(p, sizeof(p), "debug-pending");
	if (!stat(p, &st) && (unsigned long)st.st_size + len > DBG_PENDING_MAX)
		return 1;
	return append_raw(p, data, len) ? -1 : 0;
}

/* One stamped line for boot-<n>.log, or debug-pending before odi init
 * decided. 0, 1 dropped, -1 error or no log this boot. */
static int stamped(const char *line)
{
	char b[600];
	long long t = mono_ms();
	int k = snprintf(b, sizeof(b), "[%6lld.%03lld] %s\n", t / 1000, t % 1000, line);
	size_t len = k < 0 ? 0 : (size_t)k < sizeof(b) ? (size_t)k : sizeof(b) - 1;
	unsigned n;

	switch (boot_state(&n)) {
	case 1: return dbg_append(DBG_BOOT, b, len, 0);
	case 0: errno = ENOENT; return -1;
	default: return pending_append(b, len);
	}
}

void dbg_note(const char *fmt, ...)
{
	char b[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	(void)stamped(b);
}

void dbg_reboot(const char *why)
{
	long long t = mono_ms();

	dbg_note("reboot: %s at up %lld.%03lld s", why, t / 1000, t % 1000);
	sync();
}

/* odi init's lines before dbg_open(), stamped as they came. */
static char pre[4096];
static size_t pre_n;
static int opened;
/* the step being timed */
static char step[48];
static long long step_ms;
static unsigned step_bad;

/* debug-pending (rcS's lines before odi init decided) into boot-<n>.log. */
static void flush_pending(void)
{
	char p[256], b[DBG_PENDING_MAX];
	size_t n = 0;
	ssize_t r;
	int fd;

	rpath(p, sizeof(p), "debug-pending");
	if ((fd = open(p, O_RDONLY | O_CLOEXEC)) < 0)
		return;
	while (n < sizeof(b) && (r = read(fd, b + n, sizeof(b) - n)) != 0) {
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		n += (size_t)r;
	}
	close(fd);
	unlink(p);
	if (n)
		(void)dbg_append(DBG_BOOT, b, n, 0);
}

int dbg_open(void)
{
	char d[256], p[320], b[32];
	unsigned n = 0, old;
	FILE *f;
	int k;

	dpath(d, sizeof(d), NULL);
	if (free_bytes() < DBG_FREE_MIN + 4096) {
		kmsg_line(3, "odi: debug log off: under %u bytes free in %s", DBG_FREE_MIN + 4096,
			  odi_path(P_CFGDIR));
		errno = ENOSPC;
		return -1;
	}
	if (mkdir(d, 0755) && errno != EEXIST)
		return -1;
	dpath(p, sizeof(p), "seq");
	if ((f = fopen(p, "r"))) {
		if (fgets(b, sizeof(b), f))
			n = (unsigned)str_num(b, 0, 999998);
		fclose(f);
	}
	n++;
	k = snprintf(b, sizeof(b), "%u\n", n);
	if (atomic_write(p, b, (size_t)k) < 0)
		return -1;
	/* The ring: the last DBG_RING boots, this one included, and room for
	 * this one's boot log, link log and a snapshot log's worth under the
	 * total (snap and fast share whatever else is left). At most a ring's worth of
	 * rounds plus one per boot number left over (an unlink that fails
	 * must not spin). */
	for (k = 0; k < 64; k++) {
		unsigned long t = total_size(&old);

		if (!old || old >= n ||
		    (old + DBG_RING > n &&
		     t + DBG_BOOT_MAX + DBG_LINK_MAX + DBG_SNAP_MAX <= DBG_TOTAL_MAX))
			break;
		drop_boot(old);
	}
	k = snprintf(b, sizeof(b), "%u\n", n);
	rpath(p, sizeof(p), "debug-boot");
	if (atomic_write(p, b, (size_t)k) < 0)
		return -1;
	opened = 1;
	dbg_note("odi-debug: boot %u, odi %s", n, ODI_VERSION);
	flush_pending();
	if (pre_n)
		(void)dbg_append(DBG_BOOT, pre, pre_n, 0);
	pre_n = 0;
	return 0;
}

void dbg_off(void)
{
	char p[256];

	rpath(p, sizeof(p), "debug-pending");
	unlink(p);
	rpath(p, sizeof(p), "debug-boot");
	(void)atomic_write(p, "0\n", 2);
}

static int problem(const char *s)
{
	return strstr(s, "failed") || strstr(s, "NOT ") || strstr(s, "SAFE MODE") ||
	       strstr(s, "CRIT");
}

static void line_out(const char *line)
{
	char b[600];
	long long t;
	int k;

	if (opened) {
		stamped(line);
		return;
	}
	t = mono_ms();
	k = snprintf(b, sizeof(b), "[%6lld.%03lld] %s\n", t / 1000, t % 1000, line);
	if (k > 0 && pre_n + (size_t)k <= sizeof(pre)) {
		memcpy(pre + pre_n, b, (size_t)k);
		pre_n += (size_t)k;
	}
}

void dbg_init_line(const char *line)
{
	static const char hdr[] = "odi init: ";
	char b[128];
	long long now = mono_ms();

	if (!strncmp(line, hdr, sizeof(hdr) - 1) && line[sizeof(hdr) - 1] != ' ') {
		if (step[0]) {
			snprintf(b, sizeof(b), "debug: step '%s' took %lld ms, %u problem line%s",
				 step, now - step_ms, step_bad, step_bad == 1 ? "" : "s");
			line_out(b);
		}
		snprintf(step, sizeof(step), "%s", line + sizeof(hdr) - 1);
		step_ms = now;
		step_bad = 0;
	} else if (problem(line)) {
		step_bad++;
	}
	line_out(line);
}

int dbg_skip_rg(void)
{
	char p[320];
	struct stat st;

	dpath(p, sizeof(p), "skip-rg");
	return stat(p, &st) == 0;
}

#define DEBUG_LOG_USAGE "usage: odi debug-log [--fresh] boot|snap|fast|link [text...]"

int cmd_debug_log(int argc, char **argv)
{
	static char in[8192];
	char line[512];
	size_t n = 0, o;
	ssize_t r;
	unsigned b;
	int kind, k, i, state, bad = 0, fresh = 0;

	if (argc > 0 && !strcmp(argv[0], "--fresh")) {
		fresh = 1;
		argc--;
		argv++;
	}
	if (argc < 1)
		return err1(DEBUG_LOG_USAGE) + 1;
	if (!strcmp(argv[0], "boot"))
		kind = DBG_BOOT;
	else if (!strcmp(argv[0], "snap"))
		kind = DBG_SNAP;
	else if (!strcmp(argv[0], "fast"))
		kind = DBG_FAST;
	else if (!strcmp(argv[0], "link"))
		kind = DBG_LINK;
	else
		return err1(DEBUG_LOG_USAGE) + 1;
	if (fresh && kind == DBG_BOOT)
		return err1(DEBUG_LOG_USAGE) + 1;
	state = boot_state(&b);
	if (state == 0 || (state < 0 && kind != DBG_BOOT))
		return err1("debug-log: no debug log this boot");
	if (argc > 1) {
		line[0] = 0;
		for (i = 1, o = 0; i < argc && o < sizeof(line) - 1; i++) {
			k = snprintf(line + o, sizeof(line) - o, "%s%s", i > 1 ? " " : "", argv[i]);
			if (k < 0)
				break;
			o += (size_t)k;
		}
		return stamped(line) < 0;
	}
	while (n < sizeof(in) && (r = read(0, in + n, sizeof(in) - n)) != 0) {
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return err1("debug-log: stdin: %s", strerror(errno));
		}
		n += (size_t)r;
	}
	if (kind != DBG_BOOT)
		return dbg_append(kind, in, n, fresh) < 0;
	for (o = 0; o < n;) {
		for (k = 0; o < n && in[o] != '\n'; o++)
			if ((size_t)k < sizeof(line) - 1)
				line[k++] = in[o];
		line[k] = 0;
		o++;
		bad |= stamped(line) < 0;
	}
	return bad;
}

static const char *rterr(int rc)
{
	static char b[48];

	return rt_strerr(rc, b, sizeof(b));
}

/* "pon O5 sd=1 sync=1 alarms=none rx=-21.90dBm" */
static void probe_state(const struct rtio *rt)
{
	uint32_t st, mode, sd, sync, a;
	uint8_t raw[24];
	char why[64];
	double v;
	int t, any = 0, rc, up;

	if ((rc = rt_pon_status(rt, &st)))
		printf("pon ?(%s)", rterr(rc));
	else
		printf("pon %s", st < 8 ? rt_pon_state_names[st] : "?");
	if ((rc = rt_link(rt, &mode, &sd, &sync)))
		printf(" link=?(%s)", rterr(rc));
	else
		printf(" sd=%u sync=%u", sd, sync);
	printf(" alarms=");
	for (t = 1; t < 8; t++)
		if (!rt_alarm(rt, t, &a) && a)
			printf("%s%s", any++ ? "," : "", rt_alarm_names[t]);
	if (!any)
		printf("none");
	if (rt_trcv(rt, RT_TRCV_RXPWR, raw) || rt_trcv_value(RT_TRCV_RXPWR, raw, &v))
		printf(" rx=?\n");
	else
		printf(" rx=%.2fdBm\n", v);
	up = rt_host_link(rt, why, sizeof(why));
	printf("host %s (%s)\n", up ? "up" : "down", why);
}

/* Storm control, the meters it uses and the ports' MIB counters. */
static void probe_switch(const struct rtio *rt)
{
	static const struct {
		int port;
		const char *name;
	} pt[] = { { RT_PORT_LAN, "lan" }, { RT_PORT_PON, "pon" }, { RT_PORT_CPU, "cpu" } };
	static const char *const sname[] = { "uc", "umc", "mc", "bc" };
	/* ifInUcastPkts, ifInMulticastPkts, ifInBroadcastPkts, ifInDiscards,
	 * ifOutUcastPkts, ifOutMulticastPkts, ifOutBroadcastPkts,
	 * ifOutDiscards, etherStatsDropEvents, dot1dTpPortInDiscards */
	static const int mib[] = { 1, 2, 3, 4, 7, 8, 9, 6, 26, 11 };
	static const char *const mname[] = { "inU",  "inM",  "inB",  "inD",  "outU",
					     "outM", "outB", "outD", "drop", "tpD" };
	uint8_t b[RT_BUF_MAX], en[RT_STORM_NTYPES];
	uint32_t used[3 * 4], rate, ifg;
	unsigned nused = 0, p, t, k;
	uint64_t v;
	int rc;

	if ((rc = rt_storm_en_get(rt, en)))
		printf("storm en ?(%s)\n", rterr(rc));
	else
		printf("storm en uc=%u umc=%u mc=%u bc=%u dhcp=%u arp=%u igmp=%u\n", en[0], en[1],
		       en[2], en[3], en[4], en[5], en[6]);
	for (p = 0; p < 3; p++) {
		printf("storm %s", pt[p].name);
		for (t = 0; t < 4; t++) {
			uint32_t e, m;

			rt_enc_storm_port_get(b, pt[p].port, (int)t);
			if (rt_do_get(rt, RT_STORM_PORT_GET, b)) {
				printf(" %s=?", sname[t]);
				continue;
			}
			e = rt_dec_storm_port(b);
			rt_enc_storm_idx_get(b, pt[p].port, (int)t);
			if (rt_do_get(rt, RT_STORM_IDX_GET, b)) {
				printf(" %s=%u/m?", sname[t], e);
				continue;
			}
			m = rt_dec_storm_idx(b);
			printf(" %s=%u/m%u", sname[t], e, m);
			for (k = 0; k < nused && used[k] != m; k++)
				;
			if (e && k == nused && nused < sizeof(used) / sizeof(used[0]))
				used[nused++] = m;
		}
		printf("\n");
	}
	for (k = 0; k < nused; k++) {
		const char *mode;

		rt_enc_meter_get(b, (int)used[k]);
		if ((rc = rt_do_get(rt, RT_METER_GET, b))) {
			printf("meter %u ?(%s)\n", used[k], rterr(rc));
			continue;
		}
		rt_dec_meter(b, &rate, &ifg);
		rt_enc_meter_mode_get(b, (int)used[k]);
		mode = rt_do_get(rt, RT_METER_MODE_GET, b) ? "?"
		       : rt_dec_meter_mode(b)              ? "pps"
							   : "bits";
		printf("meter %u rate=%u ifg=%u mode=%s\n", used[k], rate, ifg, mode);
	}
	for (p = 0; p < 3; p++) {
		printf("mib %s", pt[p].name);
		for (k = 0; k < sizeof(mib) / sizeof(mib[0]); k++) {
			if (rt_stat(rt, pt[p].port, mib[k], &v))
				printf(" %s=?", mname[k]);
			else
				printf(" %s=%llu", mname[k], (unsigned long long)v);
		}
		printf("\n");
	}
}

int cmd_debug_probe(int argc, char **argv)
{
	struct hw_ro ro = hw_readonly(odi_hw());

	if (argc != 1 || (strcmp(argv[0], "state") && strcmp(argv[0], "switch")))
		return err1("usage: odi debug-probe state|switch") + 1;
	if (!strcmp(argv[0], "state"))
		probe_state(&ro.rt);
	else {
		probe_switch(&ro.rt);
		probe_bridge(&ro, stdout);
	}
	return fflush(stdout) != 0;
}
