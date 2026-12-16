/* The backup archive; see backup.h. */
#include "backup.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "md5.h"
#include "util.h"

const int bk_paths[BKF_N] = { P_STARTUP, P_HOSTKEY, P_XML_HS, P_XML_CS };

static char fbuf[BK_FILE_MAX + 1];

static int ferr(char *err, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int ferr(char *err, size_t cap, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(err, cap, fmt, ap);
	va_end(ap);
	return -1;
}

const char *bk_name(int f)
{
	const char *p = odi_path(bk_paths[f]), *s = strrchr(p, '/');

	return s ? s + 1 : p;
}

void bk_stage_path(const char *stage, int f, char *out, size_t cap)
{
	snprintf(out, cap, "%s/%s", stage, bk_name(f));
}

/* Out: written and hashed. */
static int emit(FILE *out, struct md5 *m, const void *p, size_t n)
{
	md5_update(m, p, n);
	return fwrite(p, 1, n, out) == n ? 0 : -1;
}

int bk_write(FILE *out, const char *created, char *err, size_t cap)
{
	struct md5 all, one;
	char line[160], hex[33];
	int f, n;

	md5_init(&all);
	n = snprintf(line, sizeof(line), "odi-backup %d\ncreated %s\n", BK_VERSION, created);
	if (emit(out, &all, line, (size_t)n))
		return ferr(err, cap, "write: %s", strerror(errno));
	for (f = 0; f < BKF_N; f++) {
		const char *p = odi_path(bk_paths[f]);
		FILE *in = fopen(p, "rb");
		size_t len;

		if (!in) {
			if (errno == ENOENT)
				continue;
			return ferr(err, cap, "%s: %s", p, strerror(errno));
		}
		len = fread(fbuf, 1, sizeof(fbuf), in);
		if (ferror(in) || len > BK_FILE_MAX) {
			fclose(in);
			return ferr(err, cap, "%s: %s", p,
				    len > BK_FILE_MAX ? "larger than 128 KiB" : strerror(errno));
		}
		fclose(in);
		md5_init(&one);
		md5_update(&one, fbuf, len);
		md5_hex(&one, hex);
		n = snprintf(line, sizeof(line), "file %s %zu %s\n", bk_name(f), len, hex);
		if (emit(out, &all, line, (size_t)n) || emit(out, &all, fbuf, len) ||
		    emit(out, &all, "\n", 1))
			return ferr(err, cap, "write: %s", strerror(errno));
	}
	md5_hex(&all, hex);
	if (fprintf(out, "end %s\n", hex) < 0 || fflush(out))
		return ferr(err, cap, "write: %s", strerror(errno));
	return 0;
}

/* One header line, hashed; 0, or -1 at EOF or if too long. */
static int get_line(FILE *in, struct md5 *m, char *line, size_t cap, int hash)
{
	size_t n;

	if (!fgets(line, (int)cap, in))
		return -1;
	n = strlen(line);
	if (!n || line[n - 1] != '\n')
		return -1;
	if (hash)
		md5_update(m, line, n);
	line[n - 1] = 0;
	return 0;
}

static int is_hex32(const char *s)
{
	int k;

	for (k = 0; k < 32; k++)
		if (!((s[k] >= '0' && s[k] <= '9') || (s[k] >= 'a' && s[k] <= 'f')))
			return 0;
	return s[32] == 0;
}

int bk_read(FILE *in, const char *stage, struct bk_info *info, char *err, size_t cap)
{
	struct md5 all, one;
	char line[200], hex[33], name[64], size[40], sum[40], path[300];
	unsigned long len;
	int f, v;

	memset(info, 0, sizeof(*info));
	md5_init(&all);
	if (get_line(in, &all, line, sizeof(line), 1) || strncmp(line, "odi-backup ", 11) ||
	    line[11] < '0' || line[11] > '9')
		return ferr(err, cap, "not an odi backup");
	v = (int)str_num(line + 11, 0, 1000000);
	if (v != BK_VERSION)
		return ferr(err, cap, "backup format %d; this odi reads %d", v, BK_VERSION);
	if (get_line(in, &all, line, sizeof(line), 1) || strncmp(line, "created ", 8))
		return ferr(err, cap, "damaged backup: no created line");
	snprintf(info->created, sizeof(info->created), "%s", line + 8);
	if (ensure_dir(stage))
		return ferr(err, cap, "%s: %s", stage, strerror(errno));
	for (;;) {
		char *end;

		if (get_line(in, &all, line, sizeof(line), 0))
			return ferr(err, cap, "damaged backup: it ends early");
		if (!strncmp(line, "end ", 4))
			break;
		md5_update(&all, line, strlen(line));
		md5_update(&all, "\n", 1);
		if (sscanf(line, "file %63s %39s %39s", name, size, sum) != 3 || !is_hex32(sum))
			return ferr(err, cap, "damaged backup: bad line \"%.60s\"", line);
		len = strtoul(size, &end, 10);
		if (*end)
			return ferr(err, cap, "damaged backup: bad line \"%.60s\"", line);
		for (f = 0; f < BKF_N && strcmp(name, bk_name(f)); f++)
			;
		if (f == BKF_N)
			return ferr(err, cap, "unknown file %s in the backup", name);
		if (info->have[f])
			return ferr(err, cap, "%s twice in the backup", name);
		if (len > BK_FILE_MAX)
			return ferr(err, cap, "%s: larger than 128 KiB", name);
		if (fread(fbuf, 1, len + 1, in) != len + 1 || fbuf[len] != '\n')
			return ferr(err, cap, "damaged backup: %s is cut short", name);
		md5_update(&all, fbuf, len + 1);
		md5_init(&one);
		md5_update(&one, fbuf, len);
		md5_hex(&one, hex);
		if (strcmp(hex, sum))
			return ferr(err, cap, "damaged backup: %s checksum %s, want %s", name, hex,
				    sum);
		bk_stage_path(stage, f, path, sizeof(path));
		if (atomic_write(path, fbuf, len) < 0)
			return ferr(err, cap, "%s: %s", path, strerror(errno));
		info->have[f] = 1;
	}
	md5_hex(&all, hex);
	if (!is_hex32(line + 4) || strcmp(hex, line + 4))
		return ferr(err, cap, "damaged backup: checksum %s, want %.32s", hex, line + 4);
	if (fgetc(in) != EOF)
		return ferr(err, cap, "damaged backup: data after the end line");
	if (!info->have[BKF_TOML])
		return ferr(err, cap, "the backup has no odi.toml");
	return 0;
}
