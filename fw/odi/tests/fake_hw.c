/* Host fake of struct hw: serves RTDRV gets from fixed values, records
 * every set/write/restart/reboot. Used by the unit tests and linked
 * into odi-host for the CLI tests (ODI_FAKE_LOG names a log file). */
#include "fake_hw.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/ubootenv.h"

struct fake fake;

static void logf_(const char *fmt, const char *a, const char *b)
{
	const char *path = getenv("ODI_FAKE_LOG");
	FILE *f;

	if (fake.nlog < FAKE_MAXLOG)
		snprintf(fake.log[fake.nlog++], sizeof(fake.log[0]), fmt, a, b);
	if (path && (f = fopen(path, "a"))) {
		fprintf(f, fmt, a, b);
		fputc('\n', f);
		fclose(f);
	}
}

static int fk_get(void *ctx, int opt, void *vbuf, unsigned len)
{
	uint8_t *b = vbuf;
	int k;

	(void)ctx;
	fake.ngets++;
	for (k = 0; k < RT_NCALLS; k++)
		if (rt_calls[k].dir == 'g' && rt_calls[k].opt == opt)
			break;
	if (k == RT_NCALLS || rt_calls[k].len != len)
		return -EINVAL;
	switch (k) {
	case RT_PON_STATUS: rt_put32(b, 5); break;
	case RT_ALARM: rt_put32(b + 4, rt_be32(b) == 5 ? 1 : 0); break; /* SD raised */
	case RT_SERIAL: memcpy(b, "ABCD\x12\x34\x56\x78", 8); break;
	case RT_PON_MODE: rt_put32(b + 0x40, 1); break;
	case RT_LINK: rt_put32(b + 0x44, 1); rt_put32(b + 0x48, 1); break;
	case RT_TRCV:
		switch (rt_be32(b + 0x24)) {
		case RT_TRCV_VENDOR: memcpy(b + 0x28, "VENDOR NAME     ", 16); break;
		case RT_TRCV_TEMP: b[0x28] = 0x2d; b[0x29] = 0x80; break;   /* 45.5 C */
		case RT_TRCV_VOLT: b[0x28] = 0x80; b[0x29] = 0xe8; break;   /* 3.3 V */
		case RT_TRCV_BIAS: b[0x28] = 0x1b; b[0x29] = 0x58; break;   /* 14 mA */
		case RT_TRCV_TXPWR: b[0x28] = 0x4e; b[0x29] = 0x20; break;  /* 2 mW: 3.01 dBm */
		case RT_TRCV_RXPWR: b[0x28] = 0x00; b[0x29] = 0x64; break;  /* 10 uW: -20 dBm */
		}
		break;
	case RT_STAT_GET: {
		uint64_t v = ((uint64_t)rt_be32(b) << 32) + 1000 * rt_be32(b) + rt_be32(b + 0x20);

		rt_put32(b + 0x10, (uint32_t)(v >> 32));
		rt_put32(b + 0x14, (uint32_t)v);
		break;
	}
	case RT_PVID_GET: rt_put32(b + 0x44, 1); break;
	case RT_METER_GET: rt_put32(b + 4, 1000); break;
	case RT_METER_MODE_GET: rt_put32(b + 0x34, 1); break;
	case RT_STORM_PORT_GET: rt_put32(b + 0xc, 1); break;
	case RT_STORM_IDX_GET: rt_put32(b + 0x1c, 7); break;
	case RT_STORM_EN_GET: memcpy(b + 0x20, "\1\1\0\1\0\0\1", 7); break;
	case RT_MAXPKT_GET: rt_put32(b + 0x24c, 1536); break;
	case RT_DEVINFO: rt_put32(b + 0xb4, fake.meters ? fake.meters : 8); break;
	}
	return 0;
}

static int fk_set(void *ctx, int opt, const void *buf, unsigned len)
{
	char a[16], h[16];
	int k;

	(void)ctx;
	for (k = 0; k < RT_NCALLS; k++)
		if (rt_calls[k].dir == 's' && rt_calls[k].opt == opt)
			break;
	if (k == RT_NCALLS || rt_calls[k].len != len)
		return -EINVAL;
	if (fake.nsets < FAKE_MAXSETS) {
		fake.sets[fake.nsets].call = k;
		memcpy(fake.sets[fake.nsets].buf, buf, len);
		fake.nsets++;
	}
	snprintf(a, sizeof(a), "%d", opt);
	snprintf(h, sizeof(h), "%u", len);
	logf_("set %s len %s", a, h);
	return fake.set_rc;
}

