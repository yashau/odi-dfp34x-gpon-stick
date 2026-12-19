/* Paths, atomic file writes, time. */
#ifndef ODI_UTIL_H
#define ODI_UTIL_H

#include <stddef.h>

enum {
	P_CFGDIR,      /* /var/config (JFFS2, both banks) */
	P_STARTUP,     /* odi.toml */
	P_STARTUP_PREV,/* odi.toml.prev: rollback point for a reboot-class apply */
	P_MARKER,      /* odi.confirm: confirm state that must survive a reboot */
	P_RUNDIR,      /* /var/run/odi (RAM) */
	P_APPLIED,
	P_PENDING,
	P_ROLLBACK,    /* applied config to roll back to */
	P_STATE,       /* confirm state */
	P_LOCK,
	P_AUTHKEYS,    /* authorized_keys dropbear reads */
	P_BAKED_KEYS,  /* keys built into the image */
	P_BOOTED,      /* run dir: the reboot-class keys odi init booted with (ctl.h) */
	P_XML_HS,      /* stock lastgood_hs.xml (identity, MAC, MAC_KEY, SerDes) */
	P_XML_CS,      /* stock lastgood.xml (everything else) */
	P_STARTUP_RST, /* odi.toml moved aside by rst2dfl=1 */
	P_HOSTKEY,     /* dropbear host key, generated on first boot */
	P_OMCI_MIB,    /* omci_mib.cfg copy omci_app reads */
	P_OMCI_OPT,    /* omci_custom_opt.conf copy */
	P_DAEMONPID,   /* odi daemon's pid */
	P_FLASHSET,    /* values omci_app set with `flash set` (RAM only) */
	P_CFGFAIL,     /* present when the config partition did not mount */
	P_GUARD,       /* trial guard state (trial boot of a new bank) */
	P_INITDONE,    /* `odi init` finished: its exit status */
	P_LOGRING,     /* the log ring odi daemon writes, `odi log` reads (RAM) */
	P_TIME,        /* clock state: unsynced, restored or synced (RAM) */
	P_CLOCK,       /* fake-hwclock: the time saved across a reboot (flash) */
	P_OMCIOUT,     /* FIFO with omci_app's stdout and stderr */
	P_RESOLV,      /* resolv.conf; /etc/resolv.conf links here */
	P_RECOVERY,    /* odi daemon's PON stall recovery state, for odi show pon */
	P_L2CHIP,      /* the chip's own MAC ageing and flush, read at boot */
	P_BOOTS,       /* config dir: boots in a row that were not healthy (safe.h) */
	P_SAFE,        /* run dir: this boot is in safe mode; holds the reason */
	P_RGLAN,       /* run dir: the RG LAN interface indices odi added */
	P_ARPFAIL,     /* run dir: the ARP copy adds that failed (pin.h) */
	P_BRREADD,     /* run dir: eth0.2 added back to br0 since boot (pin.h) */
	P_L2RULES,     /* run dir: the OLT's upstream rules for the LAN port (l2hint.h) */
	P_SFPAPP,      /* run dir: odi daemon's count of messages for user app 5 */
	P_EEPROMLOG,   /* run dir: /proc/lan_sds/eeprom as its read printed it (l2hint.h) */
	P_NPATHS
};

/* ODI_CONFIG_DIR and ODI_RUN_DIR override the two directories. */
const char *odi_path(int which);
#ifdef ODI_FAKE_HW
void odi_path_reset(void); /* tests: the directories changed */
#endif

/* Write via a temp file in the same directory, fsync, rename, fsync the
 * directory. Skips the write (returns 1) if the file already holds
 * exactly data: the config partition is NOR flash. 0 written, -1 error
 * (errno set). */
int atomic_write(const char *path, const char *data, size_t len);

int ensure_dir(const char *path);

/* The decimal number s starts with (after blanks and a sign), like atoll()
 * but defined for every input: no digits gives 0, a value outside lo..hi
 * the nearest bound. For numbers from odi's own state files and procfs. */
long long str_num(const char *s, long long lo, long long hi);

/* The stock release odi's image is built on: the first word of the
 * stock /etc/version ("V1.1.4-250620 --  Fri Jun 20 ..."), "unknown" if
 * there is none; cut to cap - 1 bytes. */
void stock_base(const char *version_file, char *out, size_t cap);

/* One /proc/mtd line, `mtd<n>: <size> <erasesize> "<name>"` (sizes in
 * hex): 0 with *idx, *size and *name (at the opening quote) set, or -1. */
int mtd_line(const char *line, int *idx, unsigned long *size, const char **name);
/* "00:11:22:aa:bb:cc" (nothing after it) into m: 0, or -1. */
int parse_mac(const char *s, unsigned char m[6]);
long long mono_now(void);
long long mono_ms(void);

/* UTC time as text, without strftime(): TF_ISO "2026-12-16T10:00:00",
 * TF_DATE "2026-12-16 10:00:00", TF_BSD "Dec 16 10:00:00" (RFC 3164). */
enum { TF_ISO, TF_DATE, TF_BSD };
void fmt_time(long long sec, int style, char *buf, size_t cap);
/* Signed microseconds as seconds: "+1.000250", "-0.000003". */
void fmt_secs(long long us, int sign, char *buf, size_t cap);

/* n random bytes from /dev/urandom (time and pid mixed in if that
 * fails: the stick's kernel predates getrandom()). */
void rand_bytes(void *buf, size_t n);

/* /dev/log, /proc/kmsg, /dev/kmsg; ODI_DEVLOG, ODI_PROCKMSG and
 * ODI_DEVKMSG override them. A host build (tests) defaults to files in
 * the run directory instead, never the host's own. */
enum { SP_DEVLOG, SP_PROCKMSG, SP_DEVKMSG };
const char *sys_path(int which);

/* One line into the kernel log (sys_path(SP_DEVKMSG)):
 * "<level>" and the text; odi daemon reads it back from /proc/kmsg. */
void kmsg_line(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Marks a deliberate fall-through between switch labels: GCC accepts a
 * comment, clang's -Wimplicit-fallthrough only this. */
#define FALLTHROUGH __attribute__((fallthrough))

/* An argument for execv(). Its char *const argv[] is that way only for
 * compatibility with pre-const C: POSIX guarantees exec does not modify
 * the strings. So this is the one place a const is dropped. */
static inline char *exec_arg(const char *s)
{
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"
	return (char *)s;
#pragma GCC diagnostic pop
}

#endif
