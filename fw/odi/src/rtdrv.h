/* The Realtek RTDRV interface: librtk.so's rtk_* wrappers re-done as
 * fixed-size structs passed through getsockopt/setsockopt(IPPROTO_IP)
 * on a raw socket (docs/custom-firmware.md, "How the userland reaches
 * the hardware").
 *
 * Every offset below was read from the stock V1.1.4-250620 librtk.so
 * disassembly (the wrapper's stores before the call and loads after
 * it). A call is `verified` when the stock binaries settle it on both
 * sticks: the same option, length and layout in each stick's librtk.so,
 * and each stick's own stock diag issuing the call through it (so that
 * stick's kernel handles it; the dumps hold no kernel image). A call
 * that fails this on either stick stays 0, its table entry says why,
 * and `odi show` marks its values "unverified" until `odi probe` on a
 * stick of that kind matches diag.
 *
 * The stick is big-endian MIPS: every field is a big-endian 32-bit word
 * (the u64 counter is two of them, high word first). The encoders write
 * bytes explicitly so the host tests see the exact on-wire buffer.
 */
#ifndef ODI_RTDRV_H
#define ODI_RTDRV_H

#include <stdint.h>

#define RT_BUF_MAX 656

/* Read-only transport: all `odi probe` gets. There is deliberately no
 * set function in it. */
struct rtio {
	void *ctx;
	/* 0 ok; <0 -errno; >0 the RT_ERR code the kernel returned */
	int (*get)(void *ctx, int opt, void *buf, unsigned len);
};

struct rtio_rw {
	struct rtio ro;
	int (*set)(void *ctx, int opt, const void *buf, unsigned len);
};

enum rt_call {
	/* gets */
	RT_PON_STATUS,
	RT_ALARM,
	RT_SERIAL,
	RT_PON_MODE,
	RT_LINK,
	RT_TRCV,
	RT_STAT_GET,
	RT_PVID_GET,
	RT_METER_GET,
	RT_METER_MODE_GET,
	RT_STORM_PORT_GET,
	RT_STORM_IDX_GET,
	RT_STORM_EN_GET,
	RT_MAXPKT_GET,
	RT_DEVINFO,
	RT_RG_INIT_GET,
	RT_RG_INTF_FIND,
	RT_PORT_ADMIN_GET,
	RT_L2_AGING_GET,
	RT_L2_LIMIT_GET,
	RT_L2_LIMACT_GET,
	RT_L2_FLUSH_GET,
	RT_MACFORCE_GET,
	RT_MACFORCE_ST_GET,
	RT_PORT_LINK_GET,
	/* the bridge-mode capture (odi probe, the debug image's fast window) */
	RT_RG_PVID_GET,
	RT_VLAN_PORT_GET,
	RT_VLAN_FID_GET,
	RT_VLAN_EN_GET,
	RT_RG_CVLAN_GET,
	RT_L2_ADDR_GET,
	RT_RG_STORM_FIND,
	RT_RG_METER_GET,
	RT_RG_ACL_FIND,
	/* sets */
	RT_CDR_RESET,
	RT_STAT_RESET,
	RT_METER_SET,
	RT_METER_MODE_SET,
	RT_STORM_PORT_SET,
	RT_STORM_IDX_SET,
	RT_STORM_EN_SET,
	RT_MAXPKT_SET,
	RT_PORT_ADMIN_SET,
	RT_GPON_DEACT,
	RT_GPON_ACT,
	RT_L2_AGING_SET,
	RT_L2_LIMIT_SET,
	RT_L2_LIMACT_SET,
	RT_L2_FLUSH_SET,
	RT_MACFORCE_SET,
	RT_MACFORCE_ST_SET,
	RT_GPIO_DATA_SET,
	RT_L2_LMISS_SET,
	RT_NCALLS
};

struct rtcall {
	const char *name; /* the librtk.so wrapper */
	char dir;         /* 'g' getsockopt, 's' setsockopt */
	unsigned short opt, len;
	unsigned char verified;
};

extern const struct rtcall rt_calls[RT_NCALLS];

/* Switch ports (docs/custom-firmware.md): 0 LAN, 2 PON, 3 CPU. */
enum { RT_PORT_LAN = 0, RT_PORT_PON = 2, RT_PORT_CPU = 3 };

/* Lookup-miss type and rtk_action_t, from both diags: their parser
 * (2IY3 4ed9b8) maps ip-mcast to type 0, and their action names table
 * starts Forward, Drop, Trap to CPU. */
