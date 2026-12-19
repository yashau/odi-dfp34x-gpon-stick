/* RTDRV struct layouts; see rtdrv.h. The comment on each encoder or
 * decoder names the librtk.so instructions the offsets come from
 * (addresses in the stock V1.1.4-250620 library). */
#include "rtdrv.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

const struct rtcall rt_calls[RT_NCALLS] = {
	[RT_PON_STATUS] = { "rtk_gpon_ponStatus_get", 'g', 12519, 4, 0 },
	[RT_ALARM] = { "rtk_gpon_alarmStatus_get", 'g', 12520, 8, 0 },
	[RT_SERIAL] = { "rtk_gpon_serialNumber_get", 'g', 12517, 8, 0 },
	[RT_PON_MODE] = { "rtk_ponmac_mode_get", 'g', 11322, 100, 0 },
	[RT_LINK] = { "rtk_ponmac_linkState_get", 'g', 11323, 100, 0 },
	[RT_TRCV] = { "rtk_ponmac_transceiver_get", 'g', 11321, 100, 0 },
	[RT_STAT_GET] = { "rtk_stat_port_get", 'g', 11822, 376, 0 },
	[RT_PVID_GET] = { "rtk_vlan_portPvid_get", 'g', 12434, 132, 0 },
	[RT_METER_GET] = { "rtk_rate_shareMeter_get", 'g', 12729, 64, 0 },
	[RT_METER_MODE_GET] = { "rtk_rate_shareMeterMode_get", 'g', 12732, 64, 0 },
	[RT_STORM_PORT_GET] = { "rtk_rate_stormControlPortEnable_get", 'g', 12726, 64, 0 },
	[RT_STORM_IDX_GET] = { "rtk_rate_stormControlMeterIdx_get", 'g', 12725, 64, 0 },
	[RT_STORM_EN_GET] = { "rtk_rate_stormControlEnable_get", 'g', 12727, 64, 0 },
	[RT_MAXPKT_GET] = { "rtk_switch_maxPktLenByPort_get", 'g', 12127, 656, 0 },
	[RT_DEVINFO] = { "rtk_switch_deviceInfo_get", 'g', 12119, 656, 0 },
	/* RG: librtk issues every rtk_rg_* call as a getsockopt, the mutating
	 * ones too ('r' below). `odi probe` makes these two lookups so a
	 * stock boot and an odi boot can be compared byte for byte. */
	[RT_RG_INIT_GET] = { "rtk_rg_initParam_get", 'g', 13218, 156, 0 },
	[RT_RG_INTF_FIND] = { "rtk_rg_intfInfo_find", 'g', 13235, 396, 0 },
	/* odi daemon: is the management trap still there (librtk d140c) */
	[RT_RG_ACL_FIND] = { "rtk_rg_aclFilterAndQos_find", 'g', 13251, 424, 0 },
	/* the SFP host side's admin state: odi daemon's host link drop */
	[RT_PORT_ADMIN_GET] = { "rtk_port_adminEnable_get", 'g', 11442, 260, 0 },
	/* The switch's MAC table settings, for `odi probe` (RG owns them:
	 * rtdrv.h, rt_enc_rg_salimit_set). Verified: both sticks' librtk.so
	 * agree, and both sticks' diag issue all four (`l2-table get
	 * aging-time`, `limit-learning port ... count`, `... action`,
	 * `link-down-flush state`). */
	[RT_L2_AGING_GET] = { "rtk_l2_aging_get", 'g', 10830, 516, 1 },
	[RT_L2_LIMIT_GET] = { "rtk_l2_portLimitLearningCnt_get", 'g', 10828, 516, 1 },
	[RT_L2_LIMACT_GET] = { "rtk_l2_portLimitLearningCntAction_get", 'g', 10829, 516, 1 },
	[RT_L2_FLUSH_GET] = { "rtk_l2_flushLinkDownPortAddrEnable_get", 'g', 10819, 516, 1 },
	/* host.speed/duplex/flow_control. Not verified: both librtk.so agree
	 * and the 2C3's diag issues all four (`port get/set mac-force`), but
	 * no 2IY3 binary calls them (its diag has no mac-force command), so
	 * whether the 2IY3's kernel handles them needs a 2IY3 running odi. */
	[RT_MACFORCE_GET] = { "rtk_port_macForceAbility_get", 'g', 11450, 260, 0 },
	[RT_MACFORCE_ST_GET] = { "rtk_port_macForceAbilityState_get", 'g', 11451, 260, 0 },
	/* the SFP host link, for host.sds_mode = auto (what stock boa reads
	 * through libmib's rtk_port_get_lan_phyStatus). Verified: both
	 * sticks' librtk.so agree, and both diags issue it (`port get status
	 * port`). */
	[RT_PORT_LINK_GET] = { "rtk_port_link_get", 'g', 11419, 260, 1 },
	/* a switch register, for the host SerDes status stock boa reads
	 * besides the port link (its sfp_port_linkstatus_get, 2IY3 boa
	 * 40b2c4, runs `diag register get 0x00021a78`). diag's handler
	 * (4cd500) calls ioal_mem32_read, which adds swcore_base
	 * (0xbb000000, ioal_init from rtk_core_init, which diag's main
	 * calls) and ends in rtusr_reg_address_get (2IY3 librtk 91bf0):
	 * getsockopt 12822, 8 bytes, the address @0, the value back @4.
	 * Not run on a stick yet. */
	[RT_REG_GET] = { "rtusr_reg_address_get", 'g', 12822, 8, 0 },
	/* Read only, for what bridge mode does to management when the PON
	 * comes up (odi probe; the debug image's fast window). Options,
	 * lengths and offsets from the 2IY3's stock librtk.so wrappers; no
	 * stick has run them yet. rtk_rg_portBasedCVlanId_get: port @0,
	 * pvid @4. rtk_vlan_port_get: vid @0, member @0x10, untag @0x14.
	 * rtk_vlan_fid_get: vid @0, fid @0x8. vlanFunctionEnable: @0x2c.
	 * rtk_rg_cvlan_get: vid @0, isIVL @4, member @8, untag @12,
	 * customer @24. rtk_l2_addr_get: rtk_l2_ucastAddr_t @0x140 (vid,
	 * mac @0x144, fid @0x150, flags @0x15c, index @0x16c). The RG finds
	 * take the index to start at and return the entry found:
	 * stormControl (valid @0, port @4, type @8, meter @0xc, index
	 * @0x10), aclFilterAndQos (index @0x1a0). rtk_rg_shareMeter_get: idx
	 * @0, rate @4, ifg @8. */
	[RT_RG_PVID_GET] = { "rtk_rg_portBasedCVlanId_get", 'g', 13301, 8, 0 },
	[RT_VLAN_PORT_GET] = { "rtk_vlan_port_get", 'g', 12421, 132, 0 },
	[RT_VLAN_FID_GET] = { "rtk_vlan_fid_get", 'g', 12419, 132, 0 },
	[RT_VLAN_EN_GET] = { "rtk_vlan_vlanFunctionEnable_get", 'g', 12429, 132, 0 },
	[RT_RG_CVLAN_GET] = { "rtk_rg_cvlan_get", 'g', 13239, 28, 0 },
	[RT_L2_ADDR_GET] = { "rtk_l2_addr_get", 'g', 10841, 516, 0 },
	[RT_RG_STORM_FIND] = { "rtk_rg_stormControl_find", 'g', 13288, 20, 0 },
	[RT_RG_METER_GET] = { "rtk_rg_shareMeter_get", 'g', 13289, 12, 0 },
	/* The O5 capture (the debug image's pon-<n>.log): per port, which
	 * frames VLAN ingress accepts and whether it filters on membership
	 * (2IY3 librtk 9aee8, 9ad28: getsockopt, buffer sp+36, port
	 * @0x34, type @0x38, enable @0x2c). The switch ACL entry and a
	 * port's ACL state (9c22c, 9c06c): getsockopt 10221 and 10223, 500
	 * bytes, the entry @0x30, the port @0x15c and state @0x164. No
	 * stick has run them. */
	[RT_VLAN_ACCEPT_GET] = { "rtk_vlan_portAcceptFrameType_get", 'g', 12428, 132, 0 },
	[RT_VLAN_IGRFLT_GET] = { "rtk_vlan_portIgrFilterEnable_get", 'g', 12430, 132, 0 },
	[RT_ACL_ENTRY_GET] = { "rtk_acl_igrRuleEntry_get", 'g', 10221, 500, 0 },
	[RT_ACL_STATE_GET] = { "rtk_acl_igrState_get", 'g', 10223, 500, 0 },
	/* switch.learning_limit (rt_enc_rg_salimit_set): the 2IY3's librtk
	 * wrappers c9f9c (set) and cf494 (get), which its diag imports for
	 * `rg add/get softwareSourceAddrLearningLimit`. No stick has run
	 * them. */
	[RT_RG_SALIMIT_GET] = { "rtk_rg_softwareSourceAddrLearningLimit_get", 'g', 13275, 12, 0 },
	[RT_CDR_RESET] = { "rtk_ponmac_serdesCdr_reset", 's', 11325, 100, 0 },
	[RT_STAT_RESET] = { "rtk_stat_port_reset", 's', 11821, 376, 0 },
	[RT_METER_SET] = { "rtk_rate_shareMeter_set", 's', 12729, 64, 0 },
	[RT_METER_MODE_SET] = { "rtk_rate_shareMeterMode_set", 's', 12732, 64, 0 },
	[RT_STORM_PORT_SET] = { "rtk_rate_stormControlPortEnable_set", 's', 12726, 64, 0 },
	[RT_STORM_IDX_SET] = { "rtk_rate_stormControlMeterIdx_set", 's', 12725, 64, 0 },
	[RT_STORM_EN_SET] = { "rtk_rate_stormControlEnable_set", 's', 12727, 64, 0 },
	[RT_MAXPKT_SET] = { "rtk_switch_maxPktLenByPort_set", 's', 12127, 656, 0 },
	[RT_PORT_ADMIN_SET] = { "rtk_port_adminEnable_set", 's', 11439, 260, 0 },
	/* odi daemon's PON stall recovery: what stock boa does after a
	 * PLOAM password or serial change (deActivate, then activate O1) */
	[RT_GPON_DEACT] = { "rtk_gpon_deActivate", 's', 12520, 4, 0 },
	[RT_GPON_ACT] = { "rtk_gpon_activate", 's', 12519, 4, 0 },
	[RT_RG_SALIMIT_SET] = { "rtk_rg_softwareSourceAddrLearningLimit_set", 's', 13239, 12, 0 },
	[RT_MACFORCE_SET] = { "rtk_port_macForceAbility_set", 's', 11445, 260, 0 },
	[RT_MACFORCE_ST_SET] = { "rtk_port_macForceAbilityState_set", 's', 11446, 260, 0 },
	/* only the two laser pin writes stock startup makes (boot.c) */
	[RT_GPIO_DATA_SET] = { "rtk_gpio_databit_set", 's', 12920, 20, 0 },
	/* stock startup's IPv4 multicast lookup-miss writes (boot.c).
	 * Verified: both sticks' librtk.so agree, and both sticks' stock
	 * binaries issue it (2IY3 diag via startup, 2C3 startup itself). */
	[RT_L2_LMISS_SET] = { "rtk_l2_portLookupMissAction_set", 's', 10832, 516, 1 },
	/* stock startup's PON LED spec write (boot.c). Verified: both
	 * sticks' librtk.so agree, and both sticks' startup call it. */
	[RT_PON_LED_SET] = { "rtk_pon_led_SpecType_set", 's', 13719, 12, 1 },
	/* diag's `register set` (cparser_cmd_register_set_address_value,
	 * 4cd464): ioal_mem32_write, the same base, then
	 * rtusr_reg_address_set: setsockopt 12819, 8 bytes, the address @0,
	 * the value @4. Stock boa's host SerDes search makes one write with
	 * LAN_SDS_MODE 1. Not run on a stick yet. */
	[RT_REG_SET] = { "rtusr_reg_address_set", 's', 12819, 8, 0 },
	/* The management pins (pin.c), as the 2C3's pf_rtk.ko keeps
	 * management: a static L2 entry for br0's MAC on the CPU port
	 * (rtk_l2_addr_add, 2IY3 librtk ad600: setsockopt 10837, 516 bytes,
	 * the 52-byte rtk_l2_ucastAddr_t @0x140, copied back), and ARP
	 * copied to the CPU by a switch ACL (rtk_acl_igrRuleEntry_add,
	 * 9cd2c: setsockopt 10222 per field, then 10223, 500 bytes; _del,
	 * 9cc9c: 10224, the index @0x158). The debug image's ladder also
	 * uses the _del and these VLAN sets (9961c, 98cf4, 9907c:
	 * setsockopt 12425, 12438, 12433, 132 bytes; vlan_port_set the vid
	 * @0, member @0x18, untag @0x1c; portPvid_set the port @0x34, pvid
	 * @0x44; vlanFunctionEnable_set the enable @0x2c), encoded in
	 * ladder.c: a debug-only build has their only callers. Not verified: no
	 * stick has run any of them; the 2IY3's diag issues each through
	 * the same librtk wrapper. */
	[RT_L2_ADDR_ADD] = { "rtk_l2_addr_add", 's', 10837, 516, 0 },
	[RT_ACL_FIELD_ADD] = { "rtk_acl_igrRuleField_add", 's', 10222, 500, 0 },
	[RT_ACL_ENTRY_ADD] = { "rtk_acl_igrRuleEntry_add", 's', 10223, 500, 0 },
	[RT_ACL_ENTRY_DEL] = { "rtk_acl_igrRuleEntry_del", 's', 10224, 500, 0 },
	[RT_VLAN_PORT_SET] = { "rtk_vlan_port_set", 's', 12425, 132, 0 },
	[RT_PVID_SET] = { "rtk_vlan_portPvid_set", 's', 12438, 132, 0 },
	[RT_VLAN_EN_SET] = { "rtk_vlan_vlanFunctionEnable_set", 's', 12433, 132, 0 },
	/* stock Init_rg_api and Init_RG_ELan, and startup's gateway service
	 * ports (boot.c). The librtk wrappers (2IY3 d38a8, d3448, cd348)
	 * copy the caller's struct in whole, getsockopt, and copy it back;
	 * not verified until `odi probe` on stock and on odi agree. */
	[RT_RG_INIT_SET] = { "rtk_rg_initParam_set", 'r', 13219, 156, 0 },
	[RT_RG_LAN_ADD] = { "rtk_rg_lanInterface_add", 'r', 13220, 76, 0 },
	[RT_RG_GWSVC_ADD] = { "rtk_rg_gatewayServicePortRegister_add", 'r', 13308, 16, 0 },
	/* Init_rg_api's control-packet ACLs (boot.c): the wrapper (2IY3
	 * d1570) copies the 416-byte rule in with the index @0x1a0,
	 * getsockopt 13250 with length 424, and copies both back */
	[RT_RG_ACL_ADD] = { "rtk_rg_aclFilterAndQos_add", 'r', 13250, 424, 0 },
	/* rtk_rg_shareMeter_set(index, rate, ifg): setsockopt 13253, 12
	 * bytes, the three arguments in order (2IY3 c956c) */
	[RT_RG_METER_SET] = { "rtk_rg_shareMeter_set", 's', 13253, 12, 0 },
	/* rtk_rg_interface_del(idx): the wrapper (2IY3 cad1c) stores idx at
	 * the start of its buffer and calls setsockopt (the same GOT slot
	 * as shareMeter_set's) with 13219 and length 4: a set, whose
	 * number the get side gives initParam_set. libmib's
	 * RG_Del_All_LAN_Interfaces (334f0) calls it for every index
	 * Init_RG_ELan recorded in /var/rg_lan_inf_idx. */
	[RT_RG_INTF_DEL] = { "rtk_rg_interface_del", 's', 13219, 4, 0 },
	/* rtk_rg_aclFilterAndQos_del(idx): the wrapper (2IY3 ca8f8) stores
	 * idx at the start of its buffer and calls setsockopt with 13227
	 * and length 4, as interface_del. The debug build's ladder undoes
	 * its own rule with it. */
	[RT_RG_ACL_DEL] = { "rtk_rg_aclFilterAndQos_del", 's', 13227, 4, 0 },
};

