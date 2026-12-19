/* br0's port and RG's ACL walk; see pin.h. */
#include "pin.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"
#ifdef ODI_DEBUG
#include "dbg.h"
#endif

int pin_br0_mac(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		unsigned char mac[6])
{
	char s[32];
	long n = read_file(ctx, "/sys/class/net/br0/address", s, sizeof(s) - 1);

	if (n < 17)
		return -1;
	s[17] = 0;
	return parse_mac(s, mac) ? -1 : 0;
}

int32_t pin_rg_find(const struct rtio *rt, const struct rt_rg_acl *want)
{
	uint8_t buf[RT_BUF_MAX];
	struct rt_rg_acl a;
	int32_t idx = 0, got;
	int n;

	for (n = 0; n < PIN_RG_WALK; n++) {
		rt_enc_rg_acl_find(buf, idx);
		if (rt_do_get(rt, RT_RG_ACL_FIND, buf))
			return -1;
		if ((got = rt_dec_rg_acl_idx(buf)) < idx)
			return -1;
		rt_dec_rg_acl(buf, &a);
		if ((a.fields_lo & want->fields_lo) == want->fields_lo &&
		    a.port_mask == want->port_mask && a.action == want->action &&
		    (!(want->fields_lo & RT_ACL_F_ETHERTYPE) || a.ethertype == want->ethertype) &&
		    (!(want->fields_lo & RT_ACL_F_DMAC) || !memcmp(a.dmac, want->dmac, 6)))
			return got;
		if (!rt_walk_next(got, &idx))
			return -1;
	}
	return -1;
}

/* A count kept in a run directory file (which: P_BRREADD). */
static int count_get(int which)
{
	char b[24];
	FILE *f = fopen(odi_path(which), "r");
	int n = 0;

	if (!f)
		return 0;
	if (fgets(b, sizeof(b), f))
		n = (int)str_num(b, 0, 1000000000);
	fclose(f);
	return n;
}

/* The count one up; the new count. */
static int count_up(int which)
{
	char num[24];
	int n = count_get(which) + 1;
	int k = snprintf(num, sizeof(num), "%d\n", n);

	if (!ensure_dir(odi_path(P_RUNDIR)))
		(void)atomic_write(odi_path(which), num, (size_t)k);
	return n;
}

int pin_port_readds(void)
{
	return count_get(P_BRREADD);
}

int pin_port_present(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx)
{
	char b[16];

	return read_file(ctx, "/sys/class/net/br0/brif/" PIN_PORT "/port_no", b, sizeof(b)) > 0;
}

/* eth0.2's interface flags (sysfs, "0x1103"): 0 and *fl, or -1. */
static int port_flags(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		      unsigned long *fl)
{
	char b[24], *end;
	long n = read_file(ctx, "/sys/class/net/" PIN_PORT "/flags", b, sizeof(b) - 1);

	if (n <= 0)
		return -1;
	b[n] = 0;
	*fl = strtoul(b, &end, 16);
	return end == b ? -1 : 0;
}

/* eth0.2's part in br0 in the debug image's field names (debug.sh's
 * 1 s lines: "br0 ports=N eth0.2 brport=yes promisc=yes"): "brport=yes
 * promisc=yes", each no, or ? when the flags are unreadable. */
static void port_fields(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
			char *s, size_t cap)
{
	unsigned long fl;
	int f = port_flags(read_file, ctx, &fl);

	snprintf(s, cap, "brport=%s promisc=%s", pin_port_present(read_file, ctx) ? "yes" : "no",
		 f              ? "?"
		 : (fl & 0x100) ? "yes"
				: "no"); /* 0x100 IFF_PROMISC */
}

