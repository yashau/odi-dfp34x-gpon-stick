#ifndef ODI_FAKE_HW_H
#define ODI_FAKE_HW_H

#include <stddef.h>

#include "../src/hw.h"

#define FAKE_MAXSETS 64
#define FAKE_MAXLOG 64
#define FAKE_MAXSTATE 128
#define FAKE_RG_INTF 8 /* RG LAN interface indices the fake hands out */
/* switch ACL entries; 0..3 and 94..95 hold RG's rules. On a 2IY3 odi's
 * highest-free walk picked 93: 96 entries with the top two in use is
 * an inference from that, not read from a stick */
#define FAKE_ACLS 96

struct fake {
	struct {
		int call;
		uint8_t buf[RT_BUF_MAX];
	} sets[FAKE_MAXSETS];
	int nsets, ngets;
	char log[FAKE_MAXLOG][512];
	int nlog;
	int nwrites;    /* every logged call, past the log's end too */
	int restarts, reboots;
	int omci_down;
	int set_rc;
	uint32_t meters;
	uint32_t learn_max; /* devinfo learning maximum; 0 = 2048 */
	int nosync, storm_off;
	int steps, slews;
	long long clock_off;
	int pon;        /* ONU state served; 0 = 5 (or $FAKE_PON) */
	int port_down;  /* port 0 admin-disabled */
	/* RG's LAN interfaces (fake_hw.c's rgif_*) */
	struct {
		int valid;
		uint8_t conf[RT_RG_LAN_CONF];
	} rgif[FAKE_RG_INTF];
	unsigned rg_calls[RT_NCALLS]; /* calls of each RG wrapper ($FAKE_RG_FAIL=<call>@<n>) */
	int rg_acl;     /* RG ACLs added; the next one's index is rg_acl + 2 */
	int rg_dead[FAKE_MAXSETS]; /* that set's RG ACL was deleted (rtk_rg_aclFilterAndQos_del) */
	int acl_gone; /* 1: the trap at RG ACL index 0 is gone; 2: every ACL ($FAKE_RG_ACL_GONE);
		       * 3: every find answers a QoS rule at index INT32_MAX */
	int find_last; /* RG storm and interface finds answer index INT32_MAX */
	int wan_intf; /* the interface find has a WAN interface at index 1 */
	uint32_t meter_rate; /* every shared meter's rate; 0 = 1000 (or $FAKE_METER_RATE) */
	int meter_bits; /* every shared meter reads bit mode (0), not packets (1) */
	int storm_idx; /* every port/type's meter index; 0 = 13 (or $FAKE_STORM_IDX) */
	/* the switch state the debug build's ladder (src/ladder.c) changes,
	 * served back by the gets once a set came (the *_set flags);
	 * fake_hw.c's frame_recv answers by it with $FAKE_MGMT */
	int pvid_set[4];
	uint32_t pvid[4];
	int vlan_off;
	int v4009_set;
	uint32_t v4009_member, v4009_untag;
	int storm_set[4][4];
	uint32_t storm[4][4];
	int rgm_set[32];
	uint32_t rgm[32];
	int pon_reads; /* PON state reads, for $FAKE_PON_AFTER */
	int pon_now; /* the last PON state served */
	int acl_adds; /* RG ACL adds, for $FAKE_ACL_ADD_FAILS */
	int trap_readded; /* an RG ACL add with the trap's fields worked */
	int drains5; /* frame reads-until-empty since O5, for $FAKE_MGMT_GRACE */
	/* the last value written to each hardware target (fake_hw.c) */
	struct {
		char key[48];
		uint32_t val;
	} state[FAKE_MAXSTATE];
	int nstate;
	/* the switch's L2 entries odi added (rtk_l2_addr_add) and its ACL
	 * entries (rtk_acl_igrRuleEntry_add/_del): pin.c, the debug
	 * build's ladder */
	struct {
		uint8_t mac[6];
		uint32_t vid, fid, port, flags;
	} l2[16];
	int nl2;
	struct {
		int valid;
		uint8_t entry[256];
		uint8_t field[40]; /* the entry add's one field (@0x130) */
	} hwacl[FAKE_ACLS];
	/* pf_rg.ko was loaded (the 2IY3's RG; $ODI_RUN_DIR/fake-pf_rg for
	 * later processes): a raw switch ACL entry add then answers
	 * RT_ERR_FAILED, which the socket turns into EPERM */
	int pf_rg;
};

extern struct fake fake;

struct hw *fake_hw(void);
void fake_reset(void);
void fake_state_set(const char *key, const void *val, size_t len);
/* 1, with the target in key, if a target both know holds different values */
int fake_state_diff(const struct fake *a, const struct fake *b, char *key, size_t cap);

#endif
