/* The management pins (docs/custom-firmware.md, "Management pins"): what
 * the 2C3's pf_rtk.ko does so that OMCI's bridge-mode VLAN rewrite can
 * never hide the stick from the host, done from userland on the 2IY3.
 *
 *   - a static L2 entry for br0's MAC on the CPU port, in VLAN 4009 (the
 *     RG LAN interface's) and in the VLAN the LAN port's untagged
 *     ingress uses now (its PVID), each both by VLAN (IVL) and by that
 *     VLAN's FID (SVL): unicast to the stick is then an L2 hit to the
 *     CPU, never unknown unicast that a 0-rate storm meter drops;
 *   - the ARP copy: an RG ACL that sends ARP from the LAN port to the
 *     protocol stack. The 2C3 copies it with a raw switch ACL
 *     (omci_copyArpToCpu); the 2IY3 refuses raw ACL adds while RG runs
 *     (rtdrv.h), and RG has no copy action, so this is a trap.
 *
 * odi init adds them; odi daemon reads the LAN port's PVID every 2 s
 * and pins its VLAN as soon as it changes, and checks every pin every
 * 10 s, adding back what is gone. The L2 pins failing fail odi init;
 * the ARP copy failing is a warning, counted (show status) and retried
 * by the daemon. The RTDRV calls are not verified (rtdrv.c). The debug
 * build turns the L2 pins off with <config dir>/odi-debug/no-l2pin and
 * the ARP copy with odi-debug/no-arp-copy. */
#ifndef ODI_PIN_H
#define ODI_PIN_H

#include <stdint.h>
#include <stdio.h>

#include "hw.h"

#define PIN_LAN_VLAN 4009  /* the RG LAN interface's VLAN (boot.c) */
#define PIN_RG_WALK 1024   /* RG ACL entries a check looks through */
#define PIN_ARP_WEIGHT 500 /* the management trap's (boot.c), above the 400 rules */

/* 0: the debug build's no-l2pin file is there; 1 otherwise. */
int pin_enabled(void);
/* Why the ARP copy is off: the debug build's no-arp-copy or skip-rg
 * file; NULL (always, in a normal build) when it is on. */
const char *pin_arp_off(void);

/* The LAN port's PVID (rtk_vlan_portPvid_get): 0 and *pvid, or the
 * error. */
int pin_lan_pvid(const struct rtio *rt, uint32_t *pvid);

/* The L2 pins for VLAN 4009 and pvid (0: 4009's alone). Lines start
 * with pfx and go to o only for what was added or failed. Returns how
 * many entries were added, or -1 when br0's MAC is unknown or an add
 * failed; *what (if not NULL) says which VLANs it covered. */
int pin_l2(const struct hw *h, uint32_t pvid, const char *pfx, FILE *o, char *what, size_t cap);

/* RG's ACL table, walked with rtk_rg_aclFilterAndQos_find from index 0
 * (it answers the rule at the index asked or the next one, an error
 * past the last): the index of the first rule with want's filter bits
 * (fields_lo, at least), port mask and action, and its ethertype and
 * DMAC when want filters on them; -1 none. */
int32_t pin_rg_find(const struct rtio *rt, const struct rt_rg_acl *want);

/* The ARP copy rule: ingress port mask the LAN port, ethertype 0x0806,
 * weight PIN_ARP_WEIGHT, action 4 (trap to the protocol stack). */
void pin_arp_rule(struct rt_rg_acl *a);
/* The ARP copy: 0 it is there, 1 added (again), -1 the add failed (the
 * line goes to o unless o is NULL, and the run directory's count of
 * failed adds goes up). force: add without looking (odi init: RG's
 * table is new). */
int pin_arp(const struct hw *h, int force, const char *pfx, FILE *o);
/* The ARP copy adds that failed since boot. */
int pin_arp_fails(void);

/* `odi show status` and the bridge capture: one line per pin. */
void pin_status(const struct hw_ro *h, FILE *out);
/* `odi show status`: one line ("mgmt pins  L2 4 of 4 ..."). */
void pin_summary(const struct hw_ro *h, FILE *out);

/* br0's MAC from sysfs: 0 and mac set, or -1. */
int pin_br0_mac(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		unsigned char mac[6]);

#endif
