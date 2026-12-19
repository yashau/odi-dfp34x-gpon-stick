/* Host fake of struct hw: serves RTDRV gets from fixed values, records
 * every set/write/restart/reboot. Used by the unit tests and linked
 * into odi-host for the CLI tests (ODI_FAKE_LOG names a log file). */
#include "fake_hw.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../src/l2hint.h"
#include "../src/omci.h"
#include "../src/ubootenv.h"
#include "../src/util.h"

struct fake fake;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void logf_(const char *fmt, ...)
{
	const char *path = getenv("ODI_FAKE_LOG");
	char line[sizeof(fake.log[0])];
	va_list ap;
	FILE *f;

	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	fake.nwrites++;
	if (fake.nlog < FAKE_MAXLOG)
		memcpy(fake.log[fake.nlog++], line, sizeof(line));
	if (path && (f = fopen(path, "a"))) {
		fprintf(f, "%s\n", line);
		fclose(f);
	}
}

static long root_file(const char *path, char *buf, unsigned long cap);

/* $FAKE_RG_FAIL=<wrapper name> fails every call of that RG wrapper;
 * <wrapper name>@<n> only its n-th call in this process (1 = the
 * first). */
static int rg_fail(int k)
{
	const char *f = getenv("FAKE_RG_FAIL");
	size_t len = strlen(rt_calls[k].name);
	unsigned nth = ++fake.rg_calls[k];

	if (!f || strncmp(f, rt_calls[k].name, len))
		return 0;
	if (!f[len])
		return 1;
	return f[len] == '@' && str_num(f + len + 1, 0, 1000000) == nth;
}

/* RG's interface table, as rtk_rg_lanInterface_add and
 * rtk_rg_interface_del keep it: an add whose IP version, MAC, port
 * masks, VLAN, priority and IVL match a live interface answers that
 * interface's index (RG adds the address to it as another subnet), any
 * other add takes the first free index, and a delete of an index that
 * holds no interface fails with RT_ERR_RG_INVALID_PARAM. It outlives
 * the process, as RG's does, until the run directory goes (a reboot):
 * $ODI_RUN_DIR/fake-rg-intf. */
#define FAKE_RG_INVALID_PARAM 0x10008
#define FAKE_RG_ENTRY_FULL 0x10009
static int rgif_loaded;

static int rgif_path(char *p, size_t cap)
{
	const char *d = getenv("ODI_RUN_DIR");

	if (!d)
		return -1;
	snprintf(p, cap, "%s/fake-rg-intf", d);
	return 0;
}

static void rgif_load(void)
{
	char p[512];
	FILE *f;

	if (rgif_loaded)
		return;
	rgif_loaded = 1;
	if (rgif_path(p, sizeof(p)) || !(f = fopen(p, "rb")))
		return;
	if (fread(fake.rgif, sizeof(fake.rgif), 1, f) != 1)
		memset(fake.rgif, 0, sizeof(fake.rgif));
	fclose(f);
}

static void rgif_save(void)
{
	char p[512];
	FILE *f;

	if (rgif_path(p, sizeof(p)) || !(f = fopen(p, "wb")))
		return;
	fwrite(fake.rgif, sizeof(fake.rgif), 1, f);
	fclose(f);
}

/* the fields lanInterface_add compares; the addresses and MTU are not */
static int rgif_same(const uint8_t *a, const uint8_t *b)
{
	static const struct {
		unsigned off, len;
	} f[] = { { 0, 4 },    { 4, 6 },    { 0x28, 4 }, { 0x2c, 4 },
		  { 0x30, 4 }, { 0x34, 8 }, { 0x40, 4 } };
	unsigned i;

	for (i = 0; i < sizeof(f) / sizeof(f[0]); i++)
		if (memcmp(a + f[i].off, b + f[i].off, f[i].len))
			return 0;
	return 1;
}

static int32_t rgif_add(const uint8_t *conf)
{
	int i, free_at = -1;

	rgif_load();
	for (i = 0; i < FAKE_RG_INTF; i++) {
		if (fake.rgif[i].valid && rgif_same(fake.rgif[i].conf, conf))
			return i;
		if (!fake.rgif[i].valid && free_at < 0)
			free_at = i;
	}
	if (free_at < 0)
		return -1;
	fake.rgif[free_at].valid = 1;
	memcpy(fake.rgif[free_at].conf, conf, RT_RG_LAN_CONF);
	rgif_save();
	return free_at;
}

static int rgif_del(int32_t idx)
{
	rgif_load();
	if (idx < 0 || idx >= FAKE_RG_INTF || !fake.rgif[idx].valid)
		return FAKE_RG_INVALID_PARAM;
	fake.rgif[idx].valid = 0;
	rgif_save();
	return 0;
}

/* An RG call that changes state ('r'): recorded like a set, logged as
 * its nonzero big-endian words (every other byte is zero, so the line
 * is the exact buffer). $FAKE_RG_FAIL fails it with an RT_ERR code. A
 * LAN interface gets its index from the fake interface table. */
static int fk_rg(int k, uint8_t *b)
{
	char line[640];
	unsigned o;
	int n = 0, rec = fake.nsets < FAKE_MAXSETS;

	if (rec) {
		fake.sets[fake.nsets].call = k;
		memcpy(fake.sets[fake.nsets].buf, b, rt_calls[k].len);
		fake.nsets++;
	}
	line[0] = 0;
	for (o = 0; o + 4 <= rt_calls[k].len; o += 4)
		if (rt_be32(b + o) && n < (int)sizeof(line) - 20)
			n += snprintf(line + n, sizeof(line) - (size_t)n, " @%x=%08x", o,
				      rt_be32(b + o));
	logf_("rg %s%s", rt_calls[k].name, line);
	/* $FAKE_ACL_ADD_FAILS=<n>: the first n ACL adds fail too. A failed
	 * ACL add is not in the table (fk_acl_find). */
	if (k == RT_RG_ACL_ADD &&
	    ++fake.acl_adds <=
		(getenv("FAKE_ACL_ADD_FAILS") ? str_num(getenv("FAKE_ACL_ADD_FAILS"), 0, 1000) : 0)) {
		fake.nsets -= rec;
		return 0x1003;
	}
	if (rg_fail(k)) {
		if (k == RT_RG_ACL_ADD)
			fake.nsets -= rec;
		return 0x1003;
	}
	if (k == RT_RG_ACL_ADD && rt_be32(b + 4) == 0x81 && rt_be32(b + 0xc) == 500)
		fake.trap_readded = 1;
	if (k == RT_RG_LAN_ADD) {
		int32_t idx = rgif_add(b);

		if (idx < 0)
			return FAKE_RG_ENTRY_FULL;
		rt_put32(b + RT_RG_LAN_CONF, (uint32_t)idx);
	}
	if (k == RT_RG_ACL_ADD)
		rt_put32(b + RT_RG_ACL_IDX, (uint32_t)++fake.rg_acl + 1);
	return 0;
}

/* aclFilterAndQos_find: index 0 is the management trap odi init adds
 * (the fake br0's MAC, action 4), index 1 the ARP copy it adds (LAN
 * port, ethertype 0x0806, action 4; $FAKE_ARP_GONE: not there); then
 * the ACLs this process added and did not delete, from index 2 in
 * order. Past the last, an RT_ERR code. fake.acl_gone 1 empties index
 * 0; 2 (or $FAKE_RG_ACL_GONE) the whole table. */