static void fmt_mac(const unsigned char m[6], char *s, size_t cap)
{
	snprintf(s, cap, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

/* Seconds since boot (CLOCK_MONOTONIC: the kernel's uptime on the
 * stick, which has no suspend), as "160.42". */
static void fmt_uptime(char *s, size_t cap)
{
	long long ms = mono_ms();

	snprintf(s, cap, "%lld.%02lld", ms / 1000, ms % 1000 / 10);
}

/* br0's MAC back on eth0.2 when it differs (a line either way). */
static void port_mac(const struct hw *h, const unsigned char br[6], const char *pfx, FILE *o)
{
	unsigned char m[6];
	char s[32], a[24], b[24], e[96];
	long n = h->read_file(h->ctx, "/sys/class/net/" PIN_PORT "/address", s, sizeof(s) - 1);

	if (n < 17)
		return;
	s[17] = 0;
	if (parse_mac(s, m) || !memcmp(m, br, 6))
		return;
	fmt_mac(m, a, sizeof(a));
	fmt_mac(br, b, sizeof(b));
	if (h->set_mac(h->ctx, PIN_PORT, br, e, sizeof(e)))
		fprintf(o, "%s" PIN_PORT "'s MAC %s is not br0's (%s): setting it failed: %s\n",
			pfx, a, b, e);
	else
		fprintf(o, "%s" PIN_PORT "'s MAC %s is not br0's (%s): set to br0's\n", pfx, a, b);
}

int pin_port(const struct hw *h, const char *pfx, FILE *o, int *fails)
{
	unsigned char br[6];
	unsigned long fl;
	char up[32], e[96], st[40];
	int have, n;

	if (pin_port_present(h->read_file, h->ctx))
		return 0;
	fmt_uptime(up, sizeof(up));
	if ((have = !pin_br0_mac(h->read_file, h->ctx, br)))
		port_mac(h, br, pfx, o);
	/* br0's MAC again too: a 2.6.30 bridge may take a port's */
	if (h->bridge(h->ctx, "br0", PIN_PORT, have ? br : NULL, e, sizeof(e))) {
		n = ++*fails;
		if (!(n & (n - 1)))
			fprintf(o,
				"%suptime %s s: " PIN_PORT " is not a port of br0 and could not be "
				"added back: %s (%d failed tr%s)\n",
				pfx, up, e, n, n == 1 ? "y" : "ies");
#ifdef ODI_DEBUG
		dbg_note("daemon: " PIN_PORT " is not a port of br0; adding it back failed: %s", e);
#endif
		return -1;
	}
	*fails = 0;
	n = count_up(P_BRREADD);
	port_fields(h->read_file, h->ctx, st, sizeof(st));
	fprintf(o,
		"%suptime %s s: " PIN_PORT " had left br0 (OMCI set the UNI to bridged?); added it "
		"back (%d since boot): " PIN_PORT " %s\n",
		pfx, up, n, st);
#ifdef ODI_DEBUG
	dbg_note("daemon: " PIN_PORT " had left br0; added it back (%d since boot): " PIN_PORT
		 " %s",
		 n, st);
#endif
	if (!port_flags(h->read_file, h->ctx, &fl) && !(fl & 0x100)) /* IFF_PROMISC */
		fprintf(o, "%s" PIN_PORT " is back in br0 but not promiscuous (flags 0x%lx)\n", pfx,
			fl);
	return 1;
}

void pin_port_status(const struct hw_ro *h, FILE *out)
{
	unsigned long fl;
	char b[32], st[40];
	long n;

	port_fields(h->read_file, h->ctx, st, sizeof(st));
	fprintf(out, "pin br0 port " PIN_PORT ": %s (%s",
		pin_port_present(h->read_file, h->ctx) ? "ok" : "missing", st);
	if (!port_flags(h->read_file, h->ctx, &fl))
		fprintf(out, " flags=0x%lx", fl);
	fprintf(out, ", re-added %d times)\n", pin_port_readds());
	/* omci_app's mib_EthUni.so echoes the mask there and ignores the
	 * result; the 2IY3's kernel RG has no such entry (absent) */
	n = h->read_file(h->ctx, "/proc/rg/hybrid_pptp_portmask", b, sizeof(b) - 1);
	if (n == -ENOENT) {
		fprintf(out, "pin hybrid_pptp_portmask: absent\n");
		return;
	}
	if (n < 0) {
		fprintf(out, "pin hybrid_pptp_portmask: unreadable (%s)\n", strerror((int)-n));
		return;
	}
	b[n] = 0;
	b[strcspn(b, "\r\n")] = 0;
	fprintf(out, "pin hybrid_pptp_portmask: %s\n", b);
}

void pin_summary(const struct hw_ro *h, FILE *out)
{
	int n = pin_port_readds();

	fprintf(out, "%-12s" PIN_PORT " %s", "br0 port",
		pin_port_present(h->read_file, h->ctx) ? "ok" : "missing");
	if (n > 0)
		fprintf(out, " (re-added %d time%s)", n, n == 1 ? "" : "s");
	fprintf(out, "\n");
}
