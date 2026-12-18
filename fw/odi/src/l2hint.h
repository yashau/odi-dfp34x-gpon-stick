/* What the OLT's VLAN rules expect on the LAN port: a hint for `odi show
 * status` and `odi probe`; it changes nothing.
 *
 * Reading /proc/omci/l2 makes pf_rg print the OMCI L2 service rules to the
 * kernel log (pf_rtl96xx_DumpL2Serv, rg_cf_show): an "Application ID: %d,
 * uniMask: %u, ..." line for each service, then for each of its rules
 * "Index: %d", "direction: Upstream", the filter ("TagVID: %d", "UNI:
 * %d", ...), "Upstream action: " and the actions ("Ctag VID action: %s",
 * "Ctag VID: %d", ...). odi daemon starts a scan and reads the file; logd
 * feeds it every kernel line; the daemon ends the scan a few seconds later
 * and keeps the upstream rules for the LAN port (UNI 0) in a run file. The
 * line format is taken from pf_rg's format strings, not yet from a capture. */
#ifndef ODI_L2HINT_H
#define ODI_L2HINT_H

#include <stdio.h>

#define L2_MAX 8 /* rules kept; more are counted */

struct l2rule {
	int index;
	int cvid;   /* the C-VID the rule takes from the LAN, -1 untagged */
	int ponvid; /* the C-VID it assigns towards the PON, -1 none */
};

void l2_scan_start(void);
/* One kernel log line; nothing when no scan is running. */
void l2_kmsg(const char *line);
/* End the scan: the upstream rules for the LAN port (at most L2_MAX in r)
 * and their count, or -1 when no scan was running. */
int l2_scan_end(struct l2rule *r);
/* The last scan's rules from the run file (at most L2_MAX in r) and
 * their count, or -1 when there is none. */
int l2_load(struct l2rule *r);
/* Keep a scan's result in the run file; 0 or -1. */
int l2_save(const struct l2rule *r, int n);
/* The hint, one line: lead, then what the rules expect, and when they are
 * a single C-VID translation, the pvid setting that makes an untagged
 * router work. */
void l2_hint(const char *lead, FILE *out);

#endif
