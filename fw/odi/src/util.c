/* Paths, atomic writes, time; see util.h. */
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char paths[P_NPATHS][128];

#ifdef ODI_FAKE_HW
void odi_path_reset(void)
{
	memset(paths, 0, sizeof(paths));
}
#endif

const char *odi_path(int which)
{
	char (*p)[128] = paths;
	static const char *const name[P_NPATHS] = {
		[P_STARTUP] = "odi.toml",
		[P_STARTUP_PREV] = "odi.toml.prev",
		[P_MARKER] = "odi.confirm",
		[P_APPLIED] = "applied.toml",
		[P_PENDING] = "pending.toml",
		[P_ROLLBACK] = "rollback.toml",
		[P_STATE] = "confirm",
		[P_LOCK] = "lock",
		[P_AUTHKEYS] = "authorized_keys",
		[P_REBOOTREQ] = "reboot-required",
		[P_REBOOTREQ_PREV] = "reboot-required.prev",
		[P_XML_HS] = "lastgood_hs.xml",
		[P_XML_CS] = "lastgood.xml",
		[P_STARTUP_RST] = "odi.toml.rst2dfl",
		[P_HOSTKEY] = "dropbear_ed25519_host_key",
		[P_OMCI_MIB] = "omci_mib.cfg",
		[P_OMCI_OPT] = "omci_custom_opt.conf",
		[P_DAEMONPID] = "daemon.pid",
		[P_FLASHSET] = "flash-set",
		[P_CFGFAIL] = "config-unmounted",
		[P_GUARD] = "trial-guard",
		[P_INITDONE] = "init-done",
		[P_LOGRING] = "log",
		[P_TIME] = "time",
		[P_CLOCK] = "odi.clock",
		[P_OMCIOUT] = "omci-out",
		[P_RESOLV] = "resolv.conf",
		[P_RECOVERY] = "pon-recovery",
		[P_L2CHIP] = "l2-chip",
		[P_BOOTS] = "odi.boots",
		[P_SAFE] = "safe-mode",
		[P_RGLAN] = "rg-lan",
		[P_ARPFAIL] = "arp-copy-fails",
		[P_BRREADD] = "br0-readds",
		[P_L2RULES] = "omci-l2-rules",
		[P_SFPAPP] = "sfp-app",
	};
	const char *dir;
	int n;

	if (p[which][0])
		return p[which];
	if (which == P_BAKED_KEYS) {
		dir = getenv("ODI_BAKED_KEYS");
		snprintf(p[which], sizeof(p[which]), "%s", dir ? dir : "/etc/odi/authorized_keys");
		return p[which];
	}
	if (which == P_CFGDIR || which == P_STARTUP || which == P_STARTUP_PREV || which == P_MARKER ||
	    which == P_XML_HS || which == P_XML_CS || which == P_STARTUP_RST || which == P_HOSTKEY ||
	    which == P_OMCI_MIB || which == P_OMCI_OPT || which == P_CLOCK || which == P_BOOTS) {
		dir = getenv("ODI_CONFIG_DIR");
		if (!dir)
			dir = "/var/config";
	} else {
		dir = getenv("ODI_RUN_DIR");
		if (!dir)
			dir = "/var/run/odi";
	}
	if (which == P_CFGDIR || which == P_RUNDIR)
		n = snprintf(p[which], sizeof(p[which]), "%s", dir);
	else
		n = snprintf(p[which], sizeof(p[which]), "%s/%s", dir, name[which]);
	if (n < 0 || (size_t)n >= sizeof(p[which])) {
		/* a cut path names another file: never use it */
		fprintf(stderr, "odi: path too long (%zu bytes at most): %s\n",
			sizeof(p[which]) - 1, dir);
		exit(2);
	}
	return p[which];
}

static int same_content(const char *path, const char *data, size_t len)
{
	char buf[1024];
	size_t off = 0;
	ssize_t n;
	int fd = open(path, O_RDONLY), same = 1;

	if (fd < 0)
		return 0;
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		if (off + (size_t)n > len || memcmp(buf, data + off, (size_t)n)) {
			same = 0;
			break;
		}
		off += (size_t)n;
	}
	close(fd);
	return same && n == 0 && off == len;
}

int atomic_write(const char *path, const char *data, size_t len)
{
	char tmp[160], dir[160], *slash;
	size_t off = 0;
	int fd, e;

	if (same_content(path, data, len))
		return 1;
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return -1;
	while (off < len) {
		ssize_t n = write(fd, data + off, len - off);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			goto fail;
		}
		off += (size_t)n;
	}
	if (fsync(fd) < 0)
		goto fail;
	if (close(fd) < 0) {
		fd = -1;
		goto fail;
	}
	fd = -1;
	if (rename(tmp, path) < 0)
		goto fail;
	snprintf(dir, sizeof(dir), "%s", path);
	if ((slash = strrchr(dir, '/')))
		*slash = 0;
	else
		snprintf(dir, sizeof(dir), ".");
	if ((fd = open(dir, O_RDONLY)) >= 0) {
		fsync(fd);
		close(fd);
	}
	return 0;
fail:
	e = errno;
	if (fd >= 0)
		close(fd);
	unlink(tmp);
	errno = e;
	return -1;
}

long long str_num(const char *s, long long lo, long long hi)
{
	long long v;

	errno = 0;
	v = strtoll(s, NULL, 10);
	if (errno == ERANGE)
		v = v < 0 ? lo : hi;
	return v < lo ? lo : v > hi ? hi : v;
}

