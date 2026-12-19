/* The key registry: every knob odi.toml may hold, its type, range,
 * default, apply class and backend. Static, read-only data. */
#ifndef ODI_REG_H
#define ODI_REG_H

#include <stddef.h>

enum vtype { VT_BOOL = 1, VT_INT, VT_STR, VT_ENUM, VT_LIST };

/* Apply classes (docs/custom-firmware.md, "Config model"). */
enum aclass { AC_LIVE = 1, AC_REBOOT };

/* Backends: what `odi config apply` has to drive when a key changes. */
enum backend {
	BK_NONE = 0,
	BK_OMCI,     /* omci_app argv / flash answers: restart omci_app */
	BK_STORM,    /* rtdrv storm control */
	BK_MAXFRAME, /* rtdrv max packet length */
	BK_L2,       /* rtdrv MAC table ageing, learning limit, flush */
	BK_MGMT,     /* br0 address, VLAN, gateway */
	BK_SSHKEYS,  /* authorized_keys file */
	BK_DAEMON,   /* read by `odi daemon` on its next pass */
	BK_BOOT,     /* read only at boot */
	BK_PORT,     /* rtdrv MAC force on the host port */
	BK_COUNT
};

#define KF_CONFIRM 0x1 /* a change needs `apply --confirm` (lockout risk) */
#define KF_SECRET 0x2 /* masked in `odi show` */

struct key {
	const char *path;
	unsigned char type, aclass, backend, flags;
	long long min, max;   /* VT_INT: value range; VT_LIST: item count range */
	unsigned short maxlen;/* VT_STR, VT_LIST items: max bytes */
	const char *const *enums; /* VT_ENUM: NULL-terminated names */
	/* VT_STR / VT_LIST items: extra syntax check; 0 = ok, else msg set */
	int (*check)(const char *s, char *msg, size_t cap);
	const char *def;      /* default, as a TOML value literal */
	const char *help;
};

extern const struct key reg_keys[];
extern const int reg_nkeys;

/* Index of path, or -1. */
int reg_find(const char *path);

/* Names of classes/backends for output. */
const char *reg_class_name(int c);

/* The PLOAM password: 10 bytes (omci_app keeps at most 10 of -p, stock
 * boa's ASCII format takes 10 characters), 20 hex digits written out. */
#define OMCI_PLOAM_LEN 10
#define OMCI_PLOAM_HEX 20

/* Validators, exported for tests. */
int chk_gpon_sn(const char *s, char *m, size_t cap);
int chk_vendor_id(const char *s, char *m, size_t cap);
int chk_printable(const char *s, char *m, size_t cap);
int chk_mac(const char *s, char *m, size_t cap);
int chk_mac_key(const char *s, char *m, size_t cap);
int chk_cidr(const char *s, char *m, size_t cap);
int chk_ipv4_or_empty(const char *s, char *m, size_t cap);
int chk_ssh_key(const char *s, char *m, size_t cap);
int chk_port_name(const char *s, char *m, size_t cap);
int chk_hostname(const char *s, char *m, size_t cap);
int chk_hostname_or_empty(const char *s, char *m, size_t cap);
int chk_host_port(const char *s, char *m, size_t cap);
int chk_ipv4_port(const char *s, char *m, size_t cap);

/* "host[:port]": the host into host (a name or an IPv4 address), and
 * *port if one is given (else *port is left alone). 0 ok, -1 bad. */
int parse_host_port(const char *s, char *host, size_t hcap, unsigned *port);
int chk_port_remap(const char *s, char *m, size_t cap);
int chk_feature_opt(const char *s, char *m, size_t cap);
int chk_mib_line(const char *s, char *m, size_t cap);

/* Parse "a.b.c.d" into a host-order address; 0 ok. */
int parse_ipv4(const char *s, unsigned long *out);
/* Parse "a.b.c.d/n"; 0 ok. */
int parse_cidr(const char *s, unsigned long *addr, int *prefix);

/* Index of name in an enum list, or -1. */
int enum_index(const char *const *names, const char *s);

/* Enum lists used by other modules. */
extern const char *const en_olt_mode[];
extern const char *const en_omci_log[];
extern const char *const en_omci_debug[];
extern const char *const en_vlan_mode[];
extern const char *const en_sds_mode[];
extern const char *const en_storm_unit[];
extern const char *const en_log_format[];
extern const char *const en_log_level[];
extern const char *const en_feature_module[]; /* omci_custom_opt.conf modules 0..3 */
extern const char *const en_limit_action[];
extern const char *const en_chip_onoff[];
extern const char *const en_host_speed[], *const en_host_duplex[], *const en_host_fc[];

/* host.sds_mode name -> LAN_SDS_MODE number (auto: the one it boots in). */
int sds_mode_value(const char *name);
/* host.sds_mode = auto: the LAN_SDS_MODE values the daemon steps through */
/* boa: a check every 21 s, the port-flap check every 61 s (its slti 21
 * and 61 on whole seconds) */
enum { SDS_AUTO_N = 4, SDS_AUTO_STEP_S = 21, SDS_AUTO_FLAP_S = 61 };
extern const int sds_auto_cycle[SDS_AUTO_N];

#endif
