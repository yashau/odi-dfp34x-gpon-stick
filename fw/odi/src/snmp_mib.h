/* The MIB odi's SNMP agent serves: a static table sorted by OID (the
 * discovery scalars of the SNMPv2-MIB system group, then ODI-MIB,
 * fw/odi/mib/ODI-MIB.txt), answered from the daemon's status snapshot.
 * snmp_answer() is a pure function from request bytes to response
 * bytes, like the codec, so it can be fuzzed as a whole. */
#ifndef ODI_SNMP_MIB_H
#define ODI_SNMP_MIB_H

#include <stddef.h>
#include <stdint.h>

#include "events.h"
#include "snmp_ber.h"

/* The enterprise arc: 1187710599 is an unregistered private number, not
 * an IANA Private Enterprise Number: a random value far above the assigned
 * range, below 2^31 because net-snmp's MIB parser misreads larger
 * sub-identifiers. Change it here and in ODI-MIB.txt together. */
#define ODI_PEN 1187710599u

/* GetBulk max-repetitions is capped at this. */
#define SNMP_BULK_MAX 64

struct mib_ctx {
	const char *community;
	const struct odi_stat *st;
	uint32_t ticks;          /* sysUpTime */
	const char *descr, *name, *location, *contact;
	const char *odi_version, *fw_version, *gpon_sn;
	int olt_mode;
	/* PON port octets (0 in, 1 out), read when asked; 0 or rc. */
	int (*octets)(void *ctx, int dir, uint64_t *v);
	void *octx;
};

/* Answer one request datagram into out. Returns the response length,
 * or 0 to send nothing (malformed, wrong version or community, not a
 * request). */
size_t snmp_answer(const uint8_t *in, size_t len, uint8_t *out, size_t cap, const struct mib_ctx *c);

/* Encode an SNMPv2-Trap for event ev (sysUpTime.0, snmpTrapOID.0, then
 * the notification's objects). Returns the length, or 0. */
size_t snmp_trap(uint8_t *out, size_t cap, const struct mib_ctx *c, const struct ev *ev,
		 int32_t reqid);

#ifdef ODI_FAKE_HW
/* For tests (not in the stick's binary): the number of table entries and
 * the OID of entry i. */
int mib_size(void);
void mib_oid(int i, struct snmp_oid *o);
#endif

#endif