static int fk_acl_find(uint8_t *b)
{
	static const uint8_t mac[6] = { 0x00, 0xe0, 0x4c, 0x86, 0x70, 0x01 };
	int32_t want = (int32_t)rt_be32(b + RT_RG_ACL_IDX), at = 0;
	int i;

	if (fake.acl_gone == 2 || getenv("FAKE_RG_ACL_GONE") || want < 0)
		return 0x1003;
	if (fake.acl_gone == 3) {
		memset(b, 0, RT_RG_ACL_IDX);
		rt_put32(b + 0x04, RT_ACL_F_INGRESS_PORT);
		rt_put32(b + 0x10, 1);
		rt_put32(b + 0x154, RT_ACL_QOS);
		rt_put32(b + RT_RG_ACL_IDX, (uint32_t)INT32_MAX);
		return 0;
	}
	/* $FAKE_TRAP_GONE: index 0, odi init's trap, is gone (OMCI) */
	if (want == 0 && !fake.acl_gone && !getenv("FAKE_TRAP_GONE")) {
		memset(b, 0, RT_RG_ACL_IDX);
		rt_put32(b + 0x04, 0x81);
		rt_put32(b + 0x0c, 500);
		rt_put32(b + 0x10, 1);
		memcpy(b + 0x6a, mac, 6);
		memset(b + 0x11a, 0xff, 6);
		rt_put32(b + 0x154, 4);
		rt_put32(b + RT_RG_ACL_IDX, 0);
		return 0;
	}
	if (want <= 1 && !getenv("FAKE_ARP_GONE")) {
		memset(b, 0, RT_RG_ACL_IDX);
		rt_put32(b + 0x04, RT_ACL_F_INGRESS_PORT | RT_ACL_F_ETHERTYPE);
		rt_put32(b + 0x0c, 500);
		rt_put32(b + 0x10, 1);
		rt_put32(b + 0x34, 0x0806);
		rt_put32(b + 0x124, 0xffff);
		rt_put32(b + 0x154, 4);
		rt_put32(b + RT_RG_ACL_IDX, 1);
		return 0;
	}
	at = 1;
	for (i = 0; i < fake.nsets; i++) {
		if (fake.sets[i].call != RT_RG_ACL_ADD || ++at < want || fake.rg_dead[i])
			continue;
		memcpy(b, fake.sets[i].buf, RT_RG_ACL_IDX);
		rt_put32(b + RT_RG_ACL_IDX, (uint32_t)at);
		return 0;
	}
	return 0x1003;
}

/* The switch tables odi writes (L2 entries, ACL entries) outlive the
 * process, as the chip's do, until the run directory goes (a test's
 * fresh boot): $ODI_RUN_DIR/fake-switch. */
static int sw_loaded;

static int sw_path(char *p, size_t cap)
{
	const char *d = getenv("ODI_RUN_DIR");

	if (!d)
		return -1;
	snprintf(p, cap, "%s/fake-switch", d);
	return 0;
}

static void sw_load(void)
{
	char p[512];
	FILE *f;

	if (sw_loaded)
		return;
	sw_loaded = 1;
	if (sw_path(p, sizeof(p)) || !(f = fopen(p, "rb")))
		return;
	if (fread(&fake.nl2, sizeof(fake.nl2), 1, f) != 1 ||
	    fread(fake.l2, sizeof(fake.l2), 1, f) != 1 ||
	    fread(fake.hwacl, sizeof(fake.hwacl), 1, f) != 1 || fake.nl2 < 0 ||
	    fake.nl2 > (int)(sizeof(fake.l2) / sizeof(fake.l2[0]))) {
		fake.nl2 = 0;
		memset(fake.hwacl, 0, sizeof(fake.hwacl));
	}
	fclose(f);
}

static void sw_save(void)
{
	char p[512];
	FILE *f;

	if (sw_path(p, sizeof(p)) || !(f = fopen(p, "wb")))
		return;
	fwrite(&fake.nl2, sizeof(fake.nl2), 1, f);
	fwrite(fake.l2, sizeof(fake.l2), 1, f);
	fwrite(fake.hwacl, sizeof(fake.hwacl), 1, f);
	fclose(f);
}

/* The L2 table: what odi added ($FAKE_PIN_GONE: nothing stays), then
 * br0's MAC learnt in VLAN 1 (IVL) on the LAN port. */
static int fk_l2_get(uint8_t *b)
{
	struct rt_l2_ucast q;
	int i, ivl;

	sw_load();
	rt_dec_l2_addr(b, &q);
	ivl = (q.flags & RT_L2_IVL) != 0;
	for (i = 0; i < fake.nl2 && !getenv("FAKE_PIN_GONE"); i++) {
		if (memcmp(fake.l2[i].mac, q.mac, 6) || ((fake.l2[i].flags & RT_L2_IVL) != 0) != ivl ||
		    (ivl ? fake.l2[i].vid != q.vid : fake.l2[i].fid != q.fid))
			continue;
		rt_put32(b + RT_L2_UCAST + 0xc, fake.l2[i].fid);
		rt_put32(b + RT_L2_UCAST + 0x14, fake.l2[i].port);
		rt_put32(b + RT_L2_UCAST + 0x1c, fake.l2[i].flags);
		rt_put32(b + RT_L2_UCAST + 0x2c, 100 + (uint32_t)i);
		return 0;
	}
	if (!ivl || q.vid != 1)
		return -ENOENT;
	rt_put32(b + RT_L2_UCAST + 0x1c, RT_L2_IVL);
	rt_put32(b + RT_L2_UCAST + 0x2c, 37);
	return 0;
}

static void fk_l2_add(const uint8_t *b)
{
	struct rt_l2_ucast u;
	int i, ivl;

	sw_load();
	rt_dec_l2_addr(b, &u);
	ivl = (u.flags & RT_L2_IVL) != 0;
	logf_("l2 add vid %u fid %u port %u flags 0x%x", u.vid, u.fid, u.port, u.flags);
	for (i = 0; i < fake.nl2; i++)
		if (!memcmp(fake.l2[i].mac, u.mac, 6) &&
		    ((fake.l2[i].flags & RT_L2_IVL) != 0) == ivl &&
		    (ivl ? fake.l2[i].vid == u.vid : fake.l2[i].fid == u.fid))
			break;
	if (i == (int)(sizeof(fake.l2) / sizeof(fake.l2[0])))
		return;
	if (i == fake.nl2)
		fake.nl2++;
	memcpy(fake.l2[i].mac, u.mac, 6);
	fake.l2[i].vid = u.vid;
	fake.l2[i].fid = u.fid;
	fake.l2[i].port = u.port;
	fake.l2[i].flags = u.flags;
	sw_save();
}

/* The switch ACL: FAKE_ACLS entries, 0..3 and the top two RG's (valid),
 * the rest what was added; past the last an RT_ERR code.
 * $FAKE_ACL_GONE: what was added does not stay. */
static int fk_acl_get(uint8_t *b)
{
	unsigned idx = (unsigned)(b[RT_ACL_ENTRY] << 8 | b[RT_ACL_ENTRY + 1]);

	sw_load();
	if (idx >= FAKE_ACLS)
		return 0x1003;
	memset(b + RT_ACL_ENTRY, 0, 256);
	if (idx < 4 || idx >= FAKE_ACLS - 2) {
		rt_put32(b + RT_ACL_ENTRY + 0x84, 1u << RT_PORT_PON);
		rt_put32(b + RT_ACL_ENTRY + 0xfc, 1);
	} else if (fake.hwacl[idx].valid && !getenv("FAKE_ACL_GONE")) {
		memcpy(b + RT_ACL_ENTRY, fake.hwacl[idx].entry, 256);
	}
	b[RT_ACL_ENTRY] = (uint8_t)(idx >> 8);
	b[RT_ACL_ENTRY + 1] = (uint8_t)idx;
	return 0;
}

/* pf_rg.ko loaded: by this process (fake.pf_rg) or, until the run
 * directory goes (a reboot), by an earlier one ($ODI_RUN_DIR/fake-pf_rg,
 * apart from the switch tables, which a test may start afresh) */
static int pf_rg_loaded(void)
{
	const char *d = getenv("ODI_RUN_DIR");
	char p[512];
	struct stat st;

	if (fake.pf_rg)
		return 1;
	if (!d)
		return 0;
	snprintf(p, sizeof(p), "%s/fake-pf_rg", d);
	return stat(p, &st) == 0;
}

