/* omci_app's command line, rendered from the config the way stock
 * /etc/runomci.sh renders it from the mib store. */
#ifndef ODI_OMCI_H
#define ODI_OMCI_H

#include <stddef.h>
#include <stdint.h>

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

/* -p for identity.ploam_password (validated, non-empty): omci_app
 * hex-decodes -p whatever it holds (toupper, '0'..'9', 'A'..'F', no
 * check; omci_app 405870) and keeps its first 10 bytes (4060e4..
 * 406194). 20 hex digits go as they are; a shorter password is
 * hex-encoded and padded with 00 to 10 bytes, as stock boa stores its
 * ASCII format (boa 41c330..41c41c: the bytes into a zeroed 10-byte
 * buffer, then "%02x" x 10). out: 21 bytes. */
void omci_ploam_hex(const char *pw, char *out);

/* A stock GPON_PLOAM_PASSWD as identity.ploam_password: what omci_app
 * makes of it as -p (runomci.sh passes it as is), in 20 hex digits.
 * strlen/2 bytes decoded into omci_app's 11-byte buffer, the first 10
 * kept, the rest 0; an odd last digit is ignored. "" stays "". -1 for a
 * value omci_app would misread: a non-hex character (it decodes it
 * anyway) or more than 23 characters (strlen/2 past the buffer). out:
 * 21 bytes. */
int omci_ploam_from_stock(const char *v, char *out);

/* What `flash get OMCI_SW_VER1/2` and `OMCC_VER` answer: omci.olt_mode
 * turned into versions the way stock libmib checkOMCImib() does it.
 *
 *   generic (0): the U-Boot sw_version0/1, OMCC 0x80. A 0 or unset
 *                one is OMCI_STOCK_SW_VERSION: stock chk_swver.sh puts
 *                the stock /etc/version there when both are 0, and
 *                odi install leaves the variables alone, so the OLT
 *                never sees 0 or odi's version (decision 30).
 *   huawei  (1): V1R007C00S001 twice, OMCC 0x86
 *   zte     (2): V1.7.1 twice, OMCC 0xa0
 *   custom  (3): V1.7.1 twice, OMCC 0x80 (stock: editable defaults)
 *
 * (libmib OMCI_SW_VER_DEF, OMCC_VER_DEF; OMCI_TM_OPT_DEF is 2 for every
 * mode, so omci.tm_option stands alone.) A non-empty omci.sw_version
 * item or a non-zero omci.omcc_version overrides the table in any mode.
 * env_ver: the two U-Boot values (NULL if unreadable). */
struct omci_vers {
	char sw[2][16];
	int omcc;
};

/* The stock 2IY3 /etc/version's first word (V1.1.4-250620), what
 * chk_swver.sh writes: a constant, not read from the image. */
#define OMCI_STOCK_SW_VERSION "V1.1.4-250620"

void omci_versions(const struct cfg *c, const char *const env_ver[2], struct omci_vers *v);

/* The two files omci_app reads from /var/config at start.
 *
 * omci_custom_opt.conf (libomci_fal loads the feature plugins it names
 * and hands them the option): rendered from omci.feature_options in the
 * stock format, "<module 0-3> <feature, 8 hex> <option, hex>" per line.
 * omci_mib.cfg: the image's file, already in buf (blen bytes), with the
 * omci.mib_cfg lines appended in place.
 * Both return the length, or (size_t)-1 if it does not fit in cap. */
size_t omci_render_opt(const struct cfg *c, char *buf, size_t cap);
size_t omci_render_mib(const struct cfg *c, char *buf, size_t blen, size_t cap);

/* A command for the running omci_app, as `omcicli` sends it: libomci_api
 * OMCI_SendMsg(OMCI_MSGQ_KEY, type 4, priority 2, data, 240) builds this
 * header (omci_CreateMsg) and msgsnd()s it, IPC_NOWAIT, to the SysV queue
 * omci_app made with that key; on EAGAIN it tries 3 more times, 100 ms
 * apart (OMCI_SendToMsgQ). */
#define OMCI_MSGQ_KEY 0x800

struct omci_msg {
	long mtype;           /* the priority: 2 */
	uint32_t rsv;
	uint32_t type;        /* 4: an omcicli command */
	uint32_t src;
	uint32_t len;         /* header (20 bytes on the stick) + data */
	uint32_t data[60];    /* data[0]: the command */
};

/* `omcicli mib reset`: command 32. omci_app runs OMCI_MibReset_Cmd
 * (omci_wrapper_resetMib, then OMCI_ResetMib), as for an OLT MIB reset
 * but with no reply. omci_app's start does neither. */
void omci_mib_reset_msg(struct omci_msg *m);

#endif
