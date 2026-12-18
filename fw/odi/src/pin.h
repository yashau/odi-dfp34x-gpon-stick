/* The management pins (docs/custom-firmware.md, "Management pins"): what
 * the 2C3's pf_rtk.ko does so that OMCI's bridge-mode VLAN rewrite can
 * never hide the stick from the host, done from userland on the 2IY3.
 *
 *   - a static L2 entry for br0's MAC on the CPU port, in VLAN 4009 (the
 *     RG LAN interface's) and in the VLAN the LAN port's untagged
 *     ingress uses now (its PVID), each both by VLAN (IVL) and by that
 *     VLAN's FID (SVL): unicast to the stick is then an L2 hit to the
 *     CPU, never unknown unicast that a 0-rate storm meter drops;
 *   - a switch ACL that copies ARP from the LAN port to the CPU (copy:
 *     the frame is still forwarded as before), at the highest free
 *     index, as the 2C3's omci_copyArpToCpu.
 *
 * odi init adds them; odi daemon reads the LAN port's PVID every 2 s
 * and pins its VLAN as soon as it changes, and checks every pin every
 * 10 s, adding back what is gone. The RTDRV calls are not verified
 * (rtdrv.c). The debug build turns them off with
 * <config dir>/odi-debug/no-l2pin. */
#ifndef ODI_PIN_H
#define ODI_PIN_H

#include <stdint.h>
#include <stdio.h>

#include "hw.h"

#define PIN_LAN_VLAN 4009 /* the RG LAN interface's VLAN (boot.c) */

/* 0: the debug build's no-l2pin file is there; 1 otherwise. */
int pin_enabled(void);

/* The LAN port's PVID (rtk_vlan_portPvid_get): 0 and *pvid, or the
 * error. */
int pin_lan_pvid(const struct rtio *rt, uint32_t *pvid);

/* The L2 pins for VLAN 4009 and pvid (0: 4009's alone). Lines start
 * with pfx and go to o only for what was added or failed. Returns how
 * many entries were added, or -1 when br0's MAC is unknown or an add
 * failed; *what (if not NULL) says which VLANs it covered. */
int pin_l2(const struct hw *h, uint32_t pvid, const char *pfx, FILE *o, char *what, size_t cap);

/* The ARP copy ACL: 0 it is there, 1 added (again), -1 not added. */
int pin_arp(const struct hw *h, const char *pfx, FILE *o);

/* `odi show status` and the bridge capture: one line per pin. */
void pin_status(const struct hw_ro *h, FILE *out);
/* `odi show status`: one line ("mgmt pins  L2 4 of 4 ..."). */
void pin_summary(const struct hw_ro *h, FILE *out);

/* A switch ACL entry: the lowest (low = 1) or highest free index below
 * RT_ACL_MAX, or -1 when none is free or the reads fail. */
int pin_acl_free(const struct rtio *rt, int low);
/* Add the entry with its one field (RT_ACL_FIELD_ADD, then
 * RT_ACL_ENTRY_ADD, as librtk does): 0 or the error. */
int pin_acl_add(const struct rtio_rw *rt, const struct rt_acl_entry *a);

/* br0's MAC from sysfs: 0 and mac set, or -1. */
int pin_br0_mac(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		unsigned char mac[6]);

#endif