static int fk_acl_set(int k, const uint8_t *b)
{
	struct rt_acl_entry a;
	unsigned idx;

	sw_load();
	rt_dec_acl(b, &a);
	if (k == RT_ACL_FIELD_ADD) {
		logf_("acl field type %u word 0x%x", rt_be32(b + RT_ACL_FIELD),
		      rt_be32(b + RT_ACL_FIELD + 4));
		return 0;
	}
	if (k == RT_ACL_ENTRY_DEL) {
		idx = rt_be32(b + 0x158);
		logf_("acl del %u", idx);
		if (idx < FAKE_ACLS)
			fake.hwacl[idx].valid = 0;
		sw_save();
		return 0;
	}
	logf_("acl add %u template %u ports 0x%x act %u to 0x%x valid %u", a.index, a.tmpl, a.ports,
	      a.fwd_act, a.fwd_ports, a.valid);
	/* the 2IY3 with RG: RT_ERR_FAILED (-1), errno EPERM */
	if (pf_rg_loaded()) {
		logf_("acl add %u refused: pf_rg is loaded", a.index);
		return -EPERM;
	}
	if (a.index < FAKE_ACLS) {
		fake.hwacl[a.index].valid = 1;
		memcpy(fake.hwacl[a.index].entry, b + RT_ACL_ENTRY, 256);
		memcpy(fake.hwacl[a.index].field, b + RT_ACL_FIELD, 40);
	}
	sw_save();
	return 0;
}

/* boa's 0x021808 = 0x70e0 write has been made (this process) */
static int fiber_reg;

/* The n-th read (0 first) of a sequence in $name: 'd' is down, anything
 * else up; past the end the last one repeats; unset is up. */
static int seq_up(const char *name, unsigned n)
{
	const char *q = getenv(name);
	size_t l = q ? strlen(q) : 0;

	if (!l)
		return 1;
	return q[n < l ? n : l - 1] != 'd';
}

