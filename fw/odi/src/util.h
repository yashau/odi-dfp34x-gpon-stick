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
long long mono_now(void);

#endif
