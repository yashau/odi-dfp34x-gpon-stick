/* The OLT's upstream rules for the LAN port, from pf_rg's dump in the
 * kernel log (l2hint.h). */
#include "l2hint.h"

#include <string.h>

#include "util.h"

static struct {
	int on, app_uni0, n;
	int have, us, index, cvid, uni, assign, ponvid; /* the rule being read */
	struct l2rule r[L2_MAX];
} sc;

void l2_scan_start(void)
{
	memset(&sc, 0, sizeof(sc));
	sc.on = 1;
	sc.app_uni0 = 1;
}

/* the decimal number p starts with, after spaces; -1 none; capped well
 * above any VID, port or rule index */
static long lead_num(const char *p)
{
	long v = 0;
	int any = 0;

	while (*p == ' ')
		p++;
	for (; *p >= '0' && *p <= '9' && v < 10000000; p++, any = 1)
		v = v * 10 + (*p - '0');
	return any ? v : -1;
}

static const char *after(const char *line, const char *key)
{
	const char *p = strstr(line, key);

	return p ? p + strlen(key) : NULL;
}

/* The rule read so far, kept when it is upstream and for UNI 0: its own
 * UNI filter, else its service's uniMask. */
static void commit(void)
{
	if (sc.have && sc.us && (sc.uni >= 0 ? sc.uni == 0 : sc.app_uni0)) {
		if (sc.n < L2_MAX) {
			sc.r[sc.n].index = sc.index;
			sc.r[sc.n].cvid = sc.cvid;
			sc.r[sc.n].ponvid = sc.ponvid;
		}
		sc.n++;
	}
	sc.have = 0;
}

static int vid_ok(long v)
{
	return v >= 0 && v <= 4095;
}

void l2_kmsg(const char *line)
{
	const char *p;
	long v;

	if (!sc.on)
		return;
	if ((p = after(line, "uniMask: "))) {
		commit();
		sc.app_uni0 = (int)(lead_num(p) & 1);
	} else if ((p = after(line, "Index: "))) {
		commit();
		sc.have = 1;
		sc.us = sc.assign = 0;
		sc.index = (int)lead_num(p);
		sc.cvid = sc.uni = sc.ponvid = -1;
	} else if (strstr(line, "=====") || strstr(line, "#####")) {
		commit();
	} else if (!sc.have) {
		return;
	} else if ((p = after(line, "direction: "))) {
		sc.us = !strncmp(p, "Upstream", 8);
	} else if (strstr(line, "Upstream action:")) {
		sc.us = 1;
	} else if (strstr(line, "Downstream action:")) {
		sc.us = 0;
	} else if ((p = after(line, "TagVID: "))) {
		v = lead_num(p);
		sc.cvid = vid_ok(v) ? (int)v : -1;
	} else if ((p = after(line, "UNI: "))) {
		sc.uni = (int)lead_num(p);
	} else if ((p = after(line, "Ctag VID action: "))) {
		/* "Assign", not "Assign from internal VID" */
		sc.assign = !strncmp(p, "Assign", 6) && strspn(p + 6, " \r\n") == strlen(p + 6);
	} else if (sc.assign && (p = after(line, "Ctag VID: "))) {
		v = lead_num(p);
		sc.ponvid = vid_ok(v) ? (int)v : -1;
		sc.assign = 0;
	}
}

int l2_scan_end(struct l2rule *r)
{
	if (!sc.on)
		return -1;
	commit();
	sc.on = 0;
	memcpy(r, sc.r, sizeof(sc.r));
	return sc.n;
}

int l2_save(const struct l2rule *r, int n)
{
	char b[64 + 40 * L2_MAX];
	size_t o;
	int i;

	o = (size_t)snprintf(b, sizeof(b), "rules %d\n", n);
	for (i = 0; i < n && i < L2_MAX; i++)
		o += (size_t)snprintf(b + o, sizeof(b) - o, "%d %d %d\n", r[i].index, r[i].cvid,
				      r[i].ponvid);
	if (ensure_dir(odi_path(P_RUNDIR)))
		return -1;
	return atomic_write(odi_path(P_L2RULES), b, o) < 0 ? -1 : 0;
}

/* The next space-separated number of *p, -1 or more; 0 when there is
 * none. */
static int field(const char **p, int *v)
{
	const char *s = *p;
	int neg;

	while (*s == ' ')
		s++;
	neg = *s == '-';
	if (lead_num(s + neg) < 0)
		return 0;
	*v = (int)lead_num(s + neg) * (neg ? -1 : 1);
	s += neg;
	while (*s >= '0' && *s <= '9')
		s++;
	*p = s;
	return *v >= -1;
}

/* The run file; -1 when there is none (no scan yet this boot). */
int l2_load(struct l2rule *r)
{
	char line[96];
	FILE *f = fopen(odi_path(P_L2RULES), "r");
	int n = -1, k = 0;

	if (!f)
		return -1;
	if (fgets(line, sizeof(line), f) && !strncmp(line, "rules ", 6))
		n = (int)lead_num(line + 6);
	while (k < n && k < L2_MAX && fgets(line, sizeof(line), f)) {
		const char *p = line;

		if (!field(&p, &r[k].index) || !field(&p, &r[k].cvid) || !field(&p, &r[k].ponvid))
			break;
		k++;
	}
	fclose(f);
	/* a short file: the rules it has */
	return n < 0 ? -1 : k < n && k < L2_MAX ? k : n;
}

static void rule_text(const struct l2rule *r, FILE *out)
{
	if (r->cvid >= 0)
		fprintf(out, "C-VID %d", r->cvid);
	else
		fprintf(out, "untagged");
	if (r->ponvid >= 0)
		fprintf(out, " -> PON %d", r->ponvid);
	else
		fprintf(out, " -> PON as is");
}

void l2_hint(const char *lead, FILE *out)
{
	struct l2rule r[L2_MAX];
	int n = l2_load(r), i;

	fprintf(out, "%s", lead);
	if (n < 0) {
		fprintf(out, "OLT rules not read yet (odi daemon reads /proc/omci/l2 in O5)\n");
		return;
	}
	if (n == 0) {
		fprintf(out, "no upstream OLT rule for the LAN port\n");
		return;
	}
	if (n == 1) {
		if (r[0].cvid >= 0)
			fprintf(out, "OLT expects C-VID %d on LAN (rule %d -> PON ", r[0].cvid,
				r[0].index);
		else
			fprintf(out, "OLT expects untagged on LAN (rule %d -> PON ", r[0].index);
		if (r[0].ponvid >= 0)
			fprintf(out, "%d)", r[0].ponvid);
		else
			fprintf(out, "as is)");
		if (r[0].cvid >= 0 && r[0].ponvid > 0)
			fprintf(out, "; untagged router possible: vlan.mode pvid, vlan.vid %d",
				r[0].ponvid);
		fprintf(out, "\n");
		return;
	}
	fprintf(out, "OLT has %d upstream rules for the LAN port: ", n);
	for (i = 0; i < n && i < L2_MAX; i++) {
		fprintf(out, "%s", i ? ", " : "");
		rule_text(&r[i], out);
		fprintf(out, " (rule %d)", r[i].index);
	}
	fprintf(out, "%s\n", n > L2_MAX ? ", ..." : "");
}
