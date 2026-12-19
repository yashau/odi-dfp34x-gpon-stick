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

#include <stddef.h>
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
	RT_RG_ACL_FIND,
	RT_PORT_ADMIN_GET,
	RT_L2_AGING_GET,
	RT_L2_LIMIT_GET,
	RT_L2_LIMACT_GET,
	RT_L2_FLUSH_GET,
	RT_MACFORCE_GET,
	RT_MACFORCE_ST_GET,
	RT_PORT_LINK_GET,
	RT_REG_GET,
	/* the bridge-mode capture (odi probe, the debug image's fast window) */
	RT_RG_PVID_GET,
	RT_VLAN_PORT_GET,
	RT_VLAN_FID_GET,
	RT_VLAN_EN_GET,
	RT_RG_CVLAN_GET,
	RT_L2_ADDR_GET,
	RT_RG_STORM_FIND,
	RT_RG_METER_GET,
	/* the O5 capture and the management pins (pin.h) */
	RT_VLAN_ACCEPT_GET,
	RT_VLAN_IGRFLT_GET,
	RT_ACL_ENTRY_GET,
	RT_ACL_STATE_GET,
	/* switch.learning_limit: RG's software learning limit */
	RT_RG_SALIMIT_GET,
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
	RT_RG_SALIMIT_SET,
	RT_MACFORCE_SET,
	RT_MACFORCE_ST_SET,
	RT_GPIO_DATA_SET,
	RT_L2_LMISS_SET,
	RT_PON_LED_SET,
	RT_REG_SET,
	/* the management pins (pin.h) and the debug image's ladder */
	RT_L2_ADDR_ADD,
	RT_ACL_FIELD_ADD,
	RT_ACL_ENTRY_ADD,
	RT_ACL_ENTRY_DEL,
	RT_VLAN_PORT_SET,
	RT_PVID_SET,
	RT_VLAN_EN_SET,
	/* RG calls that change state. librtk issues every rtk_rg_* call as
	 * a getsockopt, so these are 'r': rt_do_rg() makes them through the
	 * read-write transport, and rt_do_get() refuses them, so `odi
	 * probe` (read-only) cannot. */
	RT_RG_INIT_SET,
	RT_RG_LAN_ADD,
	RT_RG_GWSVC_ADD,
	RT_RG_ACL_ADD,
	RT_RG_METER_SET,
	RT_RG_INTF_DEL,
	RT_RG_ACL_DEL,
	RT_NCALLS
};

