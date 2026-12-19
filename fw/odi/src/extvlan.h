/* vlan.mode = pvid: the 2C3's handling of the OLT's Extended VLAN tagging
 * ME (171) on the 2IY3.
 *
 * The 2IY3's mib_ExtVlanTagOperCfgData.so attaches ME 171 to each bridge
 * connection (ExtVlanTagOperCfgDataConnCheck). With it attached,
 * libomci_mib.so builds the connection's rules from ME 171 alone and never
 * applies omci_app's manual PVID (-iot_vt 1 -iot_vm 1 -iot_vid), so
 * untagged LAN frames never reach the service VLAN. The 2C3's function is
 * a stub that attaches nothing, and its manual PVID works. The image carries
 * a copy patched the same way (fw/image/patches/ext-vlan-off.patch); in
 * pvid mode odi bind-mounts it over the stock library before omci_app
 * starts, and in other modes it removes that mount. */
#ifndef ODI_EXTVLAN_H
#define ODI_EXTVLAN_H

#include <stdio.h>

#include "cfg.h"
#include "hw.h"

#define EV_STOCK "/lib/omci/mib_ExtVlanTagOperCfgData.so"
#define EV_PATCHED "/lib/odi/mib_ExtVlanTagOperCfgData.so"

/* Whether c's vlan.mode wants the patched library. */
int ev_want(const struct cfg *c);
/* Whether the patched library is mounted over the stock one (/proc/mounts). */
int ev_mounted(const struct hw_ro *h);
/* Before omci_app starts: mount or unmount as c's vlan.mode wants, logging
 * any change on o after pfx. 0, or -1 when that failed. */
int ev_sync(const struct cfg *c, const struct hw *h, const char *pfx, FILE *o);
/* The state, after "omci ext-vlan attach: ": "on (stock)" or "off (2C3
 * behaviour, pvid mode)", and a note when c's vlan.mode wants the other
 * (c NULL: no note). */
void ev_state(const struct hw_ro *h, const struct cfg *c, FILE *out);

/* Whether a file is bind-mounted over dir (/proc/mounts). */
int lib_mounted(const struct hw_ro *h, const char *dir);

/* Every vlan.mode: the OLT's Dot1RateLimiter (ME 298) as the OLT asks.
 *
 * Stock mib_Dot1RateLimiter.so passes each Traffic Descriptor's (ME 280)
 * CIR as the meter rate and its CBS as the bucket, and never reads PIR
 * or PBS; pf_rg makes CIR * 8 / 1024 kbps share meters of them and binds
 * the LAN port's unknown-unicast, broadcast and multicast storm control
 * to them. An OLT that sets only PIR (Calix: PIR 3000 bytes/s) gets
 * 0 kbps meters that drop every broadcast from the router (PPPoE PADI,
 * DHCP, ARP). G.988 takes a PIR below the CIR as the CIR, so the limit
 * the OLT asks for is max(CIR, PIR). The image carries a copy patched to
 * pass max(CIR,PIR) and max(CBS,PBS) (fw/image/patches/
 * rate-limiter-pir.patch); odi bind-mounts it over the stock library
 * before omci_app starts. */
#define RL_STOCK "/lib/omci/mib_Dot1RateLimiter.so"
#define RL_PATCHED "/lib/odi/mib_Dot1RateLimiter.so"

/* Before omci_app starts: mount the patched copy unless it is, logging it
 * on o after pfx. 0, or -1 when that failed. */
int rl_sync(const struct hw *h, const char *pfx, FILE *o);
/* After "omci rate-limiter: ": "max(CIR,PIR) (patched)" or the stock
 * state. */
void rl_state(const struct hw_ro *h, FILE *out);

/* Every vlan.mode: VLAN untag sets as the OLT's rules ask.
 *
 * pf_rg's omci_MaintainVlanTable works out, per VID, the ports that are
 * members and the ports that leave it untagged (a UNI whose rule adds
 * that VID to untagged frames), then writes each VLAN with
 * rtk_rg_cvlan_add: the members only. The untag set stays what RG had
 * (the CPU port), so with vlan.mode pvid the service VLAN reaches the LAN
 * port tagged and an untagged router never sees it. The 2C3's pf_rtk
 * writes both. The image carries a copy of pf_rg.ko patched to add the
 * untag set to the one RG had (fw/image/patches/pf-rg-untag.patch); odi
 * init bind-mounts it over the stock module before it loads pf_rg.ko
 * (not in safe mode, which loads the stock one). */
#define RG_STOCK "/lib/modules/pf_rg.ko"
#define RG_PATCHED "/lib/odi/pf_rg.ko"

/* Before pf_rg.ko is loaded: mount the patched copy unless it is, logging
 * it on o after pfx. 0, or -1 when that failed. */
int rg_sync(const struct hw *h, const char *pfx, FILE *o);
/* After "pf_rg: ": "untag-write patch loaded" or the stock state. */
void rg_state(const struct hw_ro *h, FILE *out);

#endif