enum { RT_LMISS_IPMC = 0 };
enum { RT_ACTION_FORWARD = 0 };

/* rtk_rate_storm_group_t, from diag's parser. */
enum {
	RT_STORM_UNKNOWN_UC,
	RT_STORM_UNKNOWN_MC,
	RT_STORM_MC,
	RT_STORM_BC,
	RT_STORM_DHCP,
	RT_STORM_ARP,
	RT_STORM_IGMP,
	RT_STORM_NTYPES
};

/* rtk_l2_limitLearnCntAction_t, from diag's parser (`l2-table set
 * limit-learning port ... action`): the same mapping in both sticks'
 * diag (2IY3 4eaf40.., 2C3 4f70c0..). */
enum { RT_LIMACT_FORWARD, RT_LIMACT_DROP, RT_LIMACT_TRAP, RT_LIMACT_COPY };

/* Transceiver data types, from diag's parser. */
enum {
	RT_TRCV_VENDOR,
	RT_TRCV_PART,
	RT_TRCV_TEMP,
	RT_TRCV_VOLT,
	RT_TRCV_BIAS,
	RT_TRCV_TXPWR,
	RT_TRCV_RXPWR,
	RT_TRCV_NTYPES
};

/* Port MIB counter indices 0..68 (diag's diagStr_mibName). */
#define RT_MIB_NCOUNTERS 69
extern const char *const rt_mib_names[RT_MIB_NCOUNTERS];
/* diagStr_gponFsmStatus: 0 unknown, 1..7 = O1..O7 */
extern const char *const rt_pon_state_names[8];
/* diagStr_gponAlarmType: 0 none, 1 LOS ... 7 */
extern const char *const rt_alarm_names[8];

uint32_t rt_be32(const uint8_t *p);
void rt_put32(uint8_t *p, uint32_t v);

/* Encoders: zero buf (rt_calls[c].len bytes) and fill the inputs. */
void rt_enc(uint8_t *buf, enum rt_call c);
void rt_enc_alarm(uint8_t *buf, int type);
void rt_enc_link(uint8_t *buf, int mode);
void rt_enc_trcv(uint8_t *buf, int type);
void rt_enc_stat_get(uint8_t *buf, int port, int idx);
void rt_enc_stat_reset(uint8_t *buf, int port);
void rt_enc_pvid_get(uint8_t *buf, int port);
void rt_enc_meter_get(uint8_t *buf, int idx);
void rt_enc_meter_mode_get(uint8_t *buf, int idx);
void rt_enc_storm_port_get(uint8_t *buf, int port, int type);
void rt_enc_storm_idx_get(uint8_t *buf, int port, int type);
void rt_enc_maxpkt_get(uint8_t *buf, int port);
void rt_enc_meter_set(uint8_t *buf, int idx, uint32_t rate, int ifg);
void rt_enc_meter_mode_set(uint8_t *buf, int idx, int mode);
void rt_enc_storm_port_set(uint8_t *buf, int port, int type, int enable);
void rt_enc_storm_idx_set(uint8_t *buf, int port, int type, int idx);
void rt_enc_storm_en_set(uint8_t *buf, const uint8_t en[RT_STORM_NTYPES]);
void rt_enc_maxpkt_set(uint8_t *buf, int port, uint32_t len);
/* rtk_port_macAbility_t: 11 words, indexed by RT_MA_*. */
enum {
	RT_MA_SPEED,
	RT_MA_DUPLEX,
	RT_MA_FIBER,
	RT_MA_LINK,
	RT_MA_TXFC,
	RT_MA_RXFC,
	RT_MA_NWAY,
	RT_MA_MASTER,
	RT_MA_FAULT,
	RT_MA_LPI100,
	RT_MA_LPIGIGA,
	RT_MACAB_WORDS
};
struct rt_macab {
	uint32_t w[RT_MACAB_WORDS];
};
/* speed codes, from the 2C3 diag's mac-force parser */
enum {
	RT_SPEED_10,
	RT_SPEED_100,
	RT_SPEED_1000,
	RT_SPEED_500,
	RT_SPEED_10G,
	RT_SPEED_2500,
	RT_SPEED_5G,
	RT_SPEED_2500L,
	RT_SPEED_5GL
};
void rt_enc_macforce_get(uint8_t *buf, int port);
void rt_dec_macforce(const uint8_t *buf, struct rt_macab *m);
void rt_enc_macforce_set(uint8_t *buf, int port, const struct rt_macab *m);
void rt_enc_macforce_st_get(uint8_t *buf, int port);
uint32_t rt_dec_macforce_st(const uint8_t *buf);
void rt_enc_macforce_st_set(uint8_t *buf, int port, int enable);
void rt_enc_port_admin_get(uint8_t *buf, int port);
void rt_enc_port_admin_set(uint8_t *buf, int port, int enable);
void rt_enc_port_link_get(uint8_t *buf, int port);
/* rtk_gpon_activate(initState): 0 = O1, what stock boa passes. */
enum { RT_GPON_INIT_O1 = 0 };
void rt_enc_gpon_activate(uint8_t *buf, uint32_t init_state);
void rt_enc_l2_aging_set(uint8_t *buf, uint32_t tenths);
void rt_enc_l2_limit_get(uint8_t *buf, enum rt_call c, int port); /* LIMIT_GET, LIMACT_GET */
void rt_enc_l2_limit_set(uint8_t *buf, int port, uint32_t count);
void rt_enc_l2_limact_set(uint8_t *buf, int port, int action);
void rt_enc_l2_flush_set(uint8_t *buf, int enable);
void rt_enc_gpio_data_set(uint8_t *buf, int pin, int value);
void rt_enc_l2_lmiss_set(uint8_t *buf, int port, int type, int action);