struct rtcall {
	const char *name; /* the librtk.so wrapper */
	char dir;         /* 'g' getsockopt, 's' setsockopt, 'r' RG getsockopt that sets */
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
/* 1 if the chip keeps counter idx: stock librtk's
 * dal_rtl9602c_stat_port_get answers RT_ERR_INPUT (1) for the rest
 * (ifInDiscards, dot3StatsFcsErrors, FrameTooLongs, etherStats
 * Undersize/Oversize, the rx size bins, ...). */
int rt_mib_supported(int idx);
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
/* A switch register, as diag's `register get/set <address>` reaches it:
 * librtk adds the switch core base (0xbb000000) to the address diag
 * prints. Stock boa's host SerDes search reads RT_SDS_LINK_REG (the host
 * link is up when it holds RT_SDS_LINK_UP) and writes RT_SDS_FIBER_VAL
 * to RT_SDS_FIBER_REG with LAN_SDS_MODE 1. */
#define RT_SDS_LINK_REG 0xbb021a78u
#define RT_SDS_LINK_UP 0x111u
#define RT_SDS_FIBER_REG 0xbb021808u
#define RT_SDS_FIBER_VAL 0x70e0u
void rt_enc_reg_get(uint8_t *buf, uint32_t addr);
void rt_enc_reg_set(uint8_t *buf, uint32_t addr, uint32_t value);
/* rtk_gpon_activate(initState): 0 = O1, what stock boa passes. */
enum { RT_GPON_INIT_O1 = 0 };
void rt_enc_gpon_activate(uint8_t *buf, uint32_t init_state);
void rt_enc_l2_limit_get(uint8_t *buf, enum rt_call c, int port); /* LIMIT_GET, LIMACT_GET */
/* RG learns the MACs of every port but the CPU's in software: at init
 * it sets the switch's own learning limit to 0 with trap to CPU on
 * them, turns the switch's ageing off on every port, ages its LUT
 * copy itself and flushes a port's learned MACs on link down. The
 * switch's rtk_l2_* learning, ageing and flush sets would change the
 * table behind RG's copy (rg_db), so odi makes none; a port's limit
 * goes through rtk_rg_softwareSourceAddrLearningLimit_set, as pf_rg's
 * pf_rtl96xx_SetMacLearnLimit sends OMCI's. The 12-byte buffer:
 * rtk_rg_saLearningLimitInfo_t (the limit @0, -1 = none; the action
 * @4, which RG takes only as drop) and the RG port index @8. */
enum { RT_RG_SA_UNLIMITED = -1 };
enum { RT_RG_SA_DROP = 2 }; /* rtk_rg_sa_learning_exceed_action_t */
void rt_enc_rg_salimit_set(uint8_t *buf, int port, int32_t limit);
void rt_enc_rg_salimit_get(uint8_t *buf, int port);
void rt_dec_rg_salimit(const uint8_t *buf, int32_t *limit, uint32_t *action);
void rt_enc_gpio_data_set(uint8_t *buf, int pin, int value);
void rt_enc_l2_lmiss_set(uint8_t *buf, int port, int type, int action);
void rt_enc_pon_led_set(uint8_t *buf, uint32_t type);

/* rtk_rg_initParams_t, 156 bytes (libmib Init_rg_api, 2IY3 3714c..):
 * word 0 holds big-endian bitfields, then five VLAN ids, then 33
 * kernel callback pointers that userland leaves 0. */
struct rt_rg_init {
	uint32_t igmp_snooping;     /* bits 31:30 */
	uint32_t mac_based_tag;     /* bit 29 */
	uint32_t wan_gpon_mode;     /* bit 28 */
	uint32_t ivl_multicast;     /* bit 27 */
	uint32_t fwd_vlan_cpu;      /* @0x04 */
	uint32_t fwd_vlan_cpu_svlan; /* @0x08 */
	uint32_t fwd_vlan_proto_block; /* @0x0c */
	uint32_t fwd_vlan_bind_internet; /* @0x10 */
	uint32_t fwd_vlan_bind_other; /* @0x14 */
};
void rt_enc_rg_init(uint8_t *buf, const struct rt_rg_init *p);
void rt_dec_rg_init(const uint8_t *buf, struct rt_rg_init *p);

/* The VLANs odi init gives RG (stock's MIB defaults, boot.c), and the
 * one stock's LAN interface sits on. With MAC-based tag decision on,
 * rtk_rg_lanInterface_add refuses (RT_ERR_RG_VLAN_USED_BY_SYSTEM) the
 * CPU, CPU SVLAN, protocol-block and bind-internet VLANs and the bind
 * range from bind-other to bind-other + DEFAULT_BIND_LAN_OFFSET, which
 * is 5 on a kernel without RG's WLAN0 support (the 2IY3's pf_rg.ko
 * uses the 28-byte rtk_rg_cvlan_info_t that has no WLAN0 fields). */
enum {
	RT_RG_VLAN_PROTO_BLOCK = 4000,
	RT_RG_VLAN_CPU = 4001,
	RT_RG_VLAN_CPU_SVLAN = 4002,
	RT_RG_VLAN_BIND_INTERNET = 4005,
	RT_RG_LAN_VLAN = 4009,
	RT_RG_VLAN_BIND_OTHER = 4012,
	RT_RG_BIND_LAN_OFFSET = 5
};
/* What holds vid in RG ("RG's CPU VLAN", ...), or NULL if it is free
 * for management.vlan. */
const char *rt_rg_vlan_use(long long vid);

/* rtk_rg_lanIntfConf_t, 72 bytes (libmib Init_RG_ELan, 2IY3 36778..),
 * then the interface index in and out @0x48: 76 on the wire. */
struct rt_rg_lan {
	uint32_t ip_version; /* 0 v4, 1 v6, 2 both */
	uint8_t gmac[6];     /* @0x04 */
	uint32_t ip, mask;   /* @0x0c, @0x10, host order */
	uint8_t ipv6[16];    /* @0x14 */
	uint32_t ipv6_prefix; /* @0x24 */
	uint32_t port_mask, untag_mask; /* @0x28, @0x2c */
	uint32_t vlan;       /* @0x30 */
	uint32_t vlan_pri_enable; /* @0x34 */
	int32_t vlan_pri;    /* @0x38 */
	uint32_t mtu;        /* @0x3c */
	uint32_t ivl;        /* @0x40 */
	uint32_t replace_subnet; /* @0x44 */
};
#define RT_RG_LAN_CONF 72
void rt_enc_rg_lan(uint8_t *buf, const struct rt_rg_lan *c, int32_t idx);
void rt_dec_rg_lan(const uint8_t *conf, struct rt_rg_lan *c); /* conf: the 72 bytes */
int32_t rt_dec_rg_lan_idx(const uint8_t *buf);
/* rtk_rg_intfInfo_find: the interface index in and out @0x188; a LAN
 * interface's rtk_rg_lanIntfConf_t is at @0x24 (libmib RG_reset_LAN,
 * 2IY3 36e18: memcpy(conf, info + 36, 72)). rtk_rg_intfInfo_t is
 * intf_name[32], int is_wan @0x20, then a union of the LAN conf and the
 * WAN info, whose rtk_rg_wanIntfConf_t starts with wan_type @0x24 and
 * gmac @0x28: a WAN interface's @0x24 is not a LAN conf. */
#define RT_RG_INTF_IS_WAN 0x20
#define RT_RG_INTF_LANCONF 0x24
int rt_dec_rg_intf_is_wan(const uint8_t *buf);
/* rtk_rg_wan_type_t: wan_type @0x24 and gmac @0x28 of a WAN interface. */
void rt_dec_rg_wan(const uint8_t *buf, uint32_t *type, uint8_t mac[6]);
extern const char *const rt_wan_type_names[8];
/* `odi probe` walks at most this many interfaces */
#define RT_RG_MAX_INTF 8
void rt_enc_rg_intf_find(uint8_t *buf, int32_t idx);
int32_t rt_dec_rg_intf_idx(const uint8_t *buf);
/* rtk_rg_interface_del(idx): the index, 4 bytes, by setsockopt. */
void rt_enc_rg_intf_del(uint8_t *buf, int32_t idx);
/* rtk_rg_gatewayServicePortRegister_add: 12-byte struct (valid @0,
 * u16 port @4, type @8), then the index out @0xc. */
void rt_enc_rg_gwsvc(uint8_t *buf, unsigned port, uint32_t type);

/* rtk_rg_aclFilterAndQos_t, 416 bytes, then the index @0x1a0: the
 * fields stock's control-packet rules use. The offsets and the
 * filter_fields bits are where diag's `rg set acl-filter` handlers
 * store them (rtdrv.c). */
#define RT_ACL_F_INGRESS_PORT 0x1u        /* low word (@4) */
#define RT_ACL_F_ETHERTYPE 0x8u
#define RT_ACL_F_DMAC 0x80u
#define RT_ACL_F_TCP 0x200u
#define RT_ACL_F_UDP 0x400u
#define RT_ACL_F_SPORT 0x8000u
#define RT_ACL_F_DPORT 0x10000u
/* high word (@0): filter_fields bits 32 and up */
#define RT_ACL_FH_DIP6 0x10u        /* bit 36 INGRESS_IPV6_DIP */
#define RT_ACL_FH_IPV4_TAGIF 0x40u  /* bit 38 */
#define RT_ACL_FH_IPV6_TAGIF 0x80u  /* bit 39 */
#define RT_ACL_FH_ICMPV6 0x100u     /* bit 40 INGRESS_L4_ICMPV6: ICMPv6 only */
enum { RT_ACL_DROP, RT_ACL_PERMIT, RT_ACL_TRAP, RT_ACL_QOS, RT_ACL_TRAP_TO_PS };
#define RT_ACL_QOS_SHARE_METER 0x20u
#define RT_ACL_QOS_PRIORITY 0x80u
struct rt_rg_acl {
	uint32_t fields_hi, fields_lo; /* @0x0, @0x4 */
	uint32_t weight;               /* @0xc */
	uint32_t port_mask;            /* @0x10 */
	uint32_t ethertype;            /* @0x34 */
	uint8_t dmac[6];               /* @0x6a */
	uint16_t sport_lo, sport_hi;   /* @0xc0, @0xc2 */
	uint16_t dport_lo, dport_hi;   /* @0xc4, @0xc6 */
	uint8_t dip6[16];              /* @0xf6 */
	uint16_t ipv4_tagif, ipv6_tagif; /* @0x10c, @0x10e */
	uint8_t dmac_mask[6];          /* @0x11a */
	uint32_t ethertype_mask;       /* @0x124 */
	uint8_t dip6_mask[16];         /* @0x140 */
	uint32_t action;               /* @0x154 */
	uint32_t qos_actions;          /* @0x158 */
	uint8_t share_meter;           /* @0x160 */
	uint8_t priority;              /* @0x163 */
};
#define RT_RG_ACL_IDX 0x1a0
void rt_enc_rg_acl(uint8_t *buf, const struct rt_rg_acl *a);
/* rtk_rg_aclFilterAndQos_find: the rule at index idx or the next valid
 * one after it; the index it found comes back @0x1a0 (diag's `rg get
 * acl-filter entry` compares it with the one it asked for). */
void rt_enc_rg_acl_find(uint8_t *buf, int32_t idx);
void rt_dec_rg_acl(const uint8_t *buf, struct rt_rg_acl *a);
int32_t rt_dec_rg_acl_idx(const uint8_t *buf);
void rt_enc_rg_meter(uint8_t *buf, uint32_t idx, uint32_t rate, uint32_t ifg);

/* VLANs (switch). rtk_vlan_port_get answers member @0x10 and untag
 * @0x14, but rtk_vlan_port_set takes them @0x18 and @0x1c: each as
 * its librtk wrapper has it. */
/* portAcceptFrameType_get and portIgrFilterEnable_get: port @0x34 */
void rt_enc_vlan_port_word(uint8_t *buf, enum rt_call c, int port);
uint32_t rt_dec_vlan_accept(const uint8_t *buf); /* @0x38 */
uint32_t rt_dec_vlan_igrflt(const uint8_t *buf); /* @0x2c */

/* rtk_l2_ucastAddr_t, 52 bytes at @0x140 of the rtk_l2_addr_get/_add
 * buffer (diag's `l2-table add mac-ucast` handlers). */
#define RT_L2_UCAST 0x140
#define RT_L2_STATIC 0x4u /* `... static state enable` */
#define RT_L2_IVL 0x40u   /* look up by VLAN, not by FID */
struct rt_l2_ucast {
	uint32_t vid;      /* @0x0 */
	uint8_t mac[6];    /* @0x4 */
	uint32_t fid;      /* @0xc */
	uint32_t efid;     /* @0x10 */
	uint32_t port;     /* @0x14 */
	uint32_t flags;    /* @0x1c */
	uint32_t index;    /* @0x2c, out */
};
void rt_enc_l2_addr(uint8_t *buf, enum rt_call c, const struct rt_l2_ucast *u);
void rt_dec_l2_addr(const uint8_t *buf, struct rt_l2_ucast *u);

/* The switch's own ingress ACL (rtk_acl_igrRuleEntry_*): a 500-byte
 * buffer with rtk_acl_ingress_entry_t (256 bytes) @0x30 and one
 * rtk_acl_field_t (40 bytes) @0x130. librtk sends each field of the
 * entry's list with RT_ACL_FIELD_ADD, then the entry with
 * RT_ACL_ENTRY_ADD, the same buffer each time. odi only reads it: on the
 * 2IY3 the add answers RT_ERR_FAILED (-1, so EPERM) while RG runs (a
 * stick, 2026-12-18). RG owns the table there: no stock 2IY3 program
 * but diag adds a raw rule (pf_rg.ko, libmib and omci_app use
 * rtk_rg_aclFilterAndQos_*), and the one module that does
 * (bdp_00000010.ko) first puts its field in template 1 with
 * rtk_acl_template_set. Which check refuses it is in the kernel, which
 * the dumps lack. The management pins and the ladder use RG ACLs. */
#define RT_ACL_ENTRY 0x30
#define RT_ACL_FIELD 0x130
#define RT_ACL_MAX 128 /* indices a walk tries */
struct rt_acl_entry {
	uint32_t index;     /* u16 @0x0 */
	uint32_t tmpl;      /* u16 @0x48 */
	uint32_t ports;     /* activePorts @0x84 */
	uint32_t fwd_en;    /* enableAct[forward] @0x98 */
	uint32_t fwd_act;   /* @0xd0: 0 copy to the port mask @0xd4, 3 trap */
	uint32_t fwd_ports; /* @0xd4 */
	uint32_t valid;     /* @0xfc */
};
void rt_dec_acl(const uint8_t *buf, struct rt_acl_entry *a);
void rt_enc_acl_get(uint8_t *buf, uint32_t index);
void rt_enc_acl_state_get(uint8_t *buf, int port); /* port @0x15c */
uint32_t rt_dec_acl_state(const uint8_t *buf);     /* @0x164 */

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
uint32_t rt_dec_reg(const uint8_t *buf);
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
/* An 'r' call: the buffer goes in and comes back (an index out). */
int rt_do_rg(const struct rtio_rw *io, enum rt_call c, uint8_t *buf);

/* Convenience wrappers (encode, call, decode). Return as rt_do_*. */
int rt_pon_status(const struct rtio *io, uint32_t *st);
int rt_alarm(const struct rtio *io, int type, uint32_t *st);
int rt_serial(const struct rtio *io, char out[13]);
int rt_link(const struct rtio *io, uint32_t *mode, uint32_t *sd, uint32_t *sync);
int rt_trcv(const struct rtio *io, int type, uint8_t raw[24]);
int rt_stat(const struct rtio *io, int port, int idx, uint64_t *v);
int rt_meters(const struct rtio *io, uint32_t *n);
int rt_storm_en_get(const struct rtio *io, uint8_t en[RT_STORM_NTYPES]);

/* The host link as stock boa reads it (2IY3 40c110..40c148), for the
 * daemon's SerDes search and the trial guard. rt_host_port: port 0's
 * link (libmib rtk_port_get_lan_phyStatus: PORT_REMAPPING's first byte,
 * 0), *up 1 or 0. rt_host_sds: boa's sfp_port_linkstatus_get (40b2c4),
 * the SerDes status register read twice, *v the second read (the first
 * clears a latched state); linked when it holds RT_SDS_LINK_UP.
 * rt_host_link: both, the register only when the port says up; 1
 * linked, 0 not (a failed read counts as no link, as in boa), what it
 * saw into why. */
int rt_host_port(const struct rtio *io, int *up);
int rt_host_sds(const struct rtio *io, uint32_t *v);
int rt_host_link(const struct rtio *io, char *why, size_t cap);

/* The index after got in a find walk (each find answers the first entry
 * at or after the index asked): 1 and *idx = got + 1, or 0 when got is
 * INT32_MAX, the last index there can be (no signed overflow). Every
 * `got + 1` walk goes through it. */
int rt_walk_next(int32_t got, int32_t *idx);

/* "ok", "errno text" or "RT_ERR 0x..": for messages. */
const char *rt_strerr(int rc, char *buf, unsigned cap);

#endif
