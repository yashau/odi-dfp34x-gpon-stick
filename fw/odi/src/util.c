/* Paths, atomic writes, time; see util.h. */
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

const char *odi_path(int which)
{
	static char p[P_NPATHS][128];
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
		[P_RECOVERY] = "pon-recovery",
		[P_L2CHIP] = "l2-chip",
	};
	const char *dir;

	if (p[which][0])
		return p[which];
	if (which == P_BAKED_KEYS) {
		dir = getenv("ODI_BAKED_KEYS");
		snprintf(p[which], sizeof(p[which]), "%s", dir ? dir : "/etc/odi/authorized_keys");
		return p[which];
	}
	if (which == P_CFGDIR || which == P_STARTUP || which == P_STARTUP_PREV ||
	    which == P_MARKER || which == P_XML_HS || which == P_XML_CS || which == P_STARTUP_RST ||
	    which == P_HOSTKEY || which == P_OMCI_MIB || which == P_OMCI_OPT) {
		dir = getenv("ODI_CONFIG_DIR");
		if (!dir)
			dir = "/var/config";
	} else {
		dir = getenv("ODI_RUN_DIR");
		if (!dir)
			dir = "/var/run/odi";
	}
	if (which == P_CFGDIR || which == P_RUNDIR)
		snprintf(p[which], sizeof(p[which]), "%s", dir);
	else
		snprintf(p[which], sizeof(p[which]), "%s/%s", dir, name[which]);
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