const char *const rt_mib_names[RT_MIB_NCOUNTERS] = {
	"ifInOctets",
	"ifInUcastPkts",
	"ifInMulticastPkts",
	"ifInBroadcastPkts",
	"ifInDiscards",
	"ifOutOctets",
	"ifOutDiscards",
	"ifOutUcastPkts",
	"ifOutMulticastPkts",
	"ifOutBroadcastPkts",
	"dot1dPortDelayExceedDiscards",
	"dot1dTpPortInDiscards",
	"dot1dTpHcPortInDiscards",
	"dot3InPauseFrames",
	"dot3OutPauseFrames",
	"dot3OutPauseOnFrames",
	"dot3StatsAlignmentErrors",
	"dot3StatsFcsErrors",
	"dot3StatsSingleCollisionFrames",
	"dot3StatsMultipleCollisionFrames",
	"dot3StatsDeferredTransmissions",
	"dot3StatsLateCollisions",
	"dot3StatsExcessiveCollisions",
	"dot3StatsFrameTooLongs",
	"dot3StatsSymbolErrors",
	"dot3ControlInUnknownOpcodes",
	"etherStatsDropEvents",
	"etherStatsOctets",
	"etherStatsBroadcastPkts",
	"etherStatsMulticastPkts",
	"etherStatsUndersizePkts",
	"etherStatsOversizePkts",
	"etherStatsFragments",
	"etherStatsJabbers",
	"etherStatsCollisions",
	"etherStatsCRCAlignErrors",
	"etherStatsPkts64Octets",
	"etherStatsPkts65to127Octets",
	"etherStatsPkts128to255Octets",
	"etherStatsPkts256to511Octets",
	"etherStatsPkts512to1023Octets",
	"etherStatsPkts1024to1518Octets",
	"etherStatsTxOctets",
	"etherStatsTxUndersizePkts",
	"etherStatsTxOversizePkts",
	"etherStatsTxPkts64Octets",
	"etherStatsTxPkts65to127Octets",
	"etherStatsTxPkts128to255Octets",
	"etherStatsTxPkts256to511Octets",
	"etherStatsTxPkts512to1023Octets",
	"etherStatsTxPkts1024to1518Octets",
	"etherStatsTxPkts1519toMaxOctets",
	"etherStatsTxBroadcastPkts",
	"etherStatsTxMulticastPkts",
	"etherStatsTxFragments",
	"etherStatsTxJabbers",
	"etherStatsTxCRCAlignErrors",
	"etherStatsRxUndersizePkts",
	"etherStatsRxUndersizeDropPkts",
	"etherStatsRxOversizePkts",
	"etherStatsRxPkts64Octets",
	"etherStatsRxPkts65to127Octets",
	"etherStatsRxPkts128to255Octets",
	"etherStatsRxPkts256to511Octets",
	"etherStatsRxPkts512to1023Octets",
	"etherStatsRxPkts1024to1518Octets",
	"etherStatsRxPkts1519toMaxOctets",
	"inOamPduPkts",
	"outOamPduPkts",
};