/* Decoders. */
uint32_t rt_dec_pon_status(const uint8_t *buf);
uint32_t rt_dec_alarm(const uint8_t *buf);
void rt_dec_serial(const uint8_t *buf, char out[13]); /* "ABCD1234abcd" */
uint32_t rt_dec_pon_mode(const uint8_t *buf);
void rt_dec_link(const uint8_t *buf, uint32_t *sd, uint32_t *sync);
const uint8_t *rt_dec_trcv(const uint8_t *buf); /* 24 raw bytes */
uint64_t rt_dec_stat(const uint8_t *buf);
uint32_t rt_dec_pvid(const uint8_t *buf);
void rt_dec_meter(const uint8_t *buf, uint32_t *rate, uint32_t *ifg);
uint32_t rt_dec_meter_mode(const uint8_t *buf);
uint32_t rt_dec_storm_port(const uint8_t *buf);
uint32_t rt_dec_storm_idx(const uint8_t *buf);
void rt_dec_storm_en(const uint8_t *buf, uint8_t en[RT_STORM_NTYPES]);
uint32_t rt_dec_maxpkt(const uint8_t *buf);
uint32_t rt_dec_devinfo_meters(const uint8_t *buf);
uint32_t rt_dec_port_admin(const uint8_t *buf);
/* 1 link up, 0 down */
uint32_t rt_dec_port_link(const uint8_t *buf);
uint32_t rt_dec_devinfo_learn_max(const uint8_t *buf);
uint32_t rt_dec_l2_aging(const uint8_t *buf); /* 0.1 s units */
uint32_t rt_dec_l2_limit(const uint8_t *buf);
uint32_t rt_dec_l2_limact(const uint8_t *buf);
uint32_t rt_dec_l2_flush(const uint8_t *buf);

/* Transceiver words as SFF-8472 values (the 2-byte word at the start
 * of the 24 bytes). Returns 0 and sets *v, or -1 if not applicable. */
int rt_trcv_value(int type, const uint8_t *raw, double *v);

/* One call through the transport: buf already encoded. */
int rt_do_get(const struct rtio *io, enum rt_call c, uint8_t *buf);
int rt_do_set(const struct rtio_rw *io, enum rt_call c, const uint8_t *buf);

/* Convenience wrappers (encode, call, decode). Return as rt_do_*. */
int rt_pon_status(const struct rtio *io, uint32_t *st);
int rt_alarm(const struct rtio *io, int type, uint32_t *st);
int rt_serial(const struct rtio *io, char out[13]);
int rt_link(const struct rtio *io, uint32_t *mode, uint32_t *sd, uint32_t *sync);
int rt_trcv(const struct rtio *io, int type, uint8_t raw[24]);
int rt_stat(const struct rtio *io, int port, int idx, uint64_t *v);
int rt_meters(const struct rtio *io, uint32_t *n);
int rt_storm_en_get(const struct rtio *io, uint8_t en[RT_STORM_NTYPES]);

/* "ok", "errno text" or "RT_ERR 0x..": for messages. */
const char *rt_strerr(int rc, char *buf, unsigned cap);

#endif
