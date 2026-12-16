/* One-time import of the stock settings (lastgood_hs.xml, lastgood.xml)
 * so a stick moving from the stock firmware keeps its identity, MAC and
 * MAC_KEY, VLAN, SerDes mode, PLOAM password and LOID.
 *
 * The files are what stock xmlconfig writes: one element per line,
 *   <Dir Name="HW_MIB_TABLE">
 *       <Value Name="GPON_SN" Value="..."/>
 *   </Dir>
 * Only values directly in MIB_TABLE and HW_MIB_TABLE are read (the chain
 * tables reuse names such as MTU). Values are XML-escaped; MACs are 12
 * hex digits. The files are read line by line: no file-sized buffer. */
#ifndef ODI_IMPORT_H
#define ODI_IMPORT_H

#include <stdio.h>

#include "cfg.h"

/* The stock names import and the flash shim care about. */
enum {
	X_GPON_SN,
	X_PLOAM,
	X_LOID,
	X_LOID_PW,
	X_LOID_OLD,
	X_LOID_PW_OLD,
	X_VENDOR_ID,
	X_HW_SERIAL,
	X_ONU_MODEL,
	X_HWVER,
	X_PRODUCT_CODE,
	X_MAC,
	X_MAC_KEY,
	X_OLT_MODE,
	X_SW_VER1,
	X_SW_VER2,
	X_OMCC_VER,
	X_TM_OPT,
	X_BDP,
	X_RDP,
	X_MCAST,
	X_ME,
	X_VEIP,
	X_LOGFILE,
	X_LOGMASK,
	X_DBGLVL,
	X_VLAN_TYPE,
	X_VLAN_MODE,
	X_VLAN_VID,
	X_VLAN_PRI,
	X_SDS_MODE,
	X_LAN_IP,
	X_LAN_MASK,
	X_NVALS
};

struct xmlvals {
	char v[X_NVALS][72];
	unsigned char found[X_NVALS];
};

extern const char *const xml_names[X_NVALS];

/* Feed one line; state is the Dir nesting. Returns 0, or -1 with err
 * set for a line that is not this format (e.g. an encrypted file). */
struct xmlscan {
	int depth, in_table;
	int lineno;
};
int xml_line(struct xmlscan *st, const char *line, struct xmlvals *out, char *err, size_t cap);

/* Read one stock file into out (values found later win). 0 read,
 * 1 missing, -1 error with err set ("<path>:<line>: ..."). */
int xml_read_file(const char *path, struct xmlvals *out, char *err, size_t cap);

/* Turn the stock values into config keys on c. Values that don't map
 * (an unknown SerDes mode, a VLAN manual mode odi doesn't have, a
 * non-contiguous netmask ...) are reported on warnf and left at the
 * default. Returns the number of keys set. */
int import_map(const struct xmlvals *x, struct cfg *c, FILE *warnf);

/* "001122aabbcc" -> "00:11:22:aa:bb:cc"; 0 or -1. */
int mac_from_hex12(const char *hex, char *out, size_t cap);

#endif