int rt_mib_supported(int idx)
{
	/* dal_rtl9602c_stat_port_get's jump table (librtk 0x4a2fc): these
	 * types go to its "return 1" (4a3cc), RT_ERR_INPUT, the code its
	 * port and index checks return too (RT_ERR_FAILED is -1) */
	static const unsigned char none[] = { 4,  10, 12, 15, 16, 17, 23, 27, 28, 29, 30, 31,
					      36, 37, 38, 39, 40, 41, 42, 54, 55, 56, 58 };
	unsigned i;

	if (idx < 0 || idx >= RT_MIB_NCOUNTERS)
		return 0;
	for (i = 0; i < sizeof(none); i++)
		if (idx == none[i])
			return 0;
	return 1;
}

const char *const rt_pon_state_names[8] = {
	"unknown",    "O1 initial",   "O2 standby", "O3 serial number",
	"O4 ranging", "O5 operation", "O6 popup",   "O7 emergency stop",
};

const char *const rt_alarm_names[8] = {
	"none", "LOS", "LOF", "LOM", "SF", "SD", "TX too long", "TX mismatch",
};

uint32_t rt_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

void rt_put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static void rt_put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

void rt_enc(uint8_t *buf, enum rt_call c)
{
	memset(buf, 0, rt_calls[c].len);
}

/* alarmStatus_get: sw a0,0x24(sp) at 93114, buffer sp+0x24 (93154);
 * status read back from 0x28(sp) at 93170. */
void rt_enc_alarm(uint8_t *buf, int type)
{
	rt_enc(buf, RT_ALARM);
	rt_put32(buf + 0, (uint32_t)type);
}

uint32_t rt_dec_alarm(const uint8_t *buf)
{
	return rt_be32(buf + 4);
}

/* ponStatus_get: the caller's int is the buffer (a3 = a0 at 93c6c). */
uint32_t rt_dec_pon_status(const uint8_t *buf)
{
	return rt_be32(buf);
}

/* serialNumber_get: the caller's 8-byte struct is the buffer (93ddc):
 * 4 vendor characters, then 4 bytes of vendor-specific serial. */
void rt_dec_serial(const uint8_t *buf, char out[13])
{
	int k;

	for (k = 0; k < 4; k++)
		out[k] = (char)(buf[k] >= 0x20 && buf[k] < 0x7f ? buf[k] : '?'); /* ASCII */
	snprintf(out + 4, 9, "%02X%02X%02X%02X", buf[4], buf[5], buf[6], buf[7]);
}

/* ponmac_mode_get: buffer sp+0x24, mode read from 0x64(sp) (a21b0). */
uint32_t rt_dec_pon_mode(const uint8_t *buf)
{
	return rt_be32(buf + 0x40);
}

/* ponmac_linkState_get: buffer sp+0x24 (a1fdc); mode stored at
 * 0x64(sp) (a1f98); sd and sync read from 0x68/0x6c(sp) (a1ff8). */
void rt_enc_link(uint8_t *buf, int mode)
{
	rt_enc(buf, RT_LINK);
	rt_put32(buf + 0x40, (uint32_t)mode);
}

void rt_dec_link(const uint8_t *buf, uint32_t *sd, uint32_t *sync)
{
	*sd = rt_be32(buf + 0x44);
	*sync = rt_be32(buf + 0x48);
}

/* ponmac_transceiver_get: memset 100 at sp+0x24 (a2cf4); type at
 * 0x48(sp) (a2d18); 24 bytes copied out from 0x4c..0x63(sp) (a2d78). */
void rt_enc_trcv(uint8_t *buf, int type)
{
	rt_enc(buf, RT_TRCV);
	rt_put32(buf + 0x24, (uint32_t)type);
}

const uint8_t *rt_dec_trcv(const uint8_t *buf)
{
	return buf + 0x28;
}

/* stat_port_get: buffer sp+0x28 (c0b3c); port at 0x28(sp) (c0af4),
 * counter index at 0x48(sp) (c0afc); the u64 is read as the words at
 * 0x38 and 0x3c(sp), high word first (c0b58). */
