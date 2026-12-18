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

#endif
