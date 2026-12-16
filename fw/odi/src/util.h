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
	P_REBOOTREQ,   /* keys waiting for a reboot */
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
	P_RECOVERY,    /* odi daemon's PON stall recovery state, for odi show pon */
	P_L2CHIP,      /* the chip's own MAC ageing and flush, read at boot */
	P_NPATHS
};

/* ODI_CONFIG_DIR and ODI_RUN_DIR override the two directories. */
const char *odi_path(int which);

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

/* One /proc/mtd line, `mtd<n>: <size> <erasesize> "<name>"` (sizes in
 * hex): 0 with *idx, *size and *name (at the opening quote) set, or -1. */
int mtd_line(const char *line, int *idx, unsigned long *size, const char **name);
long long mono_now(void);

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