void stock_base(const char *version_file, char *out, size_t cap)
{
	const char *p = version_file + strspn(version_file, " \t\r\n");
	size_t n = strcspn(p, " \t\r\n");

	if (!cap)
		return;
	if (!n) {
		p = "unknown";
		n = strlen(p);
	}
	if (n > cap - 1)
		n = cap - 1;
	memcpy(out, p, n);
	out[n] = 0;
}

int mtd_line(const char *line, int *idx, unsigned long *size, const char **name)
{
	const char *p = line + 3;
	char *end;
	long n;

	if (strncmp(line, "mtd", 3) || *p < '0' || *p > '9')
		return -1;
	errno = 0;
	n = strtol(p, &end, 10);
	if (errno || n > 4096 || *end != ':')
		return -1;
	p = end + 1;
	while (*p == ' ')
		p++;
	errno = 0;
	*size = strtoul(p, &end, 16);
	if (errno || end == p || !(*name = strchr(end, '"')))
		return -1;
	*idx = (int)n; /* 0..4096 */
	return 0;
}

int ensure_dir(const char *path)
{
	if (mkdir(path, 0700) < 0 && errno != EEXIST)
		return -1;
	return 0;
}

long long mono_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec;
}

void fmt_time(long long sec, int style, char *buf, size_t cap)
{
	static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
	time_t s = (time_t)sec;
	struct tm tm;

	if (!gmtime_r(&s, &tm))
		memset(&tm, 0, sizeof(tm));
	if (style == TF_BSD)
		snprintf(buf, cap, "%.3s %2d %02d:%02d:%02d", mon + (ptrdiff_t)3 * (tm.tm_mon % 12),
			 tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
	else
		snprintf(buf, cap, "%04d-%02d-%02d%c%02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
			 tm.tm_mday, style == TF_ISO ? 'T' : ' ', tm.tm_hour, tm.tm_min, tm.tm_sec);
}

void fmt_secs(long long us, int sign, char *buf, size_t cap)
{
	unsigned long long a = us < 0 ? 0ULL - (unsigned long long)us : (unsigned long long)us;

	snprintf(buf, cap, "%s%llu.%06llu",
		 us < 0 ? "-"
		 : sign ? "+"
			: "",
		 a / 1000000, a % 1000000);
}

long long mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void rand_bytes(void *buf, size_t n)
{
	static unsigned long long x;
	unsigned char *b = buf;
	size_t got = 0;
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

	if (fd >= 0) {
		ssize_t r;

		while (got < n && ((r = read(fd, b + got, n - got)) > 0 || (r < 0 && errno == EINTR)))
			if (r > 0)
				got += (size_t)r;
		close(fd);
	}
	if (got == n)
		return;
	if (!x) {
		struct timespec ts;

		clock_gettime(CLOCK_MONOTONIC, &ts);
		x = (unsigned long long)ts.tv_nsec ^ ((unsigned long long)getpid() << 32) ^
		    (unsigned long long)ts.tv_sec;
	}
	for (; got < n; got++) { /* xorshift64*, only without /dev/urandom */
		x ^= x >> 12;
		x ^= x << 25;
		x ^= x >> 27;
		b[got] = (unsigned char)((x * 2685821657736338717ULL) >> 56);
	}
}

const char *sys_path(int which)
{
	static const char *const env[] = { "ODI_DEVLOG", "ODI_PROCKMSG", "ODI_DEVKMSG" };
#ifdef ODI_FAKE_HW
	static const char *const def[] = { "dev-log", "proc-kmsg", "dev-kmsg" };
	static char p[3][160];
#else
	static const char *const def[] = { "/dev/log", "/proc/kmsg", "/dev/kmsg" };
#endif
	const char *e = getenv(env[which]);

	if (e)
		return e;
#ifdef ODI_FAKE_HW
	snprintf(p[which], sizeof(p[which]), "%s/%s", odi_path(P_RUNDIR), def[which]);
	return p[which];
#else
	return def[which];
#endif
}

void kmsg_line(int level, const char *fmt, ...)
{
	const char *path = sys_path(SP_DEVKMSG);
	char line[512];
	va_list ap;
	int n, fd;

	n = snprintf(line, sizeof(line), "<%d>", level & 7);
	va_start(ap, fmt);
	vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
	va_end(ap);
	n = (int)strlen(line);
	if (line[n - 1] != '\n' && n < (int)sizeof(line) - 1)
		line[n++] = '\n';
#ifdef ODI_FAKE_HW
	fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC | O_CREAT, 0600); /* a file in tests */
#else
	fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOCTTY);
#endif
	if (fd < 0)
		return;
	if (write(fd, line, (size_t)n) < 0) {
		/* nothing else to tell it to */
	}
	close(fd);
}

static int hexval(char c)
{
	return c >= '0' && c <= '9'   ? c - '0'
	       : c >= 'a' && c <= 'f' ? c - 'a' + 10
	       : c >= 'A' && c <= 'F' ? c - 'A' + 10
				      : -1;
}

int parse_mac(const char *s, unsigned char m[6])
{
	int k;

	for (k = 0; k < 6; k++, s += 3) {
		int hi = hexval(s[0]), lo = hi < 0 ? -1 : hexval(s[1]);

		if (lo < 0 || s[2] != (k < 5 ? ':' : 0))
			return -1;
		m[k] = (unsigned char)(hi << 4 | lo);
	}
	return 0;
}
