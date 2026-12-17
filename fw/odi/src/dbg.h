/* The debug build's persistent boot log (make DEBUG=1, ODI_DEBUG=1
 * fw/build-image.sh; docs/first-flash.md, "Debug image"). Nothing here is
 * compiled into a normal build: callers wrap every use in
 * #ifdef ODI_DEBUG, so a normal odi is byte-identical with or without
 * this file.
 *
 * Everything goes to <config dir>/odi-debug/ (/var/config/odi-debug on
 * the stick: the config partition both banks mount, so stock can read it
 * after a rollback). Each boot gets a number n (odi-debug/seq) and four
 * files, boot-<n>.log (odi init's output, rcS and inittab stages, PON
 * state changes, reboot reasons), snap-<n>.log (the snapshots
 * /etc/odi/debug.sh takes at its regular pace), fast-<n>.log (its 1 s
 * snapshots after a PON state change) and link-<n>.log (its regular
 * snapshots once the host link is up, with the kernel's network path).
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
#define DBG_TOTAL_MAX 65536u /* everything under odi-debug */
#define DBG_FREE_MIN 65536u  /* free space the partition always keeps */
/* boot-<n>.log holds odi init, the PON state changes, the daemon's host
 * SerDes search and the reboot reason: what it may still grow by under
 * its cap is kept free of snapshots (dbg_append), so they cannot starve
 * it. A fast window (1 s snapshots, 30 s) is about 16 KiB. */
#define DBG_BOOT_MAX 16384u /* one boot's boot-<n>.log */
#define DBG_SNAP_MAX 16384u /* one boot's snap-<n>.log (every 10 s, then 60 s) */
#define DBG_FAST_MAX 16384u /* one boot's fast-<n>.log (1 s after an O-state change) */
/* link-<n>.log holds the snapshots after the host link came up: like the
 * boot log's, what it may still grow by under its cap is kept free of
 * snap and fast appends, so the snapshots before the link (and the fast
 * windows) are the ones refused when the total runs short. */
#define DBG_LINK_MAX 16384u /* one boot's link-<n>.log */
#define DBG_RING 4           /* boots kept, this one included */
#define DBG_RESERVE 160u     /* room kept in each cap for the "cap reached" line */
#define DBG_PENDING_MAX 2048u /* boot lines held in RAM before dbg_open() */

enum { DBG_BOOT, DBG_SNAP, DBG_FAST, DBG_LINK };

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

/* "reboot: <why> at up <s>" into boot-<n>.log, fsynced, before odi
 * reboots the stick. A boot log without one ended in a watchdog reset,
 * a kernel panic, a power cut, or a reboot odi did not make. */
void dbg_reboot(const char *why);

/* Append len bytes to this boot's file of that kind within the caps. 0
 * written, 1 dropped (a cap or the free-space margin; the first drop
 * writes a "cap reached" line), -1 error. */
int dbg_append(int kind, const char *data, size_t len);

/* odi-debug/skip-rg exists: odi init leaves pf_rg.ko and /proc/rg alone. */
int dbg_skip_rg(void);

/* `odi debug-probe state|switch`: read-only RTDRV gets for debug.sh.
 * state: two lines, "pon O<n> sd=.. sync=.. alarms=.. rx=..dBm" and
 * "host up|down (<what the reads saw>)" (rt_host_link, the trial
 * guard's check).
 * switch: storm control (global enables, per port type enable/meter),
 * the meters those use, and the port MIB counters of the LAN, PON and
 * CPU ports. */
int cmd_debug_probe(int argc, char **argv);

/* `odi debug-log boot|snap|fast|link [text...]`: the text, or stdin (at most 8 KiB),
 * appended; boot lines get the uptime in front. Before odi init has
 * decided, boot lines go to debug-pending. 0, 1 when there is no log
 * this boot (or a snapshot before odi init decided), 2 on bad usage. */
int cmd_debug_log(int argc, char **argv);

#endif
#endif
