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
 * line format is a stick's: a rule's "Index: N" line is followed by a
 * "=====" line and only then by its "direction:" and filter lines, so a
 * "=====" line ends nothing; the next "Index:", "Application ID" line,
 * "#####" or "...End." does. */
#ifndef ODI_L2HINT_H
#define ODI_L2HINT_H

#include <stdio.h>

#define L2_MAX 8 /* rules kept; more are counted */

struct l2rule {
	int index;
	int cvid;   /* the C-VID the rule takes from the LAN, -1 untagged */
	int ponvid; /* the C-VID it sends to the PON (an Assign, Copy from
		     * 1st/2nd tag or Assign from internal VID action's "Ctag
		     * VID"), -1 none (Transparent, or no C-tag action) */
};

void l2_scan_start(void);
/* One kernel log line; nothing when no scan is running. */
void l2_kmsg(const char *line);
/* End the scan: the upstream rules for the LAN port (at most L2_MAX in r)
 * and their count, or -1 when no scan was running. */
int l2_scan_end(struct l2rule *r);
/* The last scan's rules from the run file (at most L2_MAX in r) and
 * their count, or -1 when there is none; *vid (may be NULL) the
 * vlan.vid the scan was made under, 0 when vlan.mode was not pvid. */
int l2_load(struct l2rule *r, int *vid);
/* Keep a scan's result and vid (vlan.vid in vlan.mode pvid, else 0) in
 * the run file; 0 or -1. */
int l2_save(const struct l2rule *r, int n, int vid);
/* The hint, one line: lead, then what the rules expect. Under vlan.mode
 * auto, when they are a single C-VID translation, the pvid setting that
 * makes an untagged router work; under pvid, the manual rule omci_app
 * made ("upstream untagged UNI 0 -> VID 66 (rule 255)"), and a warning
 * when it is not the one vlan.vid asks for. */
void l2_hint(const char *lead, FILE *out);

/* /proc/lan_sds/eeprom gives a read nothing back on a stick: like
 * /proc/omci/l2, what it has goes to the kernel log. odi daemon starts a
 * capture, reads the file, and a few seconds later keeps every kernel
 * line logd fed it meanwhile (level and stamp cut) in P_EEPROMLOG, which
 * `odi show optics` parses (sfp_a0_parse) when the file itself is
 * empty. At most EEP_LOG_MAX bytes; lines past it are dropped. */
#define EEP_LOG_MAX 4096
void eep_scan_start(void);
void eep_kmsg(const char *line);
/* The bytes kept, or -1 (no capture running, or the write failed). */
int eep_scan_end(void);

#endif