static int fk_get(void *ctx, int opt, void *vbuf, unsigned len)
{
	uint8_t *b = vbuf;
	int k;

	(void)ctx;
	fake.ngets++;
	for (k = 0; k < RT_NCALLS; k++)
		if ((rt_calls[k].dir == 'g' || rt_calls[k].dir == 'r') && rt_calls[k].opt == opt)
			break;
	if (k == RT_NCALLS || rt_calls[k].len != len)
		return -EINVAL;
	if (rt_calls[k].dir == 'r')
		return fk_rg(k, b);
	switch (k) {
	case RT_PON_STATUS: { /* fake.pon, ODI_FAKE_ROOT/fake/pon_state, $FAKE_PON, or O5 */
		char st[8];
		long n = fake.pon ? 0 : root_file("/fake/pon_state", st, sizeof(st) - 1);

		st[n > 0 ? n : 0] = 0;
		st[strcspn(st, "\n")] = 0;
		rt_put32(b, fake.pon             ? (uint32_t)fake.pon
			    : n > 0              ? (uint32_t)str_num(st, 0, 255)
			    : getenv("FAKE_PON") ? (uint32_t)str_num(getenv("FAKE_PON"), 0, 255)
						 : 5);
		/* $FAKE_PON_AFTER=<n>: O1 for the first n reads, then O5 */
		if (getenv("FAKE_PON_AFTER"))
			rt_put32(b, ++fake.pon_reads <= str_num(getenv("FAKE_PON_AFTER"), 0, 1000000)
					? 1
					: 5);
		fake.pon_now = (int)rt_be32(b);
		break;
	}
	case RT_ALARM: rt_put32(b + 4, rt_be32(b) == 5 ? 1 : 0); break; /* SD raised */
	case RT_SERIAL: memcpy(b, "ABCD\x12\x34\x56\x78", 8); break;
	case RT_PON_MODE: rt_put32(b + 0x40, 1); break;
	case RT_LINK: /* FAKE_NOSYNC: signal without sync (CDR reset case) */
		rt_put32(b + 0x44, 1);
		rt_put32(b + 0x48, getenv("FAKE_NOSYNC") || fake.nosync ? 0 : 1);
		break;
	case RT_TRCV:
		switch (rt_be32(b + 0x24)) {
		case RT_TRCV_VENDOR: memcpy(b + 0x28, "VENDOR NAME     ", 16); break;
		/* what the 2IY3's driver answers (the host sees DFP-34X-2IY3) */
		case RT_TRCV_PART: memcpy(b + 0x28, "DFP-34X-2C2     ", 16); break;
		case RT_TRCV_TEMP:
			b[0x28] = 0x2d;
			b[0x29] = 0x80;
			break;   /* 45.5 C */
		case RT_TRCV_VOLT:
			b[0x28] = 0x80;
			b[0x29] = 0xe8;
			break;   /* 3.3 V */
		case RT_TRCV_BIAS:
			b[0x28] = 0x1b;
			b[0x29] = 0x58;
			break;   /* 14 mA */
		case RT_TRCV_TXPWR:
			b[0x28] = 0x4e;
			b[0x29] = 0x20;
			break;  /* 2 mW: 3.01 dBm */
		case RT_TRCV_RXPWR:
			b[0x28] = 0x00;
			b[0x29] = 0x64;
			break;  /* 10 uW: -20 dBm */
		default: break;
		}
		break;
	case RT_STAT_GET: {
		/* the counters stock librtk's dal_rtl9602c_stat_port_get
		 * answers RT_ERR_INPUT (1) for: the chip has none */
		static const unsigned char none[] = { 4,  10, 12, 15, 16, 17, 23, 27,
						      28, 29, 30, 31, 36, 37, 38, 39,
						      40, 41, 42, 54, 55, 56, 58 };
		uint64_t v = ((uint64_t)rt_be32(b) << 32) + 1000 * (uint64_t)rt_be32(b) +
			     rt_be32(b + 0x20);
		unsigned i;

		for (i = 0; i < sizeof(none); i++)
			if (rt_be32(b + 0x20) == none[i])
				return 1;
		rt_put32(b + 0x10, (uint32_t)(v >> 32));
		rt_put32(b + 0x14, (uint32_t)v);
		break;
	}
	/* what the ladder set (fake.pvid); else the LAN port's:
	 * ODI_FAKE_ROOT/fake/lan_pvid, $FAKE_LAN_PVID; else 1 */
	case RT_PVID_GET: {
		uint32_t p = rt_be32(b + 0x34);
		char pv[16];
		long n = p == RT_PORT_LAN ? root_file("/fake/lan_pvid", pv, sizeof(pv) - 1) : -1;
		const char *e = getenv("FAKE_LAN_PVID");

		if (p < 4 && fake.pvid_set[p]) {
			rt_put32(b + 0x44, fake.pvid[p]);
			break;
		}
		if (n > 0) {
			pv[n] = 0;
			e = pv;
		}
		rt_put32(b + 0x44, p == RT_PORT_LAN && e ? (uint32_t)str_num(e, 0, 4095) : 1);
		break;
	}
	case RT_VLAN_ACCEPT_GET: rt_put32(b + 0x38, 0); break;
	case RT_VLAN_IGRFLT_GET: rt_put32(b + 0x2c, 1); break;
	case RT_ACL_ENTRY_GET: return fk_acl_get(b);
	case RT_ACL_STATE_GET: rt_put32(b + 0x164, 1); break;
	case RT_METER_GET:
		rt_put32(b + 4, getenv("FAKE_METER_RATE")
				    ? (uint32_t)str_num(getenv("FAKE_METER_RATE"), 0, 1048575)
				: fake.meter_rate ? fake.meter_rate
						  : 1000);
		break;
	case RT_METER_MODE_GET: rt_put32(b + 0x34, fake.meter_bits ? 0 : 1); break;
	case RT_STORM_PORT_GET: { /* every port/type enabled, unless the test says */
		uint32_t p = rt_be32(b), t = rt_be32(b + 0x18);

		rt_put32(b + 0xc, p < 4 && t < 4 && fake.storm_set[p][t]       ? fake.storm[p][t]
				  : getenv("FAKE_STORM_OFF") || fake.storm_off ? 0
									       : 1);
		break;
	}
	case RT_STORM_IDX_GET:
		rt_put32(b + 0x1c, getenv("FAKE_STORM_IDX")
				       ? (uint32_t)str_num(getenv("FAKE_STORM_IDX"), 0, 1023)
				   : fake.storm_idx ? (uint32_t)fake.storm_idx
						    : 13);
		break;
	case RT_MAXPKT_GET: rt_put32(b + 0x24c, 1536); break;
	case RT_DEVINFO:
		/* shared meters: 16 (the RTL9602C's), or $FAKE_METERS */
		rt_put32(b + 0xb4, fake.meters ? fake.meters
				   : getenv("FAKE_METERS")
				       ? (uint32_t)str_num(getenv("FAKE_METERS"), 1, 256)
				       : 16);
		rt_put32(b + 0x160, fake.learn_max ? fake.learn_max : 2048);
		break;
	/* the switch's MAC table as RG leaves it on the LAN port: 300 s
	 * ageing, flush on, limit 0 with trap to CPU (RG learns in
	 * software) */
	case RT_L2_AGING_GET: rt_put32(b + 0x38, 3000); break;
	case RT_L2_FLUSH_GET: rt_put32(b, 1); break;
	case RT_L2_LIMIT_GET: rt_put32(b + 0x2c, 0); break;
	case RT_L2_LIMACT_GET: rt_put32(b + 0x30, 2); break;
	/* RG's software limit on the port: none (-1), or $FAKE_L2_LIMIT;
	 * the action drop */
	case RT_RG_SALIMIT_GET:
		rt_put32(b, getenv("FAKE_L2_LIMIT")
				? (uint32_t)str_num(getenv("FAKE_L2_LIMIT"), 0, 65535)
				: (uint32_t)RT_RG_SA_UNLIMITED);
		rt_put32(b + 4, RT_RG_SA_DROP);
		break;
	case RT_PORT_ADMIN_GET: rt_put32(b + 0x18, fake.port_down ? 0 : 1); break;
	case RT_MACFORCE_ST_GET: rt_put32(b + 0x18, getenv("FAKE_FORCED") ? 1 : 0); break;
	/* the host port link: up, down with $FAKE_HOST_DOWN, or read by
	 * read from $FAKE_PORT_SEQ ('u' up, 'd' down, the last one repeats);
	 * with $FAKE_PORT_NEEDS_FIBER_REG down until boa's 0x021808 write;
	 * $FAKE_LINK_FAIL fails it */
	case RT_PORT_LINK_GET: {
		static unsigned reads;

		if (getenv("FAKE_LINK_FAIL"))
			return -EIO;
		rt_put32(b + 4, getenv("FAKE_HOST_DOWN") ||
					(getenv("FAKE_PORT_NEEDS_FIBER_REG") && !fiber_reg)
				    ? 0
				    : (uint32_t)seq_up("FAKE_PORT_SEQ", reads++));
		break;
	}
	/* the host SerDes status register: 0x111 (linked), or read by read
	 * from $FAKE_SDS_SEQ ('u' 0x111, 'd' 0); $FAKE_REG_FAIL fails it */
	case RT_REG_GET: {
		static unsigned reads;

		logf_("reg get 0x%08x", (unsigned)rt_be32(b));
		if (getenv("FAKE_REG_FAIL"))
			return -EIO;
		rt_put32(b + 4, rt_be32(b) == RT_SDS_LINK_REG && seq_up("FAKE_SDS_SEQ", reads++)
				    ? RT_SDS_LINK_UP
				    : 0);
		break;
	}
	/* the bridge capture: LAN and CPU in VLAN 1 untagged, 4009 tagged;
	 * br0's MAC learnt in VLAN 1 only; two RG storm entries on meter 30,
	 * the finds fail past the last one (the RG ACLs: fk_acl_find) */
	case RT_RG_PVID_GET: rt_put32(b + 4, 1); break;
	case RT_VLAN_PORT_GET:
		if (rt_be32(b) == 4009 && fake.v4009_set) {
			rt_put32(b + 0x10, fake.v4009_member);
			rt_put32(b + 0x14, fake.v4009_untag);
			break;
		}
		rt_put32(b + 0x10, 0x9);
		rt_put32(b + 0x14, rt_be32(b) == 1 ? 0x9 : 0);
		break;
	case RT_VLAN_FID_GET: rt_put32(b + 8, 0); break;
	case RT_VLAN_EN_GET: rt_put32(b + 0x2c, fake.vlan_off ? 0 : 1); break;
	case RT_RG_CVLAN_GET:
		rt_put32(b + 4, 1);
		rt_put32(b + 8, 0x9);
		rt_put32(b + 12, rt_be32(b) == 1 ? 0x9 : 0);
		break;
	case RT_L2_ADDR_GET: return fk_l2_get(b);
	case RT_RG_STORM_FIND:
		if (fake.find_last) {
			if ((int32_t)rt_be32(b + 0x10) < 0)
				return -ENOENT;
			rt_put32(b + 0x10, (uint32_t)INT32_MAX);
		} else if (rt_be32(b + 0x10) >= 2) {
			return -ENOENT;
		}
		rt_put32(b, 1);
		rt_put32(b + 4, rt_be32(b + 0x10) ? RT_PORT_CPU : RT_PORT_LAN);
		rt_put32(b + 8, 3);
		rt_put32(b + 0xc, 30);
		break;
	case RT_RG_METER_GET: { /* 2000, or 0 for meter $FAKE_RG_METER_ZERO, until set */
		uint32_t i = rt_be32(b);
		const char *z = getenv("FAKE_RG_METER_ZERO");

		/* RG's table: 32 meters here (the stick's RG refuses an index
		 * the switch lacks, RT_ERR_RG_SHAREMETER_GET_FAILED) */
		if (i >= 32)
			return 0x1003;
		rt_put32(b + 4, fake.rgm_set[i]                            ? fake.rgm[i]
				: z && str_num(z, 0, 1000) == (long long)i ? 0
									   : 2000);
		rt_put32(b + 8, 1);
		break;
	}
	case RT_MACFORCE_GET: /* 1000 full, tx/rx pause on, link down, nway on */
		rt_put32(b + 0xcc, 2);
		rt_put32(b + 0xd0, 1);
		rt_put32(b + 0xdc, 1);
		rt_put32(b + 0xe0, 1);
		rt_put32(b + 0xe4, 1);
		break;
	case RT_RG_INIT_GET: /* what stock's Init_rg_api sets (boot.c) */
		rt_put32(b, 0x70000000);
		rt_put32(b + 0x04, 4001);
		rt_put32(b + 0x08, 4002);
		rt_put32(b + 0x0c, 4000);
		rt_put32(b + 0x10, 4005);
		rt_put32(b + 0x14, 4012);
		break;
	case RT_RG_ACL_FIND: return fk_acl_find(b);
	case RT_RG_INTF_FIND: { /* one LAN interface, index 0, as stock's */
		static const uint8_t mac[6] = { 0x00, 0xe0, 0x4c, 0x86, 0x70, 0x01 };
		uint8_t *l = b + RT_RG_INTF_LANCONF;

		int32_t want = (int32_t)rt_be32(b + 0x188);

		if (want == 1 && fake.wan_intf && !fake.find_last) {
			/* rtk_rg_intfInfo_t: is_wan @0x20, wan_type @0x24 (3
			 * bridge), gmac @0x28 */
			rt_put32(b + RT_RG_INTF_IS_WAN, 1);
			rt_put32(b + 0x24, 3);
			memcpy(b + 0x28, mac, 6);
			b[0x2d] = 0x02;
			break;
		}
		if (want > 0 && !fake.find_last)
			return 0x1003;
		if (want < 0)
			return 0x1003;
		rt_put32(l, 2);
		memcpy(l + 0x04, mac, 6);
		rt_put32(l + 0x0c, 0xc0a80101);
		rt_put32(l + 0x10, 0xffffff00);
		rt_put32(l + 0x28, 0x19);
		rt_put32(l + 0x2c, 0x09);
		rt_put32(l + 0x30, 4009);
		rt_put32(l + 0x38, 0xffffffff);
		rt_put32(l + 0x3c, 1500);
		rt_put32(b + 0x188, fake.find_last ? (uint32_t)INT32_MAX : 0);
		break;
	}
	default: break;
	}
	return 0;
}