void rt_enc_stat_get(uint8_t *buf, int port, int idx)
{
	rt_enc(buf, RT_STAT_GET);
	rt_put32(buf + 0, (uint32_t)port);
	rt_put32(buf + 0x20, (uint32_t)idx);
}

uint64_t rt_dec_stat(const uint8_t *buf)
{
	return (uint64_t)rt_be32(buf + 0x10) << 32 | rt_be32(buf + 0x14);
}

/* stat_port_reset: buffer sp+0x20, port at 0x20(sp) (bff74). */
void rt_enc_stat_reset(uint8_t *buf, int port)
{
	rt_enc(buf, RT_STAT_RESET);
	rt_put32(buf, (uint32_t)port);
}

/* vlan_portPvid_get: buffer sp+0x24 (9aa3c); port at 0x58(sp)
 * (9a9f8); pvid read from 0x68(sp) (9aa58). */
void rt_enc_pvid_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_PVID_GET);
	rt_put32(buf + 0x34, (uint32_t)port);
}

uint32_t rt_dec_pvid(const uint8_t *buf)
{
	return rt_be32(buf + 0x44);
}

/* rate_shareMeter_get: buffer sp+0x24; index at 0x40(sp) (974a0);
 * rate and ifg read from 0x28/0x2c(sp) (97514). The set variant uses
 * the same offsets (rtk_abi: idx@0x1c, rate@0x4, ifg@0x8). */
void rt_enc_meter_get(uint8_t *buf, int idx)
{
	rt_enc(buf, RT_METER_GET);
	rt_put32(buf + 0x1c, (uint32_t)idx);
}

void rt_dec_meter(const uint8_t *buf, uint32_t *rate, uint32_t *ifg)
{
	*rate = rt_be32(buf + 4);
	*ifg = rt_be32(buf + 8);
}

void rt_enc_meter_set(uint8_t *buf, int idx, uint32_t rate, int ifg)
{
	rt_enc(buf, RT_METER_SET);
	rt_put32(buf + 4, rate);
	rt_put32(buf + 8, (uint32_t)ifg);
	rt_put32(buf + 0x1c, (uint32_t)idx);
}

/* rate_shareMeterMode_get: buffer sp+0x24; index at 0x40(sp) (971cc);
 * mode read from 0x58(sp) (9722c). 0 = bits, 1 = packets. */
void rt_enc_meter_mode_get(uint8_t *buf, int idx)
{
	rt_enc(buf, RT_METER_MODE_GET);
	rt_put32(buf + 0x1c, (uint32_t)idx);
}

uint32_t rt_dec_meter_mode(const uint8_t *buf)
{
	return rt_be32(buf + 0x34);
}

void rt_enc_meter_mode_set(uint8_t *buf, int idx, int mode)
{
	rt_enc(buf, RT_METER_MODE_SET);
	rt_put32(buf + 0x1c, (uint32_t)idx);
	rt_put32(buf + 0x34, (uint32_t)mode);
}

/* stormControlPortEnable_get: buffer sp+0x24; port at 0x24(sp)
 * (977fc), type at 0x3c(sp) (97804); enable read from 0x30(sp) (97868). */
void rt_enc_storm_port_get(uint8_t *buf, int port, int type)
{
	rt_enc(buf, RT_STORM_PORT_GET);
	rt_put32(buf + 0, (uint32_t)port);
	rt_put32(buf + 0x18, (uint32_t)type);
}

uint32_t rt_dec_storm_port(const uint8_t *buf)
{
	return rt_be32(buf + 0xc);
}

void rt_enc_storm_port_set(uint8_t *buf, int port, int type, int enable)
{
	rt_enc(buf, RT_STORM_PORT_SET);
	rt_put32(buf + 0, (uint32_t)port);
	rt_put32(buf + 0xc, (uint32_t)enable);
	rt_put32(buf + 0x18, (uint32_t)type);
}

/* stormControlMeterIdx_get: buffer sp+0x24; port 0x24(sp) (9790c),
 * type 0x3c(sp) (97914); index read from 0x40(sp) (97978). */
void rt_enc_storm_idx_get(uint8_t *buf, int port, int type)
{
	rt_enc(buf, RT_STORM_IDX_GET);
	rt_put32(buf + 0, (uint32_t)port);
	rt_put32(buf + 0x18, (uint32_t)type);
}

uint32_t rt_dec_storm_idx(const uint8_t *buf)
{
	return rt_be32(buf + 0x1c);
}

void rt_enc_storm_idx_set(uint8_t *buf, int port, int type, int idx)
{
	rt_enc(buf, RT_STORM_IDX_SET);
	rt_put32(buf + 0, (uint32_t)port);
	rt_put32(buf + 0x18, (uint32_t)type);
	rt_put32(buf + 0x1c, (uint32_t)idx);
}

/* stormControlEnable_set: the caller's 7 bytes (one per storm type)
 * copied to 0x40..0x46(sp), buffer sp+0x20 (96490..964c8); the get
 * reads them back from 0x44..0x4a(sp) with buffer sp+0x24 (9773c). */
void rt_enc_storm_en_set(uint8_t *buf, const uint8_t en[RT_STORM_NTYPES])
{
	rt_enc(buf, RT_STORM_EN_SET);
	memcpy(buf + 0x20, en, RT_STORM_NTYPES);
}

void rt_dec_storm_en(const uint8_t *buf, uint8_t en[RT_STORM_NTYPES])
{
	memcpy(en, buf + 0x20, RT_STORM_NTYPES);
}

/* switch_maxPktLenByPort_get: buffer sp+0x24; port at 0x264(sp)
 * (a3a24); length read from 0x270(sp) (a3a84). The set: buffer
 * sp+0x20, port 0x260(sp), length 0x26c(sp) (a31ec, a31f4). */
void rt_enc_maxpkt_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_MAXPKT_GET);
	rt_put32(buf + 0x240, (uint32_t)port);
}

uint32_t rt_dec_maxpkt(const uint8_t *buf)
{
	return rt_be32(buf + 0x24c);
}

void rt_enc_maxpkt_set(uint8_t *buf, int port, uint32_t len)
{
	rt_enc(buf, RT_MAXPKT_SET);
	rt_put32(buf + 0x240, (uint32_t)port);
	rt_put32(buf + 0x24c, len);
}

/* switch_deviceInfo_get: the caller's struct is copied in and out at
 * offset 0 (a441c..a4500). libmib's RTK_Setup_Storm_Control reads the
 * shared-meter count from that struct at 0xd4 - 0x20 = 0xb4 (2dab0)
 * and uses the last meter. */
uint32_t rt_dec_devinfo_meters(const uint8_t *buf)
{
	return rt_be32(buf + 0xb4);
}

/* port_adminEnable_get: buffer sp+0x24, port stored at 0x24(sp)
 * (b7e48), enable read from 0x3c(sp) (b7ea8). The set: buffer sp+0x20,
 * port 0x20(sp) (b9cfc), enable 0x38(sp) (b9d04). */
void rt_enc_port_admin_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_PORT_ADMIN_GET);
	rt_put32(buf, (uint32_t)port);
}

uint32_t rt_dec_port_admin(const uint8_t *buf)
{
	return rt_be32(buf + 0x18);
}

void rt_enc_port_admin_set(uint8_t *buf, int port, int enable)
{
	rt_enc(buf, RT_PORT_ADMIN_SET);
	rt_put32(buf, (uint32_t)port);
	rt_put32(buf + 0x18, (uint32_t)enable);
}

/* port_link_get: buffer sp+0x24, port stored at 0x24(sp) (b9384),
 * the link read from 0x28(sp) = 0x4 (b93e4); the 2C3's (b64cc) is the
 * same. */
void rt_enc_port_link_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_PORT_LINK_GET);
	rt_put32(buf, (uint32_t)port);
}

uint32_t rt_dec_port_link(const uint8_t *buf)
{
	return rt_be32(buf + 4);
}