static unsigned char envblob[1024];

static long fk_read_file(void *ctx, const char *path, char *buf, unsigned long cap)
{
	const char *s = NULL;
	size_t n;

	(void)ctx;
	if (!strcmp(path, "/proc/lan_sds/lan_sds_cfg"))
		s = "1\n";
	else if (!strcmp(path, "/proc/mtd"))
		s = "dev:    size   erasesize  name\n"
		    "mtd0: 00040000 00001000 \"boot\"\n"
		    "mtd1: 00000400 00001000 \"env\"\n";
	if (!strcmp(path, "/dev/mtd1")) {
		static const char vars[] = "bootdelay=1\0sw_active=0\0sw_commit=0\0sw_version0=V1\0";
		uint32_t c;

		memset(envblob, 0, sizeof(envblob));
		memcpy(envblob + 4, vars, sizeof(vars));
		c = crc32_ieee(envblob + 4, sizeof(envblob) - 4);
		envblob[0] = (unsigned char)c;
		envblob[1] = (unsigned char)(c >> 8);
		envblob[2] = (unsigned char)(c >> 16);
		envblob[3] = (unsigned char)(c >> 24);
		n = cap < sizeof(envblob) ? cap : sizeof(envblob);
		memcpy(buf, envblob, n);
		return (long)n;
	}
	if (!s)
		return -ENOENT;
	n = strlen(s) < cap ? strlen(s) : cap;
	memcpy(buf, s, n);
	return (long)n;
}

static int fk_write_proc(void *ctx, const char *path, const char *data)
{
	(void)ctx;
	logf_("write %s %s", path, data);
	return 0;
}

static int fk_mgmt_set(void *ctx, const struct mgmt *m, char *err, unsigned cap)
{
	char a[64], b[32];

	(void)ctx;
	snprintf(a, sizeof(a), "%lu.%lu.%lu.%lu/%d", m->addr >> 24, (m->addr >> 16) & 255,
		 (m->addr >> 8) & 255, m->addr & 255, m->prefix);
	snprintf(b, sizeof(b), "vlan %d old %d", m->vlan, m->old_vlan);
	logf_("mgmt %s %s", a, b);
	if (getenv("FAKE_MGMT_FAIL")) {
		snprintf(err, cap, "fake failure");
		return -1;
	}
	return 0;
}

static int fk_omci_restart(void *ctx, char *const argv[], char *err, unsigned cap)
{
	char line[512];
	size_t o = 0;
	int i;

	(void)ctx;
	(void)err;
	(void)cap;
	line[0] = 0;
	for (i = 0; argv[i] && o < sizeof(line) - 1; i++)
		o += (size_t)snprintf(line + o, sizeof(line) - o, "%s%s", i ? " " : "", argv[i]);
	logf_("omci_restart %s%s", line, "");
	fake.restarts++;
	return 0;
}

static int fk_find_pid(void *ctx, const char *comm)
{
	const char *e = getenv("FAKE_OMCI");

	(void)ctx;
	if (strcmp(comm, "omci_app"))
		return 0;
	if (e)
		return strcmp(e, "0") ? 1234 : 0;
	return fake.omci_down ? 0 : 1234;
}

static int fk_reboot(void *ctx)
{
	(void)ctx;
	logf_("reboot%s%s", "", "");
	fake.reboots++;
	return 0;
}

struct hw *fake_hw(void)
{
	static struct hw h;

	h.rt.ro.get = fk_get;
	h.rt.set = fk_set;
	h.read_file = fk_read_file;
	h.write_proc = fk_write_proc;
	h.mgmt_set = fk_mgmt_set;
	h.omci_restart = fk_omci_restart;
	h.find_pid = fk_find_pid;
	h.reboot = fk_reboot;
	return &h;
}

void fake_reset(void)
{
	memset(&fake, 0, sizeof(fake));
}

#ifdef ODI_FAKE_HW
struct hw *odi_hw(void)
{
	return fake_hw();
}
#endif