/* The hardware state the fake has been told: the last value written to
 * each target (a set call and the port, type or index it names, a proc
 * file, the management address, an alias, omci_app's command line). */
static uint32_t fnv(const void *p, size_t n)
{
	const uint8_t *b = p;
	uint32_t h = 2166136261u;

	while (n--)
		h = (h ^ *b++) * 16777619u;
	return h;
}

void fake_state_set(const char *key, const void *val, size_t len)
{
	int i;

	for (i = 0; i < fake.nstate; i++)
		if (!strcmp(fake.state[i].key, key))
			break;
	if (i == fake.nstate) {
		if (i == FAKE_MAXSTATE)
			abort(); /* more targets than any apply writes */
		snprintf(fake.state[i].key, sizeof(fake.state[i].key), "%s", key);
		fake.nstate++;
	}
	fake.state[i].val = fnv(val, len);
}

int fake_state_diff(const struct fake *a, const struct fake *b, char *key, size_t cap)
{
	int i, j;

	for (i = 0; i < a->nstate; i++)
		for (j = 0; j < b->nstate; j++)
			if (!strcmp(a->state[i].key, b->state[j].key) &&
			    a->state[i].val != b->state[j].val) {
				snprintf(key, cap, "%s", a->state[i].key);
				return 1;
			}
	return 0;
}

/* What a set call's buffer names: its port, type or index (rtdrv.c's
 * encoders); calls with no lasting state return 0. */
static int rt_target(int k, const uint8_t *b, char *key, size_t cap)
{
	switch (k) {
	case RT_CDR_RESET:
	case RT_STAT_RESET:
	case RT_GPON_DEACT:
	case RT_GPON_ACT:
	case RT_RG_INTF_DEL: return 0; /* like the RG adds: not tracked */
	case RT_METER_SET:
	case RT_METER_MODE_SET: snprintf(key, cap, "rt%d idx %u", k, rt_be32(b + 0x1c)); break;
	case RT_STORM_PORT_SET:
	case RT_STORM_IDX_SET:
		snprintf(key, cap, "rt%d port %u type %u", k, rt_be32(b), rt_be32(b + 0x18));
		break;
	case RT_MAXPKT_SET: snprintf(key, cap, "rt%d port %u", k, rt_be32(b + 0x240)); break;
	case RT_RG_SALIMIT_SET: snprintf(key, cap, "rt%d port %u", k, rt_be32(b + 8)); break;
	case RT_L2_LMISS_SET:
		snprintf(key, cap, "rt%d port %u type %u", k, rt_be32(b + 0x34), rt_be32(b + 0x3c));
		break;
	case RT_PORT_ADMIN_SET:
	case RT_MACFORCE_SET:
	case RT_MACFORCE_ST_SET:
	case RT_GPIO_DATA_SET: snprintf(key, cap, "rt%d port %u", k, rt_be32(b)); break;
	default: snprintf(key, cap, "rt%d", k); break;
	}
	return 1;
}

/* The switch state the ladder's sets change (struct fake), logged as
 * "switch <what>" lines. Storm enables and RG meters only with
 * $FAKE_MGMT (the ladder's tests): elsewhere the fake serves them fixed,
 * which the storm-control tests rely on. */
static void fake_switch(int k, const uint8_t *b)
{
	uint32_t p, t, i;

	if ((k == RT_STORM_PORT_SET || k == RT_RG_METER_SET) && !getenv("FAKE_MGMT"))
		return;
	switch (k) {
	case RT_PVID_SET:
		if ((p = rt_be32(b + 0x34)) < 4) {
			fake.pvid_set[p] = 1;
			fake.pvid[p] = rt_be32(b + 0x44);
			logf_("switch pvid port %u %u", p, fake.pvid[p]);
		}
		break;
	case RT_VLAN_EN_SET:
		fake.vlan_off = !rt_be32(b + 0x2c);
		logf_("switch vlan-function %u", rt_be32(b + 0x2c));
		break;
	case RT_VLAN_PORT_SET:
		logf_("switch vlan %u member 0x%x untag 0x%x", rt_be32(b), rt_be32(b + 0x18),
		      rt_be32(b + 0x1c));
		if (rt_be32(b) == 4009) {
			fake.v4009_set = 1;
			fake.v4009_member = rt_be32(b + 0x18);
			fake.v4009_untag = rt_be32(b + 0x1c);
		}
		break;
	case RT_STORM_PORT_SET:
		if ((p = rt_be32(b)) < 4 && (t = rt_be32(b + 0x18)) < 4) {
			fake.storm_set[p][t] = 1;
			fake.storm[p][t] = rt_be32(b + 0xc);
		}
		break;
	case RT_RG_METER_SET:
		if ((i = rt_be32(b)) < 32) {
			fake.rgm_set[i] = 1;
			fake.rgm[i] = rt_be32(b + 4);
		}
		break;
	default: break; /* the switch ACL: fk_acl_set */
	}
}

static int fk_set(void *ctx, int opt, const void *buf, unsigned len)
{
	char key[48];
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
	if (k == RT_PORT_ADMIN_SET && rt_be32((const uint8_t *)buf) == RT_PORT_LAN)
		fake.port_down = !rt_be32((const uint8_t *)buf + 0x18);
	logf_("set %d len %u", opt, len);
	if (k == RT_REG_SET) {
		logf_("reg set 0x%08x 0x%08x", rt_be32((const uint8_t *)buf),
		      rt_be32((const uint8_t *)buf + 4));
		fiber_reg |= rt_be32((const uint8_t *)buf) == RT_SDS_FIBER_REG &&
			     rt_be32((const uint8_t *)buf + 4) == RT_SDS_FIBER_VAL;
	}
	if (k == RT_GPIO_DATA_SET) {
		logf_("gpio pin %u databit %u", rt_be32((const uint8_t *)buf),
		      rt_be32((const uint8_t *)buf + 12));
		if (getenv("FAKE_GPIO_FAIL"))
			return 3; /* an RT_ERR code */
	}
	if (k == RT_PON_LED_SET) {
		/* the whole 12-byte buffer, so the tests see every byte */
		logf_("pon led buf %08x %08x %08x", rt_be32((const uint8_t *)buf),
		      rt_be32((const uint8_t *)buf + 4), rt_be32((const uint8_t *)buf + 8));
		if (getenv("FAKE_LED_FAIL"))
			return 3; /* an RT_ERR code */
	}
	if (k == RT_RG_METER_SET) { /* the RG meter: $FAKE_RG_FAIL as an 'r' call */
		const uint8_t *m = buf;

		logf_("rg rtk_rg_shareMeter_set %u %u %u", rt_be32(m), rt_be32(m + 4),
		      rt_be32(m + 8));
		if (rg_fail(k))
			return 0x1003;
	}
	if (k == RT_RG_INTF_DEL) { /* as an 'r' call: logged, $FAKE_RG_FAIL */
		int rc;

		logf_("rg rtk_rg_interface_del %d", (int)rt_be32((const uint8_t *)buf));
		if (rg_fail(k))
			return 0x1003;
		if ((rc = rgif_del((int32_t)rt_be32((const uint8_t *)buf))))
			return rc;
	}
	if (k == RT_L2_ADDR_ADD)
		fk_l2_add(buf);
	if (k == RT_RG_ACL_DEL) { /* as an 'r' call: logged, $FAKE_RG_FAIL */
		int32_t want = (int32_t)rt_be32((const uint8_t *)buf), at = 1;
		int i;

		logf_("rg rtk_rg_aclFilterAndQos_del %d", (int)want);
		if (rg_fail(k))
			return 0x1003;
		for (i = 0; i < fake.nsets; i++)
			if (fake.sets[i].call == RT_RG_ACL_ADD && ++at == want)
				fake.rg_dead[i] = 1;
	}
	if (k == RT_ACL_FIELD_ADD || k == RT_ACL_ENTRY_ADD || k == RT_ACL_ENTRY_DEL) {
		int rc = fk_acl_set(k, buf);

		if (rc)
			return rc;
	}
	if (k == RT_L2_LMISS_SET)
		logf_("lookup-miss port %u type %u action %u", rt_be32((const uint8_t *)buf + 0x34),
		      rt_be32((const uint8_t *)buf + 0x3c), rt_be32((const uint8_t *)buf + 0x40));
	/* $FAKE_SET_FAIL=<option>: that set fails with an RT_ERR code */
	if (getenv("FAKE_SET_FAIL") && str_num(getenv("FAKE_SET_FAIL"), 0, 65535) == opt)
		return 3;
	/* $FAKE_METER_FAIL=<rate>: a shared meter set to that rate fails */
	if (k == RT_METER_SET && getenv("FAKE_METER_FAIL") &&
	    str_num(getenv("FAKE_METER_FAIL"), 0, 1048575) ==
		(long long)rt_be32((const uint8_t *)buf + 4))
		return 3;
	if (!fake.set_rc)
		fake_switch(k, buf);
	if (!fake.set_rc && rt_target(k, buf, key, sizeof(key)))
		fake_state_set(key, buf, len);
	return fake.set_rc;
}