void rt_enc_reg_get(uint8_t *buf, uint32_t addr)
{
	rt_enc(buf, RT_REG_GET);
	rt_put32(buf, addr);
}

void rt_enc_reg_set(uint8_t *buf, uint32_t addr, uint32_t value)
{
	rt_enc(buf, RT_REG_SET);
	rt_put32(buf, addr);
	rt_put32(buf + 4, value);
}

uint32_t rt_dec_reg(const uint8_t *buf)
{
	return rt_be32(buf + 4);
}

/* gpon_deActivate (953a8): a 4-byte buffer at sp+0x20, never written.
 * gpon_activate (95454): initState stored at 0x30(sp), the buffer; stock
 * boa calls it with 0 (41c48c: move a0,zero), after printing "GPON
 * Activate again.". */
void rt_enc_gpon_activate(uint8_t *buf, uint32_t init_state)
{
	rt_enc(buf, RT_GPON_ACT);
	rt_put32(buf, init_state);
}

/* The largest learning limit, which the chip takes as "unlimited":
 * rtk_switch_devInfo_t's L2 learning maximum. Each stick's OMCI module
 * compares the OLT's limit with it to mean "no limit"
 * (pf_rtl96xx_SetMacLearnLimit): the 2IY3's pf_rg.ko reads 0x180(sp)
 * with the struct at sp+0x20, the 2C3's pf_rtk.ko 0x170(sp) with it at
 * sp+0x10; both 0x160. The RTDRV buffer is that struct. Both sticks'
 * diag write the chip maximum for `limit-learning count unlimited`. */
uint32_t rt_dec_devinfo_learn_max(const uint8_t *buf)
{
	return rt_be32(buf + 0x160);
}

/* L2 gets (516 bytes, buffer sp+0x24), read by `odi probe` only.
 * aging_get reads 0x5c(sp) (b02f4) -> 0x38, in 0.1 s: the 2IY3's
 * pf_rg.ko (pf_rtl96xx_GetBridgeTblPerPort) reports an entry's age as
 * age * (aging / 70), seconds per step of the 3-bit age (its fallback,
 * 42, is 300 s / 7). */
uint32_t rt_dec_l2_aging(const uint8_t *buf)
{
	return rt_be32(buf + 0x38);
}

/* portLimitLearningCnt_get: port 0x58(sp) (b0454) -> 0x34, count read
 * from 0x50(sp) (b04b4) -> 0x2c. The action get: port 0x58(sp) (b0374),
 * action from 0x54(sp) (b03d4) -> 0x30. */
void rt_enc_l2_limit_get(uint8_t *buf, enum rt_call c, int port)
{
	rt_enc(buf, c);
	rt_put32(buf + 0x34, (uint32_t)port);
}
uint32_t rt_dec_l2_limit(const uint8_t *buf)
{
	return rt_be32(buf + 0x2c);
}
uint32_t rt_dec_l2_limact(const uint8_t *buf)
{
	return rt_be32(buf + 0x30);
}

/* flushLinkDownPortAddrEnable_get reads 0x24(sp) (b0db0) -> 0. */
uint32_t rt_dec_l2_flush(const uint8_t *buf)
{
	return rt_be32(buf);
}

/* rtk_rg_softwareSourceAddrLearningLimit_set(info, port) (2IY3 librtk
 * c9f9c): the struct comes by value in a0/a1 and is stored at 0x20(sp)
 * and 0x24(sp), the port from a2 at 0x28(sp), then setsockopt 13239
 * with sp+0x20 and length 12. The _get (cf494) stores the struct's two
 * words at 0x24(sp) and 0x28(sp) and the port at 0x2c(sp), getsockopt
 * 13275 with sp+0x24 and length 12, and copies @0 and @4 back. */
void rt_enc_rg_salimit_set(uint8_t *buf, int port, int32_t limit)
{
	rt_enc(buf, RT_RG_SALIMIT_SET);
	rt_put32(buf, (uint32_t)limit);
	rt_put32(buf + 4, RT_RG_SA_DROP);
	rt_put32(buf + 8, (uint32_t)port);
}
void rt_enc_rg_salimit_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_RG_SALIMIT_GET);
	rt_put32(buf + 8, (uint32_t)port);
}
void rt_dec_rg_salimit(const uint8_t *buf, int32_t *limit, uint32_t *action)
{
	*limit = (int32_t)rt_be32(buf);
	*action = rt_be32(buf + 4);
}

/* port_macForceAbility_get: buffer sp+0x24, port at 0x24(sp) (b75f0);
 * the 44-byte rtk_port_macAbility_t copied out from 0xf0(sp) = buffer
 * 0xcc (b7650..b769c). The set copies the struct, passed by value, to
 * 0xec(sp) with the buffer at sp+0x20: also 0xcc (b97b4..b9824), port at
 * 0x20(sp). Field order: the columns of the 2C3 diag's `port get
 * mac-force` (Speed Duplex Fiber1G Link TX_FC RX_FC NWAY MASTER FAULT
 * LPI-100M LPI-Giga), read from the words 0x58..0x80 of its frame;
 * its `port set mac-force ... ability 1000f` writes speed 2 duplex 1
 * and `flow-control enable` TX_FC and RX_FC (508140..5086d8). */
void rt_enc_macforce_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_MACFORCE_GET);
	rt_put32(buf, (uint32_t)port);
}

void rt_dec_macforce(const uint8_t *buf, struct rt_macab *m)
{
	int k;

	for (k = 0; k < RT_MACAB_WORDS; k++)
		m->w[k] = rt_be32(buf + 0xcc + 4 * (size_t)k);
}

void rt_enc_macforce_set(uint8_t *buf, int port, const struct rt_macab *m)
{
	int k;

	rt_enc(buf, RT_MACFORCE_SET);
	rt_put32(buf, (uint32_t)port);
	for (k = 0; k < RT_MACAB_WORDS; k++)
		rt_put32(buf + 0xcc + 4 * (size_t)k, m->w[k]);
}

/* port_macForceAbilityState_get: buffer sp+0x24, port 0x24(sp)
 * (b7510), state read from 0x18 (rtk_abi). The set: buffer sp+0x20,
 * port 0x20(sp), state 0x38(sp) = 0x18 (b9708, b9710). */
void rt_enc_macforce_st_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_MACFORCE_ST_GET);
	rt_put32(buf, (uint32_t)port);
}

uint32_t rt_dec_macforce_st(const uint8_t *buf)
{
	return rt_be32(buf + 0x18);
}

void rt_enc_macforce_st_set(uint8_t *buf, int port, int enable)
{
	rt_enc(buf, RT_MACFORCE_ST_SET);
	rt_put32(buf, (uint32_t)port);
	rt_put32(buf + 0x18, (uint32_t)enable);
}

/* SFF-8472 A2h scaling; librtk's _get_data_by_type does the same for
 * voltage, bias and power (3c804, 3c898, 3cb44), but replaces the
 * temperature with banded values plus rand() (3c9c4..), so its
 * temperature is not comparable. */
int rt_trcv_value(int type, const uint8_t *raw, double *v)
{
	unsigned w = (unsigned)raw[0] << 8 | raw[1];

	switch (type) {
	case RT_TRCV_TEMP:
		*v = (double)(int16_t)w / 256.0; /* deg C */
		return 0;
	case RT_TRCV_VOLT:
		*v = w / 10000.0; /* V */
		return 0;
	case RT_TRCV_BIAS:
		*v = w * 2 / 1000.0; /* mA */
		return 0;
	case RT_TRCV_TXPWR:
	case RT_TRCV_RXPWR:
		if (!w) {
			*v = -40.0;
			return 0;
		}
		*v = 10.0 * log10(w / 10000.0); /* dBm */
		return 0;
	default: return -1;
	}
}

