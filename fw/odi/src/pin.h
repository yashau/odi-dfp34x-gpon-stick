/* br0's port (docs/custom-firmware.md, "br0's port"): eth0.2 kept in
 * br0. Stock omci_app's PPTP Ethernet UNI handler
 * (lib/omci/mib_EthUni.so, pptp_eth_uni_set_briIpInd) runs `brctl delif
 * br0 eth0.2` when the OLT sets the UNI's "Bridged or IP ind" to 0
 * (bridged), and `addif` only for 1 (IP router). br0 then has no port:
 * the stack still receives on eth0.2, but its replies go out of br0
 * into nothing. odi daemon adds it back within a pass (1 s).
 *
 * odi adds nothing to the switch's L2 table and no ARP rule to RG for
 * management: RG already keeps br0's MAC as a static SVL entry in the
 * one FID all of its VLANs share, and hands ARP for a LAN interface
 * address to the protocol stack itself (custom-firmware.md, "What RG
 * does for management"). An RG ACL that trapped every ARP from the LAN
 * port would keep the router's ARP from the PON.
 *
 * Also here: the walk of RG's ACL table the management trap's check
 * uses (boot.c). */
#ifndef ODI_PIN_H
#define ODI_PIN_H

#include <stdint.h>
#include <stdio.h>

#include "hw.h"

#define PIN_LAN_VLAN 4009 /* the RG LAN interface's VLAN (boot.c) */
#define PIN_RG_WALK 1024  /* RG ACL entries a check looks through */

/* RG's ACL table, walked with rtk_rg_aclFilterAndQos_find from index 0
 * (it answers the rule at the index asked or the next one, an error
 * past the last): the index of the first rule with want's filter bits
 * (fields_lo, at least), port mask and action, and its ethertype and
 * DMAC when want filters on them; -1 none. */
int32_t pin_rg_find(const struct rtio *rt, const struct rt_rg_acl *want);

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
 * the PON port, plus 1 << each UNI port set to bridged). The debug
 * image's state dumps leave it out: they are compared second by second,
 * and its 1 s lines already carry br0's ports (debug.sh). */
void pin_port_status(const struct hw_ro *h, FILE *out);

/* `odi show status`: one line ("br0 port    eth0.2 ok"). */
void pin_summary(const struct hw_ro *h, FILE *out);

/* br0's MAC from sysfs: 0 and mac set, or -1. */
int pin_br0_mac(long (*read_file)(void *, const char *, char *, unsigned long), void *ctx,
		unsigned char mac[6]);

#endif