static unsigned char envblob[1024];

/* ODI_FAKE_ROOT/<path>, if that file exists. */
static long root_file(const char *path, char *buf, unsigned long cap)
{
	const char *root = getenv("ODI_FAKE_ROOT");
	char p[512];
	long n = 0;
	int fd;

	if (!root)
		return -ENOENT;
	snprintf(p, sizeof(p), "%s%s", root, path);
	if ((fd = open(p, O_RDONLY)) < 0)
		return -errno;
	while ((unsigned long)n < cap) {
		ssize_t r = read(fd, buf + n, cap - (unsigned long)n);

		if (r <= 0)
			break;
		n += r;
	}
	close(fd);
	return n;
}

/* eth0.2 is a port of br0 unless ODI_FAKE_ROOT/fake/brport-gone is
 * there: what omci_app's `brctl delif br0 eth0.2` leaves (a test makes
 * the file, even while odi daemon runs); fk_bridge adding eth0.2 back
 * removes it. */
static int brport_gone(void)
{
	char b[4];

	return root_file("/fake/brport-gone", b, sizeof(b)) >= 0;
}

static long fk_read_file(void *ctx, const char *path, char *buf, unsigned long cap)
{
	const char *s = NULL;
	size_t n;
	long r;

	(void)ctx;
	/* pf_rg prints the OMCI L2 rules to the kernel log when the file is
	 * read: ODI_FAKE_ROOT/fake/omci-l2's lines go where logd hands the
	 * kernel's (l2_kmsg); the read itself returns nothing */
	if (!strcmp(path, "/proc/omci/l2")) {
		static char l2[4096];
		const char *line;
		char *save = NULL;

		logf_("read /proc/omci/l2");
		if ((r = root_file("/fake/omci-l2", l2, sizeof(l2) - 1)) < 0)
			return 0;
		l2[r] = 0;
		for (line = strtok_r(l2, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
			l2_kmsg(line);
		return 0;
	}
	/* the host's A0 page, as a stick's lan_sds driver is thought to
	 * give it: ODI_FAKE_ROOT/fake/eeprom-kmsg's lines to the kernel log
	 * (eep_kmsg), nothing to the read */
	if (!strcmp(path, "/proc/lan_sds/eeprom")) {
		static char ek[4096];
		const char *line;
		char *save = NULL;

		logf_("read /proc/lan_sds/eeprom");
		if ((r = root_file("/fake/eeprom-kmsg", ek, sizeof(ek) - 1)) < 0)
			return root_file(path, buf, cap);
		ek[r] = 0;
		for (line = strtok_r(ek, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
			eep_kmsg(line);
		return 0;
	}
	if ((r = root_file(path, buf, cap)) >= 0)
		return r;
	if (!strcmp(path, "/proc/lan_sds/lan_sds_cfg"))
		s = "1\n";
	else if (!strcmp(path, "/sys/class/net/br0/address") ||
		 !strcmp(path, "/sys/class/net/eth0/address") ||
		 !strcmp(path, "/sys/class/net/eth0.2/address")) /* the kernel's MAC */
		s = "00:e0:4c:86:70:01\n";
	else if (!strcmp(path, "/sys/class/net/br0/brif/eth0.2/port_no"))
		s = brport_gone() ? NULL : "0x1\n";
	/* a bridge port is promiscuous ($FAKE_NOPROMISC: it is not) */
	else if (!strcmp(path, "/sys/class/net/eth0.2/flags"))
		s = brport_gone() || getenv("FAKE_NOPROMISC") ? "0x1003\n" : "0x1103\n";
	else if (!strcmp(path, "/etc/omci_mib.cfg"))
		s = "# image omci_mib.cfg\n";
	else if (!strcmp(path, "/proc/mtd"))
		s = "dev:    size   erasesize  name\n"
		    "mtd0: 00040000 00001000 \"boot\"\n"
		    "mtd1: 00000400 00001000 \"env\"\n";
	if (!strcmp(path, "/dev/mtd1")) {
		/* FAKE_TRYACTIVE: sw_tryactive (stock: 2, no trial armed);
		 * FAKE_COMMIT: sw_commit (default 0) */
		static const char vars[] = "bootdelay=1\0sw_active=0\0sw_version0=V1\0";
		const char *ta = getenv("FAKE_TRYACTIVE"), *cm = getenv("FAKE_COMMIT");
		size_t o = 4 + sizeof(vars) - 1;
		char cf[8];
		long cn;
		uint32_t c;

		/* or ODI_FAKE_ROOT/fake/sw_commit, which a test can change while
		 * a process runs */
		if ((cn = root_file("/fake/sw_commit", cf, sizeof(cf) - 1)) > 0) {
			cf[cn] = 0;
			cf[strcspn(cf, "\n")] = 0;
			cm = cf;
		}

		memset(envblob, 0, sizeof(envblob));
		memcpy(envblob + 4, vars, sizeof(vars));
		o += (size_t)snprintf((char *)envblob + o, 32, "sw_commit=%s", cm ? cm : "0") + 1;
		if (ta)
			snprintf((char *)envblob + o, 32, "sw_tryactive=%s", ta);
		c = crc32_ieee(envblob + 4, sizeof(envblob) - 4);
		envblob[0] = (unsigned char)c;
		envblob[1] = (unsigned char)(c >> 8);
		envblob[2] = (unsigned char)(c >> 16);
		envblob[3] = (unsigned char)(c >> 24);
		n = cap < sizeof(envblob) ? cap : sizeof(envblob);
		memcpy(buf, envblob, n);
		return (long)n;
	}
	/* none: the root file's own error (-ENOENT, or a test's ELOOP) */
	if (!s)
		return r;
	n = strlen(s) < cap ? strlen(s) : cap;
	memcpy(buf, s, n);
	return (long)n;
}

static int fk_write_proc(void *ctx, const char *path, const char *data)
{
	(void)ctx;
	logf_("write %s %s", path, data);
	if (strcmp(path, "/dev/kmsg"))
		fake_state_set(path, data, strlen(data));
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
	if (!getenv("FAKE_MGMT_FAIL")) {
		snprintf(b, sizeof(b), " %d %lu", m->vlan, m->gateway);
		strncat(a, b, sizeof(a) - strlen(a) - 1);
		fake_state_set("mgmt", a, strlen(a));
	}
	if (getenv("FAKE_MGMT_FAIL")) {
		snprintf(err, cap, "fake failure");
		return -1;
	}
	return 0;
}

static int fk_addr_alias(void *ctx, const char *ifname, unsigned long addr, int prefix, char *err,
			 unsigned cap)
{
	(void)ctx;
	if (addr)
		logf_("alias %s %lu.%lu.%lu.%lu/%d", ifname, addr >> 24, (addr >> 16) & 255,
		      (addr >> 8) & 255, addr & 255, prefix);
	else
		logf_("alias %s del", ifname);
	if (!(addr && getenv("FAKE_ALIAS_FAIL")))
		fake_state_set(ifname, &addr, sizeof(addr));
	if (addr && getenv("FAKE_ALIAS_FAIL")) {
		snprintf(err, cap, "fake failure");
		return -1;
	}
	return 0;
}

/* The fk_* signatures are struct hw's. */
static int fk_omci_restart(void *ctx, char *const argv[],
			   char *err, /* NOLINT(readability-non-const-parameter) */
			   unsigned cap)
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
	logf_("omci_restart %s", line);
	fake_state_set("omci_app", line, o);
	fake.restarts++;
	return 0;
}

static int fk_omci_send(void *ctx, const struct omci_msg *m)
{
	(void)ctx;
	logf_("omci_send mtype %ld type %u len %u cmd %u", m->mtype, m->type, m->len, m->data[0]);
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
	logf_("reboot");
	fake.reboots++;
	return 0;
}

static int fk_mount(void *ctx, const char *src, const char *dir, const char *type)
{
	char a[256];

	(void)ctx;
	snprintf(a, sizeof(a), "%s %s", src, type);
	logf_("mount %s on %s", a, dir);
	return getenv("FAKE_MOUNT_FAIL") ? -EINVAL : 0;
}

/* A bind mount is a line in ODI_FAKE_ROOT/proc/mounts, so later odi
 * processes see it; $FAKE_BIND_FAIL fails it. */
static int fk_bind_mount(void *ctx, const char *src, const char *dir)
{
	const char *root = getenv("ODI_FAKE_ROOT");
	char p[512];
	FILE *f;

	(void)ctx;
	logf_("bind %s on %s", src, dir);
	if (getenv("FAKE_BIND_FAIL"))
		return -EPERM;
	snprintf(p, sizeof(p), "%s/proc/mounts", root ? root : "");
	if (root && (f = fopen(p, "a"))) {
		fprintf(f, "/dev/root %s squashfs ro,relatime 0 0\n", dir);
		fclose(f);
	}
	return 0;
}

static int fk_umount(void *ctx, const char *dir)
{
	const char *root = getenv("ODI_FAKE_ROOT");
	char p[512], q[520], line[512];
	FILE *f, *g;

	(void)ctx;
	logf_("umount %s", dir);
	if (!root)
		return 0;
	snprintf(p, sizeof(p), "%s/proc/mounts", root);
	snprintf(q, sizeof(q), "%s.new", p);
	if (!(f = fopen(p, "r")))
		return -EINVAL;
	if (!(g = fopen(q, "w"))) {
		fclose(f);
		return -EIO;
	}
	while (fgets(line, sizeof(line), f)) {
		const char *s = strchr(line, ' ');

		if (!s || strncmp(s + 1, dir, strlen(dir)) || s[1 + strlen(dir)] != ' ')
			fputs(line, g);
	}
	fclose(f);
	fclose(g);
	return rename(q, p) ? -errno : 0;
}

static int fk_insmod(void *ctx, const char *path)
{
	(void)ctx;
	logf_("insmod %s", path);
	if (strstr(path, "pf_rg.ko")) {
		const char *d = getenv("ODI_RUN_DIR");
		char p[512];
		FILE *f;

		fake.pf_rg = 1;
		snprintf(p, sizeof(p), "%s/fake-pf_rg", d ? d : ".");
		if (d && (f = fopen(p, "w")))
			fclose(f);
	}
	if (getenv("FAKE_CRASH")) /* `odi init` dying half-way */
		_exit(139);
	return 0;
}

static int fk_run(void *ctx, char *const argv[])
{
	char line[512];
	const char *rc;
	size_t o = 0;
	int i;

	(void)ctx;
	line[0] = 0;
	for (i = 0; argv[i] && o < sizeof(line) - 1; i++)
		o += (size_t)snprintf(line + o, sizeof(line) - o, "%s%s", i ? " " : "", argv[i]);
	logf_("run %s", line);
	rc = getenv("FAKE_RUN_RC");
	return rc ? (int)str_num(rc, INT_MIN, INT_MAX) : 0;
}

static int fk_bridge(void *ctx, const char *br, const char *port, const unsigned char *mac,
		     char *err, unsigned cap)
{
	const char *root = getenv("ODI_FAKE_ROOT");
	char a[64], m[24] = "kernel", p[512];

	(void)ctx;
	if (mac)
		snprintf(m, sizeof(m), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2],
			 mac[3], mac[4], mac[5]);
	snprintf(a, sizeof(a), "%s %s", br, port);
	logf_("bridge %s mac %s", a, m);
	/* $FAKE_ADDIF_FAIL: the kernel refuses the port */
	if (getenv("FAKE_ADDIF_FAIL")) {
		snprintf(err, cap, "add the port: %s", strerror(EINVAL));
		return -1;
	}
	if (root && !strcmp(br, "br0") && !strcmp(port, "eth0.2")) {
		snprintf(p, sizeof(p), "%s/fake/brport-gone", root);
		(void)unlink(p);
	}
	return 0;
}

/* $FAKE_SETMAC_FAIL: the driver refuses it */
static int fk_set_mac(void *ctx, const char *ifname, const unsigned char *mac, char *err, unsigned cap)
{
	(void)ctx;
	logf_("setmac %s %02x:%02x:%02x:%02x:%02x:%02x", ifname, mac[0], mac[1], mac[2], mac[3],
	      mac[4], mac[5]);
	if (getenv("FAKE_SETMAC_FAIL")) {
		snprintf(err, cap, "set the MAC: %s", strerror(EBUSY));
		return -1;
	}
	return 0;
}

static int fk_mtd_open(void *ctx, int num, int rw)
{
	const char *root = getenv("ODI_FAKE_ROOT");
	char p[512];
	int fd;

	(void)ctx;
	snprintf(p, sizeof(p), "%s/dev/mtd%d", root ? root : "", num);
	if ((fd = open(p, rw ? O_RDWR : O_RDONLY)) < 0)
		return -errno;
	return fd; /* the caller's to close */
}

static int fk_mtd_info(void *ctx, int fd, unsigned long *size, unsigned long *erase)
{
	struct stat st;

	(void)ctx;
	if (fstat(fd, &st) < 0)
		return -errno;
	*size = (unsigned long)st.st_size;
	*erase = 0x1000;
	return 0;
}

static int fk_mtd_erase(void *ctx, int fd, unsigned long off, unsigned long len)
{
	static char ff[0x1000];
	unsigned long o;

	(void)ctx;
	memset(ff, 0xff, sizeof(ff));
	if (off % sizeof(ff) || len % sizeof(ff))
		return -EINVAL;
	for (o = 0; o < len; o += sizeof(ff))
		if (pwrite(fd, ff, sizeof(ff), (off_t)(off + o)) != (ssize_t)sizeof(ff))
			return -EIO;
	return 0;
}

/* The fake wall clock: the host's plus an offset, kept in
 * ODI_FAKE_ROOT/fake/clock (so that it carries across processes; a test
 * writes it to start a "boot" in 1970) or, without a root, in fake. */
static long long clock_off(void)
{
	char b[32];
	long n = root_file("/fake/clock", b, sizeof(b) - 1);

	if (n <= 0)
		return fake.clock_off;
	b[n] = 0;
	return strtoll(b, NULL, 10);
}

static long long fk_clock_now(void *ctx)
{
	struct timespec ts;

	(void)ctx;
	if (getenv("FAKE_CLOCK_FIXED")) /* a stopped clock: tests that compare output */
		return str_num(getenv("FAKE_CLOCK_FIXED"), 0, 4102444800LL) * 1000000;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000 + clock_off();
}

static int fk_clock_step(void *ctx, long long delta_us)
{
	const char *root = getenv("ODI_FAKE_ROOT");
	char p[512], a[32];
	FILE *f;

	(void)ctx;
	snprintf(a, sizeof(a), "%lld", delta_us);
	logf_("clock step %s%s", a, "");
	fake.steps++;
	if (getenv("FAKE_CLOCK_FAIL"))
		return -EPERM;
	if (!root) {
		fake.clock_off += delta_us;
		return 0;
	}
	snprintf(a, sizeof(a), "%lld\n", clock_off() + delta_us);
	snprintf(p, sizeof(p), "%s/fake", root);
	mkdir(p, 0700);
	snprintf(p, sizeof(p), "%s/fake/clock", root);
	if (!(f = fopen(p, "w")))
		return -errno;
	fputs(a, f);
	fclose(f);
	return 0;
}

static int fk_clock_slew(void *ctx, long long delta_us)
{
	char a[32];

	(void)ctx;
	snprintf(a, sizeof(a), "%lld", delta_us);
	logf_("clock slew %s%s", a, "");
	fake.slews++;
	return 0;
}

/* Frames on any interface: ODI_FAKE_ROOT/fake/frames, one per line,
 * "<host|other> <destination MAC>" (host: PACKET_HOST), read in order;
 * a test may append lines while a process reads. ifname NULL starts
 * over. $FAKE_FRAME_FAIL: the socket can't be opened (no such device). */
static long frame_off;

/* $FAKE_MGMT=<what fixes it>: management (unicast to br0) works before
 * O5, and from O5 on only once the ladder's step that fixes it is in
 * place: trap, acl, vlan-off, vlan-4009, pvid-4009, meters; none never,
 * always never breaks. $FAKE_MGMT_GRACE=<n>: it still works for n reads
 * of br0 (daemon passes) after O5. */
static int fake_mgmt(void)
{
	static const uint8_t mac[6] = { 0x00, 0xe0, 0x4c, 0x86, 0x70, 0x01 };
	const char *m = getenv("FAKE_MGMT");
	const char *z = getenv("FAKE_RG_METER_ZERO");
	const char *g = getenv("FAKE_MGMT_GRACE");
	int i, t;

	if (!m || fake.pon_now != 5 || !strcmp(m, "always") ||
	    (g && fake.drains5 < str_num(g, 0, 1000000)))
		return 1;
	if (!strcmp(m, "trap"))
		return fake.trap_readded;
	if (!strcmp(m, "acl")) { /* the ladder's RG ACL: LAN port, DMAC=br0, trap, weight 1000 */
		for (i = 0; i < fake.nsets; i++) {
			const uint8_t *b = fake.sets[i].buf;

			if (fake.sets[i].call == RT_RG_ACL_ADD && !fake.rg_dead[i] &&
			    rt_be32(b + 4) == (RT_ACL_F_INGRESS_PORT | RT_ACL_F_DMAC) &&
			    rt_be32(b + 0xc) == 1000 && rt_be32(b + 0x10) == 1 &&
			    rt_be32(b + 0x154) == RT_ACL_TRAP && !memcmp(b + 0x6a, mac, 6))
				return 1;
		}
		return 0;
	}
	if (!strcmp(m, "vlan-off"))
		return fake.vlan_off && fake.pvid_set[0] && !fake.pvid[0];
	if (!strcmp(m, "vlan-4009"))
		return fake.v4009_set && (fake.v4009_untag & 1) && (fake.v4009_member & 9) == 9;
	if (!strcmp(m, "pvid-4009"))
		return fake.pvid_set[0] && fake.pvid[0] == 4009;
	if (!strcmp(m, "meters")) {
		for (t = 0; t < 4; t++)
			if (!fake.storm_set[0][t] || fake.storm[0][t])
				return 0;
		i = z ? (int)str_num(z, 0, 31) : -1;
		return i < 0 || (fake.rgm_set[i] && fake.rgm[i]);
	}
	return 0;
}

/* The kernel's messages for user app 5: ODI_FAKE_ROOT/fake/sfp-app holds
 * their first bytes as decimal words, each served once per process;
 * "err" fails the registration. */
static long fk_sfp_app_recv(void *ctx, unsigned char *buf, unsigned long cap)
{
	static unsigned served;
	char b[256], *e;
	const char *p;
	long n = root_file("/fake/sfp-app", b, sizeof(b) - 1);
	unsigned k = 0;

	(void)ctx;
	if (n <= 0)
		return 0;
	b[n] = 0;
	if (!strncmp(b, "err", 3))
		return -EPROTONOSUPPORT;
	for (p = b;; p = e) {
		unsigned long v = strtoul(p, &e, 10);

		if (e == p)
			return 0;
		if (k++ == served) {
			served++;
			if (cap)
				buf[0] = (unsigned char)v;
			return 1;
		}
	}
}

static long fk_frame_recv(void *ctx, const char *ifname, unsigned char *buf, unsigned long cap,
			  int *host)
{
	char b[4096];
	const char *line, *sp;
	unsigned char f[60];
	size_t len;
	long n;

	(void)ctx;
	*host = 0;
	if (!ifname) {
		frame_off = 0;
		return 0;
	}
	if (getenv("FAKE_FRAME_FAIL"))
		return -ENODEV;
	if (getenv("FAKE_MGMT")) {
		/* one frame to br0's MAC per read-until-empty while
		 * management works (fake_mgmt) */
		static int sent;
		static const uint8_t mac[6] = { 0x00, 0xe0, 0x4c, 0x86, 0x70, 0x01 };

		if (sent || !fake_mgmt()) {
			sent = 0;
			fake.drains5 += fake.pon_now == 5;
			return 0;
		}
		sent = 1;
		*host = 1;
		memcpy(buf, mac, cap < 6 ? cap : 6);
		return cap < 6 ? (long)cap : 6;
	}
	if ((n = root_file("/fake/frames", b, sizeof(b) - 1)) <= 0 || n <= frame_off)
		return 0;
	b[n] = 0;
	line = b + frame_off;
	len = strcspn(line, "\n");
	if (!line[len]) /* a line still being written */
		return 0;
	b[frame_off + (long)len] = 0;
	frame_off += (long)len + 1;
	memset(f, 0, sizeof(f));
	if (!(sp = strchr(line, ' ')) || parse_mac(sp + 1, f))
		return -EINVAL; /* a broken fixture */
	*host = !strncmp(line, "host ", 5);
	n = cap < sizeof(f) ? (long)cap : (long)sizeof(f);
	memcpy(buf, f, (size_t)n);
	return n;
}

struct hw *fake_hw(void)
{
	static struct hw h;

	h.rt.ro.get = fk_get;
	h.rt.set = fk_set;
	h.read_file = fk_read_file;
	h.write_proc = fk_write_proc;
	h.mgmt_set = fk_mgmt_set;
	h.addr_alias = fk_addr_alias;
	h.omci_restart = fk_omci_restart;
	h.omci_send = fk_omci_send;
	h.find_pid = fk_find_pid;
	h.reboot = fk_reboot;
	h.mount = fk_mount;
	h.bind_mount = fk_bind_mount;
	h.umount = fk_umount;
	h.insmod = fk_insmod;
	h.run = fk_run;
	h.bridge = fk_bridge;
	h.set_mac = fk_set_mac;
	h.mtd_open = fk_mtd_open;
	h.mtd_info = fk_mtd_info;
	h.mtd_erase = fk_mtd_erase;
	h.clock_now = fk_clock_now;
	h.clock_step = fk_clock_step;
	h.clock_slew = fk_clock_slew;
	h.frame_recv = fk_frame_recv;
	h.sfp_app_recv = fk_sfp_app_recv;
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