int rt_do_get(const struct rtio *io, enum rt_call c, uint8_t *buf)
{
	if (rt_calls[c].dir != 'g')
		return -22;
	return io->get(io->ctx, rt_calls[c].opt, buf, rt_calls[c].len);
}

int rt_do_set(const struct rtio_rw *io, enum rt_call c, const uint8_t *buf)
{
	if (rt_calls[c].dir != 's')
		return -22;
	return io->set(io->ro.ctx, rt_calls[c].opt, buf, rt_calls[c].len);
}

int rt_do_rg(const struct rtio_rw *io, enum rt_call c, uint8_t *buf)
{
	if (rt_calls[c].dir != 'r')
		return -22;
	return io->ro.get(io->ro.ctx, rt_calls[c].opt, buf, rt_calls[c].len);
}

int rt_pon_status(const struct rtio *io, uint32_t *st)
{
	uint8_t b[4];
	int rc;

	rt_enc(b, RT_PON_STATUS);
	if (!(rc = rt_do_get(io, RT_PON_STATUS, b)))
		*st = rt_dec_pon_status(b);
	return rc;
}

int rt_alarm(const struct rtio *io, int type, uint32_t *st)
{
	uint8_t b[8];
	int rc;

	rt_enc_alarm(b, type);
	if (!(rc = rt_do_get(io, RT_ALARM, b)))
		*st = rt_dec_alarm(b);
	return rc;
}

int rt_serial(const struct rtio *io, char out[13])
{
	uint8_t b[8];
	int rc;

	rt_enc(b, RT_SERIAL);
	if (!(rc = rt_do_get(io, RT_SERIAL, b)))
		rt_dec_serial(b, out);
	return rc;
}

int rt_link(const struct rtio *io, uint32_t *mode, uint32_t *sd, uint32_t *sync)
{
	uint8_t b[100];
	int rc;

	rt_enc(b, RT_PON_MODE);
	if ((rc = rt_do_get(io, RT_PON_MODE, b)))
		return rc;
	*mode = rt_dec_pon_mode(b);
	rt_enc_link(b, (int)*mode);
	if (!(rc = rt_do_get(io, RT_LINK, b)))
		rt_dec_link(b, sd, sync);
	return rc;
}

int rt_trcv(const struct rtio *io, int type, uint8_t raw[24])
{
	uint8_t b[100];
	int rc;

	rt_enc_trcv(b, type);
	if (!(rc = rt_do_get(io, RT_TRCV, b)))
		memcpy(raw, rt_dec_trcv(b), 24);
	return rc;
}

int rt_stat(const struct rtio *io, int port, int idx, uint64_t *v)
{
	uint8_t b[376];
	int rc;

	rt_enc_stat_get(b, port, idx);
	if (!(rc = rt_do_get(io, RT_STAT_GET, b)))
		*v = rt_dec_stat(b);
	return rc;
}

int rt_meters(const struct rtio *io, uint32_t *n)
{
	uint8_t b[656];
	int rc;

	rt_enc(b, RT_DEVINFO);
	if (!(rc = rt_do_get(io, RT_DEVINFO, b)))
		*n = rt_dec_devinfo_meters(b);
	return rc;
}

int rt_storm_en_get(const struct rtio *io, uint8_t en[RT_STORM_NTYPES])
{
	uint8_t b[64];
	int rc;

	rt_enc(b, RT_STORM_EN_GET);
	if (!(rc = rt_do_get(io, RT_STORM_EN_GET, b)))
		rt_dec_storm_en(b, en);
	return rc;
}

int rt_host_port(const struct rtio *io, int *up)
{
	uint8_t b[RT_BUF_MAX];
	int rc;

	rt_enc_port_link_get(b, RT_PORT_LAN);
	if (!(rc = rt_do_get(io, RT_PORT_LINK_GET, b)))
		*up = rt_dec_port_link(b) != 0;
	return rc;
}

int rt_host_sds(const struct rtio *io, uint32_t *v)
{
	uint8_t b[RT_BUF_MAX];
	int k, rc = 0;

	*v = 0;
	for (k = 0; k < 2 && !rc; k++) {
		rt_enc_reg_get(b, RT_SDS_LINK_REG);
		rc = rt_do_get(io, RT_REG_GET, b);
	}
	if (!rc)
		*v = rt_dec_reg(b);
	return rc;
}

int rt_host_link(const struct rtio *io, char *why, size_t cap)
{
	uint32_t v;
	int up = 0;

	if (rt_host_port(io, &up)) {
		snprintf(why, cap, "port unreadable");
		return 0;
	}
	if (!up) {
		snprintf(why, cap, "port down");
		return 0;
	}
	if (rt_host_sds(io, &v)) {
		snprintf(why, cap, "port up, SerDes status unreadable");
		return 0;
	}
	snprintf(why, cap, "port up, SerDes status 0x%08x", (unsigned)v);
	return v == RT_SDS_LINK_UP;
}

int rt_walk_next(int32_t got, int32_t *idx)
{
	if (got == INT32_MAX)
		return 0;
	*idx = got + 1;
	return 1;
}

const char *rt_strerr(int rc, char *buf, unsigned cap)
{
	if (!rc)
		snprintf(buf, cap, "ok");
	else if (rc < 0)
		snprintf(buf, cap, "%s", strerror(-rc));
	else
		snprintf(buf, cap, "RT_ERR 0x%x", (unsigned)rc);
	return buf;
}

/* gpio_databit_set: buffer sp+32; pin stored at 0x20(sp) (9f948), value
 * at 0x2c(sp) (9f950). The 2C3's wrapper (9cac0) is instruction for
 * instruction the same. */
void rt_enc_gpio_data_set(uint8_t *buf, int pin, int value)
{
	rt_enc(buf, RT_GPIO_DATA_SET);
	rt_put32(buf + 0, (uint32_t)pin);
	rt_put32(buf + 12, (uint32_t)value);
}

/* l2_portLookupMissAction_set: buffer sp+0x20; port 0x54(sp) (ada48)
 * -> 0x34, type 0x5c(sp) (ada50) -> 0x3c, action 0x60(sp) (ada58) ->
 * 0x40. The 2C3's wrapper (aabc4) is instruction for instruction the
 * same. */
void rt_enc_l2_lmiss_set(uint8_t *buf, int port, int type, int action)
{
	rt_enc(buf, RT_L2_LMISS_SET);
	rt_put32(buf + 0x34, (uint32_t)port);
	rt_put32(buf + 0x3c, (uint32_t)type);
	rt_put32(buf + 0x40, (uint32_t)action);
}

/* pon_led_SpecType_set: buffer sp+0x20, 12 bytes; type stored at
 * 0x20(sp) (2IY3 c4670) -> 0. The 2C3's wrapper (c17e4) is instruction
 * for instruction the same. Stock leaves bytes 4-11 as stack garbage;
 * rt_enc zeroes them. */
void rt_enc_pon_led_set(uint8_t *buf, uint32_t type)
{
	rt_enc(buf, RT_PON_LED_SET);
	rt_put32(buf + 0, type);
}

/* initParam_set: libmib Init_rg_api (2IY3) memsets the 156 bytes at
 * sp+36 (37198), then: bit 29 from MAC_BASED_TAG_DECISION & 1 (371c8..
 * 37200), the five VLAN ids at @4..@0x14 (sw 40..56(sp), 3723c..372b0),
 * bit 28 set or cleared by PON_MODE == 1 (372b8..372f8), bits 31:30 = 1
 * or 0 by MP_MODE & 4 (3730c..3734c). diag's `rg init callback`
 * handlers store the same fields the same way (56212c: igmpSnooping
 * <<30 masked 0x3fffffff, macBasedTag <<29, wanPortGponMode <<28,
 * ivlMulticastSupport bit 27; 562cf8: fwdVlan_CPU, _CPU_SVLAN,
 * _Proto_Block, _BD_Int, _BD_Oth at @4..@0x14). */
