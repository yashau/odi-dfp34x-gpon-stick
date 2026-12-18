/* The debug build's persistent boot log (make DEBUG=1, ODI_DEBUG=1
 * fw/build-image.sh; docs/first-flash.md, "Debug image"). Nothing here is
 * compiled into a normal build: callers wrap every use in
 * #ifdef ODI_DEBUG, so a normal odi is byte-identical with or without
 * this file.
 *
 * Everything goes to <config dir>/odi-debug/ (/var/config/odi-debug on
 * the stick: the config partition both banks mount, so stock can read it
 * after a rollback). Each boot gets a number n (odi-debug/seq) and these
 * files: boot-<n>.log (odi init's output, rcS and inittab stages, PON
 * state changes, the daemon's lines, reboot reasons), pon-<n>.log (from
 * the first O5 on: the whole state at O5, 10 s and 30 s later, 1 s
 * counters for 20 s, and the daemon's management ladder), and three
 * rings of snapshots /etc/odi/debug.sh takes: snap-<n>.log (at its
 * regular pace), fast-<n>.log (1 s snapshots after a PON state change)
 * and link-<n>.log (the regular snapshots once the host link is up, with
 * the kernel's network path).
 *
 * boot-<n>.log and pon-<n>.log keep their first bytes (later appends are
 * dropped with a "cap reached" line). A ring keeps its newest bytes
 * instead: two files, <kind>-<n>.log (the newer) and <kind>-<n>.log.1
 * (the older), of at most half its cap each. An append that does not fit
 * the newer one renames it over the older (dropping what that held) and
 * starts a new one, so a power cut leaves the last minutes before it on
 * flash. Read .log.1, then .log.
 *
 * Every append is fsynced and stays inside the caps below; nothing is
 * written once the partition would have less than DBG_FREE_MIN free.
 *
 * The run directory says what this boot's log is: debug-boot holds n, or
 * 0 when odi init found no log this boot. Before odi init has decided,
 * boot lines (rcS's breadcrumbs) wait in debug-pending (RAM, at most
 * DBG_PENDING_MAX), which dbg_open() moves into boot-<n>.log. */
#ifndef ODI_DBG_H
#define ODI_DBG_H

#ifdef ODI_DEBUG

#include <stddef.h>

#define DBG_DIR "odi-debug"
#define DBG_TOTAL_MAX 90112u /* everything under odi-debug: 88 KiB */
#define DBG_FREE_MIN 65536u  /* free space the partition always keeps */
/* boot-<n>.log holds odi init, the PON state changes, the daemon's lines
 * and the reboot reason: what it may still grow by under its cap is kept
 * free of snapshots (dbg_append), so they cannot starve it. */
#define DBG_BOOT_MAX 16384u /* one boot's boot-<n>.log */
/* The rings: both files together. A ring that is full only turns over,
 * so it needs no more room; one that is not full yet grows within what
 * the total leaves it, and turns over early when that runs short. A
 * ring's file holds one fast window (debug.sh caps each at about 8 KiB),
 * so the window before the newest stays whole. */
#define DBG_SNAP_MAX 16384u /* snap-<n>.log ring (every 10 s, then 60 s) */
#define DBG_FAST_MAX 16384u /* fast-<n>.log ring (1 s after an O-state change) */
/* link-<n>.log holds the snapshots after the host link came up: like the
 * boot log's, what it may still grow by under its cap is kept free of
 * snap and fast appends, so the snapshots before the link (and the fast
 * windows) are the ones refused when the total runs short. */
#define DBG_LINK_MAX 16384u /* link-<n>.log ring */
/* pon-<n>.log holds the O5 capture (debug.sh: three state dumps and
 * 20 s of 1 s counters from the first O5) and the daemon's ladder lines.
 * Nothing writes it before then, and what it may still grow by is kept
 * free of every other file's appends, the boot log's too, and it keeps
 * none of theirs: however full the total is when O5 comes, the capture
 * still lands. */
#define DBG_PON_MAX 20480u
#define DBG_RING 4           /* boots kept, this one included */
#define DBG_RESERVE 160u     /* room kept in boot-<n>.log's cap for the "cap reached" line */
#define DBG_PENDING_MAX 2048u /* boot lines held in RAM before dbg_open() */

enum { DBG_BOOT, DBG_SNAP, DBG_FAST, DBG_LINK, DBG_PON };

/* After the config partition mounted: number this boot, drop the boots
 * that fall out of the ring, and write the lines odi init printed before
 * the mount. 0, or -1 (errno set; then nothing is written this boot). */
int dbg_open(void);

/* No persistent log this boot (the config partition did not mount, or
 * dbg_open() failed): later boot lines are refused, not held in RAM. */
void dbg_off(void);

/* One line of odi init's output: kept in RAM until dbg_open(), then
 * appended with the uptime in front. Step headers also get a line with
 * the previous step's duration and how many problem lines it printed. */
void dbg_init_line(const char *line);

/* A line for boot-<n>.log with the uptime in front (stateless: the trial
 * guard, a forked process, uses it too). */
void dbg_note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* A line for pon-<n>.log with the uptime in front, once the O5 capture
 * has started that file (the daemon's ladder); 0, 1 not written (no
 * pon-<n>.log yet, or its cap), -1 error. */
int dbg_pon_line(const char *line);

/* "reboot: <why> at up <s>" into boot-<n>.log, fsynced, before odi
 * reboots the stick. A boot log without one ended in a watchdog reset,
 * a kernel panic, a power cut, or a reboot odi did not make. */
void dbg_reboot(const char *why);

/* Append len bytes to this boot's file of that kind within the caps. A
 * ring turns over when the append does not fit its newer file, and also
 * first when fresh is set and that file is not empty (a fast window
 * starts at the top of a file, so the one before it stays whole). 0
 * written, 1 dropped (a cap, the total or the free-space margin; boot-<n>.log's
 * first drop writes a "cap reached" line, a ring's says "no room"), -1
 * error. */
int dbg_append(int kind, const char *data, size_t len, int fresh);

/* odi-debug/skip-rg exists: odi init leaves pf_rg.ko and /proc/rg alone. */
int dbg_skip_rg(void);

/* `odi debug-probe state|switch|pon|counters`: read-only RTDRV gets
 * for debug.sh.
 * state: two lines, "pon O<n> sd=.. sync=.. alarms=.. rx=..dBm" and
 * "host up|down (<what the reads saw>)" (rt_host_link, the trial
 * guard's check).
 * switch: storm control (global enables, per port type enable/meter),
 * the meters those use, and the port MIB counters of the LAN, PON and
 * CPU ports.
 * pon: the O5 capture's state dump: switch plus each port's VLAN ingress
 * (accepted frames, filtering) and ACL state, the whole VLAN table of
 * the switch and of RG as ranges of equal VLANs, every switch and RG
 * share meter, and the switch ACL entries in use.
 * counters: one line, the O5 capture's 1 s counters (eth0.2 and br0
 * rx/tx, the LAN and CPU ports' in/out/drops, ICMP echoes in and
 * replies out). */
int cmd_debug_probe(int argc, char **argv);

/* `odi debug-log [--fresh] boot|snap|fast|link|pon [text...]`: the text,
 * or stdin (at most 16 KiB), appended; boot lines get the uptime in
 * front; --fresh turns a ring over first (dbg_append; a snapshot bigger
 * than a ring's file is dropped with a "too big" line). Before odi init has
 * decided, boot lines go to debug-pending. 0, 1 when there is no log
 * this boot (or a snapshot before odi init decided), 2 on bad usage. */
int cmd_debug_log(int argc, char **argv);

#endif
#endif
