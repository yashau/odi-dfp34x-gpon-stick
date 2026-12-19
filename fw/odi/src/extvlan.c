/* vlan.mode = pvid: the patched ME 171 library over the stock one
 * (extvlan.h). */
#include "extvlan.h"

#include <string.h>

#include "util.h"

int ev_want(const struct cfg *c)
{
	return !strcmp(cfg_str(c, K("vlan.mode")), "pvid");
}

int ev_mounted(const struct hw_ro *h)
{
	return lib_mounted(h, EV_STOCK);
}

int lib_mounted(const struct hw_ro *h, const char *dir)
{
	size_t len = strlen(dir);
	char m[4096], *line, *next;
	const char *f;
	long n = h->read_file(h->ctx, "/proc/mounts", m, sizeof(m) - 1);

	if (n <= 0)
		return 0;
	m[n] = 0;
	/* "<device> <dir> <type> ...": the second field, whole */
	for (line = m; *line; line = next) {
		if ((next = strchr(line, '\n')))
			*next++ = 0;
		else
			next = line + strlen(line);
		if ((f = strchr(line, ' ')) && !strncmp(f + 1, dir, len) && f[1 + len] == ' ')
			return 1;
	}
	return 0;
}

int ev_sync(const struct cfg *c, const struct hw *h, const char *pfx, FILE *o)
{
	struct hw_ro r = hw_readonly(h);
	const char *mode = cfg_str(c, K("vlan.mode"));
	int want = ev_want(c), rc;
	char b[4];

	if (want == ev_mounted(&r))
		return 0;
	if (!want) {
		if ((rc = h->umount(h->ctx, EV_STOCK))) {
			fprintf(o, "%svlan.mode %s: unmounting %s: %s\n", pfx, mode, EV_STOCK,
				strerror(-rc));
			return -1;
		}
		fprintf(o, "%svlan.mode %s: %s unmounted: omci ext-vlan attach on (stock)\n", pfx,
			mode, EV_STOCK);
		return 0;
	}
	if (h->read_file(h->ctx, EV_PATCHED, b, sizeof(b)) <= 0) {
		fprintf(o,
			"%svlan.mode pvid: %s is not in the image: the OLT's ME 171 stays "
			"attached and the manual PVID has no effect\n",
			pfx, EV_PATCHED);
		return -1;
	}
	if ((rc = h->bind_mount(h->ctx, EV_PATCHED, EV_STOCK))) {
		fprintf(o, "%svlan.mode pvid: mounting %s over %s: %s\n", pfx, EV_PATCHED, EV_STOCK,
			strerror(-rc));
		return -1;
	}
	fprintf(o,
		"%svlan.mode pvid: %s mounted over %s: omci ext-vlan attach off (2C3 "
		"behaviour), so omci_app's manual PVID applies\n",
		pfx, EV_PATCHED, EV_STOCK);
	return 0;
}

void ev_state(const struct hw_ro *h, const struct cfg *c, FILE *out)
{
	int on = ev_mounted(h);

	fprintf(out, "%s", on ? "off (2C3 behaviour, pvid mode)" : "on (stock)");
	if (c && on != ev_want(c))
		fprintf(out, "; vlan.mode %s wants it %s from omci_app's next start",
			cfg_str(c, K("vlan.mode")), on ? "on" : "off");
	fprintf(out, "\n");
}

/* Mount a patched copy over the stock file unless it is, logging it on o
 * after pfx as "<what>: ...". 0, or -1 when that failed. */
static int patch_sync(const struct hw *h, const char *stock, const char *patched, const char *what,
		      const char *stock_effect, const char *effect, const char *pfx, FILE *o)
{
	struct hw_ro r = hw_readonly(h);
	char b[4];
	int rc;

	if (lib_mounted(&r, stock))
		return 0;
	if (h->read_file(h->ctx, patched, b, sizeof(b)) <= 0) {
		fprintf(o, "%s%s: %s is not in the image: %s\n", pfx, what, patched, stock_effect);
		return -1;
	}
	if ((rc = h->bind_mount(h->ctx, patched, stock))) {
		fprintf(o, "%s%s: mounting %s over %s: %s\n", pfx, what, patched, stock,
			strerror(-rc));
		return -1;
	}
	fprintf(o, "%s%s: %s mounted over %s: %s\n", pfx, what, patched, stock, effect);
	return 0;
}

int rl_sync(const struct hw *h, const char *pfx, FILE *o)
{
	return patch_sync(h, RL_STOCK, RL_PATCHED, "omci rate limiter",
			  "the OLT's rate limits use CIR alone (0 kbps when it sets only PIR)",
			  "the OLT's rate limits use max(CIR,PIR)", pfx, o);
}

void rl_state(const struct hw_ro *h, FILE *out)
{
	fprintf(out, "%s\n",
		lib_mounted(h, RL_STOCK) ? "max(CIR,PIR) (patched)"
					 : "CIR (stock; 0 kbps when the OLT sets only PIR)");
}

int rg_sync(const struct hw *h, const char *pfx, FILE *o)
{
	return patch_sync(h, RG_STOCK, RG_PATCHED, "pf_rg",
			  "VLANs keep the untag set RG had (a VLAN the OLT adds to "
			  "untagged frames reaches the LAN port tagged)",
			  "VLAN untag sets as the OLT's rules ask", pfx, o);
}

void rg_state(const struct hw_ro *h, FILE *out)
{
	fprintf(out, "%s\n",
		lib_mounted(h, RG_STOCK) ? "untag-write patch loaded"
					 : "stock (VLAN untag sets not written)");
}