void rt_enc_rg_init(uint8_t *buf, const struct rt_rg_init *p)
{
	rt_enc(buf, RT_RG_INIT_SET);
	rt_put32(buf, (p->igmp_snooping & 3) << 30 | (p->mac_based_tag & 1) << 29 |
			  (p->wan_gpon_mode & 1) << 28 | (p->ivl_multicast & 1) << 27);
	rt_put32(buf + 0x04, p->fwd_vlan_cpu);
	rt_put32(buf + 0x08, p->fwd_vlan_cpu_svlan);
	rt_put32(buf + 0x0c, p->fwd_vlan_proto_block);
	rt_put32(buf + 0x10, p->fwd_vlan_bind_internet);
	rt_put32(buf + 0x14, p->fwd_vlan_bind_other);
}

void rt_dec_rg_init(const uint8_t *buf, struct rt_rg_init *p)
{
	uint32_t w = rt_be32(buf);

	p->igmp_snooping = w >> 30;
	p->mac_based_tag = w >> 29 & 1;
	p->wan_gpon_mode = w >> 28 & 1;
	p->ivl_multicast = w >> 27 & 1;
	p->fwd_vlan_cpu = rt_be32(buf + 0x04);
	p->fwd_vlan_cpu_svlan = rt_be32(buf + 0x08);
	p->fwd_vlan_proto_block = rt_be32(buf + 0x0c);
	p->fwd_vlan_bind_internet = rt_be32(buf + 0x10);
	p->fwd_vlan_bind_other = rt_be32(buf + 0x14);
}

const char *rt_rg_vlan_use(long long vid)
{
	switch (vid) {
	case RT_RG_VLAN_PROTO_BLOCK: return "RG's protocol-block VLAN";
	case RT_RG_VLAN_CPU: return "RG's CPU VLAN";
	case RT_RG_VLAN_CPU_SVLAN: return "RG's CPU SVLAN";
	case RT_RG_VLAN_BIND_INTERNET: return "RG's bind-internet VLAN";
	case RT_RG_LAN_VLAN: return "the untagged LAN interface's VLAN";
	default: break;
	}
	if (vid >= RT_RG_VLAN_BIND_OTHER && vid <= RT_RG_VLAN_BIND_OTHER + RT_RG_BIND_LAN_OFFSET)
		return "in RG's bind range";
	return NULL;
}

/* lanInterface_add: libmib Init_RG_ELan (2IY3) memsets 72 bytes at
 * sp+200 (367e8) and fills @0 ip_version (36818), @0x14 the IPv6
 * address and @0x24 its prefix (36888.., 368e0..), @0xc and @0x10 the
 * IPv4 address and mask (36a2c, 36a50), @4..9 the MAC (36a74..36a9c),
 * @0x30 the VLAN (36ac0), @0x38 -1 and @0x3c 1500 (36acc, 36ad8), @0x2c
 * the untagged ports and @0x28 the same | 0x18 (36b24, 36b2c). The
 * librtk wrapper (d3448) sends those 72 bytes and the caller's index
 * at @0x48 (d34f8: Init_RG_ELan passes -1), getsockopt 13220, and
 * hands the index back from @0x48. */
void rt_enc_rg_lan(uint8_t *buf, const struct rt_rg_lan *c, int32_t idx)
{
	rt_enc(buf, RT_RG_LAN_ADD);
	rt_put32(buf + 0x00, c->ip_version);
	memcpy(buf + 0x04, c->gmac, 6);
	rt_put32(buf + 0x0c, c->ip);
	rt_put32(buf + 0x10, c->mask);
	memcpy(buf + 0x14, c->ipv6, 16);
	rt_put32(buf + 0x24, c->ipv6_prefix);
	rt_put32(buf + 0x28, c->port_mask);
	rt_put32(buf + 0x2c, c->untag_mask);
	rt_put32(buf + 0x30, c->vlan);
	rt_put32(buf + 0x34, c->vlan_pri_enable);
	rt_put32(buf + 0x38, (uint32_t)c->vlan_pri);
	rt_put32(buf + 0x3c, c->mtu);
	rt_put32(buf + 0x40, c->ivl);
	rt_put32(buf + 0x44, c->replace_subnet);
	rt_put32(buf + RT_RG_LAN_CONF, (uint32_t)idx);
}

void rt_dec_rg_lan(const uint8_t *conf, struct rt_rg_lan *c)
{
	c->ip_version = rt_be32(conf);
	memcpy(c->gmac, conf + 0x04, 6);
	c->ip = rt_be32(conf + 0x0c);
	c->mask = rt_be32(conf + 0x10);
	memcpy(c->ipv6, conf + 0x14, 16);
	c->ipv6_prefix = rt_be32(conf + 0x24);
	c->port_mask = rt_be32(conf + 0x28);
	c->untag_mask = rt_be32(conf + 0x2c);
	c->vlan = rt_be32(conf + 0x30);
	c->vlan_pri_enable = rt_be32(conf + 0x34);
	c->vlan_pri = (int32_t)rt_be32(conf + 0x38);
	c->mtu = rt_be32(conf + 0x3c);
	c->ivl = rt_be32(conf + 0x40);
	c->replace_subnet = rt_be32(conf + 0x44);
}

int32_t rt_dec_rg_lan_idx(const uint8_t *buf)
{
	return (int32_t)rt_be32(buf + RT_RG_LAN_CONF);
}

void rt_enc_rg_intf_find(uint8_t *buf, int32_t idx)
{
	rt_enc(buf, RT_RG_INTF_FIND);
	rt_put32(buf + 0x188, (uint32_t)idx);
}

int32_t rt_dec_rg_intf_idx(const uint8_t *buf)
{
	return (int32_t)rt_be32(buf + 0x188);
}

int rt_dec_rg_intf_is_wan(const uint8_t *buf)
{
	return rt_be32(buf + RT_RG_INTF_IS_WAN) != 0;
}

const char *const rt_wan_type_names[8] = {
	"static", "dhcp", "pppoe", "bridge", "pptp", "l2tp", "dslite", "pppoe-dslite",
};

void rt_dec_rg_wan(const uint8_t *buf, uint32_t *type, uint8_t mac[6])
{
	*type = rt_be32(buf + 0x24);
	memcpy(mac, buf + 0x28, 6);
}

void rt_enc_rg_intf_del(uint8_t *buf, int32_t idx)
{
	rt_enc(buf, RT_RG_INTF_DEL);
	rt_put32(buf, (uint32_t)idx);
}

/* gatewayServicePortRegister_add: libmib RTK_RG_gatewayService_add
 * (2IY3 2de18..) fills valid = 1 @0 (sw 36(sp)), the port as a u16 @4
 * (sh 40(sp)) and type 1 @8 (sw 44(sp)); the wrapper (cd348) adds the
 * caller's index word @0xc, which stock leaves uninitialised (odi: 0),
 * getsockopt 13308. */
void rt_enc_rg_gwsvc(uint8_t *buf, unsigned port, uint32_t type)
{
	rt_enc(buf, RT_RG_GWSVC_ADD);
	rt_put32(buf, 1);
	rt_put16(buf + 4, (uint16_t)port);
	rt_put32(buf + 8, type);
}

/* aclFilterAndQos_add: libmib RTK_RG_Control_Packet_Ingress/Egress_ACL_Rule_set
 * (2IY3 2f408, 2d0bc) memset the 416 bytes and fill these fields; the
 * offsets and bits match diag's `rg set acl-filter` handlers (filter
 * bits: ingress_port_mask 0x1 @0x10, ethertype 0x8 @0x34 with its mask
 * @0x124, dmac 0x80 @0x6a with its mask @0x11a, l4 protocol 0x200 tcp
 * 0x400 udp, l4 source range 0x8000 @0xc0, destination range 0x10000
 * @0xc4; high word: ipv4_tagif 0x40 @0x10c, ipv6_tagif 0x80 @0x10e,
 * destination IPv6 0x10 @0xf6; action_type @0x154, qos_actions @0x158,
 * share meter @0x160, acl priority @0x163; acl_weight @0xc). The
 * index stock passes in is 0. */
