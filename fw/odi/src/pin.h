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
 *   - br0's port: eth0.2 kept in br0. Stock omci_app's PPTP Ethernet
 *     UNI handler (lib/omci/mib_EthUni.so, pptp_eth_uni_set_briIpInd)
 *     runs `brctl delif br0 eth0.2` when the OLT sets the UNI's
 *     "Bridged or IP ind" to 0 (bridged), and `addif` only for 1 (IP
 *     router). br0 then has no port: the stack still receives on
 *     eth0.2, but its replies go out of br0 into nothing. odi daemon
 *     adds it back within a pass (1 s).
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

struct cfg;
/* The PON's service VLAN odi must leave to pf_rg: vlan.vid under
 * vlan.mode pvid, else 0 (c may be NULL: 0). */
uint32_t pin_svc_vid(const struct cfg *c);
/* pin_svc_vid of the applied config (P_APPLIED); 0 when it cannot be
 * read (odi probe runs whatever the config). */
uint32_t pin_svc_applied(void);

/* The L2 pins for VLAN 4009 and pvid (0: 4009's alone). The PVID gets
 * none when it is svc (pin_svc_vid): in vlan.mode pvid pf_rg moves the
 * LAN port's untagged ingress into the PON's VLAN, which is pf_rg's to
 * build; odi never adds to it. Management still reaches br0 there: the
 * management trap and the ARP copy (RG ACLs) match on the LAN port
 * whatever the VLAN, and an SVL VLAN shares 4009's FID entry. Lines
 * start with pfx and go to o only for what was added or failed. Returns
 * how many entries were added, or -1 when br0's MAC is unknown or an add
 * failed; *what (if not NULL) says which VLANs it covered. */
int pin_l2(const struct hw *h, uint32_t pvid, uint32_t svc, const char *pfx, FILE *o, char *what,
	   size_t cap);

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

/* br0's one port. */
#define PIN_PORT "eth0.2"

/* 1 when eth0.2 is a port of br0 (/sys/class/net/br0/brif/eth0.2). */
int pin_port_present(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx);
/* One check of br0's port (odi daemon, every pass). When eth0.2 is not
 * a port of br0: br0's MAC goes back on eth0.2 if it differs (boot.c:
 * the bridge receives unicast only to its ports' MACs), eth0.2 is
 * added back with the bridge op, and it must then be promiscuous (the
 * kernel's br_add_if makes it so). 0 it was there, 1 added back (said
 * on o with the uptime, counted in the run directory), -1 the add
 * failed: *fails goes up and the line is printed at the 1st, 2nd,
 * 4th... failure in a row. */
int pin_port(const struct hw *h, const char *pfx, FILE *o, int *fails);
/* eth0.2's re-adds since boot. */
int pin_port_readds(void);
/* `odi probe`: br0's port ("pin br0 port eth0.2: ok (brport=yes
 * promisc=yes flags=0x1103, re-added 0 times)") and what omci_app last
 * wrote to RG's hybrid PPTP port mask with its delif (mib_EthUni: 1 <<
 * the PON port, plus 1 << each UNI port set to bridged). Not in
 * pin_status: the debug image's state dumps are compared second by
 * second, and its 1 s lines already carry br0's ports (debug.sh). */
void pin_port_status(const struct hw_ro *h, FILE *out);

/* `odi show status` and the bridge capture: one line per pin. */
void pin_status(const struct hw_ro *h, uint32_t svc, FILE *out);
/* `odi show status`: one line ("mgmt pins   br0 port eth0.2 ok, L2 4 of 4 ..."). */
void pin_summary(const struct hw_ro *h, uint32_t svc, FILE *out);

/* br0's MAC from sysfs: 0 and mac set, or -1. */
int pin_br0_mac(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		unsigned char mac[6]);

#endif
