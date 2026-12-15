/* omci_app's command line, rendered from the config the way stock
 * /etc/runomci.sh renders it from the mib store. */
#ifndef ODI_OMCI_H
#define ODI_OMCI_H

#include <stddef.h>

#include "cfg.h"

#ifndef ODI_OMCI_APP
#define ODI_OMCI_APP "/bin/omci_app"
#endif

#define OMCI_ARGV_MAX 48

struct omci_argv {
	int argc;
	char *argv[OMCI_ARGV_MAX + 1];
	char buf[512];
	size_t used;
};

/* 0, or -1 with err set (e.g. no GPON serial). */
int omci_build_argv(const struct cfg *c, struct omci_argv *a, char *err, size_t cap);

/* What `flash get OMCI_SW_VER1/2` and `OMCC_VER` answer: omci.olt_mode
 * turned into versions the way stock libmib checkOMCImib() does it.
 *
 *   generic (0): the U-Boot sw_version0/1 (chk_swver.sh puts
 *                /etc/version there when both are 0), OMCC 0x80
 *   huawei  (1): V1R007C00S001 twice, OMCC 0x86
 *   zte     (2): V1.7.1 twice, OMCC 0xa0
 *   custom  (3): V1.7.1 twice, OMCC 0x80 (stock: editable defaults)
 *
 * (libmib OMCI_SW_VER_DEF, OMCC_VER_DEF; OMCI_TM_OPT_DEF is 2 for every
 * mode, so omci.tm_option stands alone.) A non-empty omci.sw_version
 * item or a non-zero omci.omcc_version overrides the table in any mode.
 * env_ver: the two U-Boot values (NULL if unreadable); etc_version: the
 * image's /etc/version (NULL if unreadable). */
struct omci_vers {
	char sw[2][16];
	int omcc;
};

void omci_versions(const struct cfg *c, const char *const env_ver[2],
		   const char *etc_version, struct omci_vers *v);

/* The two files omci_app reads from /var/config at start.
 *
 * omci_custom_opt.conf (libomci_fal loads the feature plugins it names
 * and hands them the option): rendered from omci.feature_options in the
 * stock format, "<module 0-3> <feature, 8 hex> <option, hex>" per line.
 * omci_mib.cfg: the image's file (base, blen bytes) with the
 * omci.mib_cfg lines appended.
 * Both return the length, or (size_t)-1 if it does not fit in cap. */
size_t omci_render_opt(const struct cfg *c, char *buf, size_t cap);
size_t omci_render_mib(const struct cfg *c, const char *base, size_t blen, char *buf,
		       size_t cap);

#endif