static uint16_t rt_be16(const uint8_t *p)
{
	return (uint16_t)(p[0] << 8 | p[1]);
}

void rt_enc_rg_acl(uint8_t *buf, const struct rt_rg_acl *a)
{
	rt_enc(buf, RT_RG_ACL_ADD);
	rt_put32(buf + 0x00, a->fields_hi);
	rt_put32(buf + 0x04, a->fields_lo);
	rt_put32(buf + 0x0c, a->weight);
	rt_put32(buf + 0x10, a->port_mask);
	rt_put32(buf + 0x34, a->ethertype);
	memcpy(buf + 0x6a, a->dmac, 6);
	rt_put16(buf + 0xc0, a->sport_lo);
	rt_put16(buf + 0xc2, a->sport_hi);
	rt_put16(buf + 0xc4, a->dport_lo);
	rt_put16(buf + 0xc6, a->dport_hi);
	memcpy(buf + 0xf6, a->dip6, 16);
	rt_put16(buf + 0x10c, a->ipv4_tagif);
	rt_put16(buf + 0x10e, a->ipv6_tagif);
	memcpy(buf + 0x11a, a->dmac_mask, 6);
	rt_put32(buf + 0x124, a->ethertype_mask);
	memcpy(buf + 0x140, a->dip6_mask, 16);
	rt_put32(buf + 0x154, a->action);
	rt_put32(buf + 0x158, a->qos_actions);
	buf[0x160] = a->share_meter;
	buf[0x163] = a->priority;
}

void rt_enc_rg_acl_find(uint8_t *buf, int32_t idx)
{
	rt_enc(buf, RT_RG_ACL_FIND);
	rt_put32(buf + RT_RG_ACL_IDX, (uint32_t)idx);
}

void rt_dec_rg_acl(const uint8_t *buf, struct rt_rg_acl *a)
{
	memset(a, 0, sizeof(*a));
	a->fields_hi = rt_be32(buf + 0x00);
	a->fields_lo = rt_be32(buf + 0x04);
	a->weight = rt_be32(buf + 0x0c);
	a->port_mask = rt_be32(buf + 0x10);
	a->ethertype = rt_be32(buf + 0x34);
	memcpy(a->dmac, buf + 0x6a, 6);
	a->sport_lo = rt_be16(buf + 0xc0);
	a->sport_hi = rt_be16(buf + 0xc2);
	a->dport_lo = rt_be16(buf + 0xc4);
	a->dport_hi = rt_be16(buf + 0xc6);
	memcpy(a->dip6, buf + 0xf6, 16);
	a->ipv4_tagif = rt_be16(buf + 0x10c);
	a->ipv6_tagif = rt_be16(buf + 0x10e);
	memcpy(a->dmac_mask, buf + 0x11a, 6);
	a->ethertype_mask = rt_be32(buf + 0x124);
	memcpy(a->dip6_mask, buf + 0x140, 16);
	a->action = rt_be32(buf + 0x154);
	a->qos_actions = rt_be32(buf + 0x158);
	a->share_meter = buf[0x160];
	a->priority = buf[0x163];
}

int32_t rt_dec_rg_acl_idx(const uint8_t *buf)
{
	return (int32_t)rt_be32(buf + RT_RG_ACL_IDX);
}

void rt_enc_rg_meter(uint8_t *buf, uint32_t idx, uint32_t rate, uint32_t ifg)
{
	rt_enc(buf, RT_RG_METER_SET);
	rt_put32(buf, idx);
	rt_put32(buf + 4, rate);
	rt_put32(buf + 8, ifg);
}

/* vlan_port_set (9961c): buffer sp+32, vid @0 (sw a0 -> 32(sp)), the
 * caller's member and untag words to 56(sp) and 60(sp). */
void rt_enc_vlan_port_word(uint8_t *buf, enum rt_call c, int port)
{
	rt_enc(buf, c);
	rt_put32(buf + 0x34, (uint32_t)port);
}

uint32_t rt_dec_vlan_accept(const uint8_t *buf)
{
	return rt_be32(buf + 0x38);
}

uint32_t rt_dec_vlan_igrflt(const uint8_t *buf)
{
	return rt_be32(buf + 0x2c);
}

/* rtk_l2_ucastAddr_t: diag's `l2-table add mac-ucast vid <vid>
 * mac-address <mac> spn <port>` (4e4e94) clears 52 bytes and stores
 * the vid @0, the MAC @4, the port @0x14 and flags |= 0x40 @0x1c; the
 * `filter-id <fid>` form (4e5630) the fid @0xc; `static state enable`
 * (4e536c) flags |= 0x4; every form prints the index @0x2c. */
void rt_enc_l2_addr(uint8_t *buf, enum rt_call c, const struct rt_l2_ucast *u)
{
	uint8_t *e = buf + RT_L2_UCAST;

	rt_enc(buf, c);
	rt_put32(e, u->vid);
	memcpy(e + 4, u->mac, 6);
	rt_put32(e + 0xc, u->fid);
	rt_put32(e + 0x10, u->efid);
	rt_put32(e + 0x14, u->port);
	rt_put32(e + 0x1c, u->flags);
}

void rt_dec_l2_addr(const uint8_t *buf, struct rt_l2_ucast *u)
{
	const uint8_t *e = buf + RT_L2_UCAST;

	u->vid = rt_be32(e);
	memcpy(u->mac, e + 4, 6);
	u->fid = rt_be32(e + 0xc);
	u->efid = rt_be32(e + 0x10);
	u->port = rt_be32(e + 0x14);
	u->flags = rt_be32(e + 0x1c);
	u->index = rt_be32(e + 0x2c);
}

/* rtk_acl_ingress_entry_t: diag's `acl add entry index` (4d2180)
 * stores the index as a halfword @0; `acl set rule template entry`
 * (4d4948) a halfword @0x48; `acl set rule port` (4d4818) the port mask
 * @0x84; `acl set action trap-to-cpu` (4d623c) 1 @0x98 and 3 @0xd0,
 * `copy-to-cpu` (4d629c) 1 @0x98, 0 @0xd0 and 1 << cpu port @0xd4;
 * `acl get entry` (4d73a4) reads valid @0xfc. odi only reads entries:
 * the 2IY3 refuses a raw add while RG runs (rtdrv.h). */
/* What an entry get answers (its field list stays in the kernel). */
void rt_dec_acl(const uint8_t *buf, struct rt_acl_entry *a)
{
	const uint8_t *e = buf + RT_ACL_ENTRY;

	memset(a, 0, sizeof(*a));
	a->index = rt_be16(e);
	a->tmpl = rt_be16(e + 0x48);
	a->ports = rt_be32(e + 0x84);
	a->fwd_en = rt_be32(e + 0x98);
	a->fwd_act = rt_be32(e + 0xd0);
	a->fwd_ports = rt_be32(e + 0xd4);
	a->valid = rt_be32(e + 0xfc);
}

/* igrRuleEntry_get (9c22c) copies the caller's entry in @0x30: the
 * index is all it needs. */
void rt_enc_acl_get(uint8_t *buf, uint32_t index)
{
	rt_enc(buf, RT_ACL_ENTRY_GET);
	rt_put16(buf + RT_ACL_ENTRY, (uint16_t)index);
}

/* igrState_get (9c06c): buffer sp+36, port 384(sp), state 392(sp). */
void rt_enc_acl_state_get(uint8_t *buf, int port)
{
	rt_enc(buf, RT_ACL_STATE_GET);
	rt_put32(buf + 0x15c, (uint32_t)port);
}

uint32_t rt_dec_acl_state(const uint8_t *buf)
{
	return rt_be32(buf + 0x164);
}
