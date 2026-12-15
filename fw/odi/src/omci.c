/* omci_app argv builder. The order and forms follow stock runomci.sh:
 *
 *   omci_app -s <sn> -f <format> [<mask>] -m <dual mgmt> -d <level>
 *            -t bridge [-p <ploam>] [-l <loid>] [-w <loid pw>]
 *            -cb <n> -cr <n> -cmc <n> -cme <n>
 *            -iot_vt <0|1> -iot_vm <m> -iot_vid <v> -iot_pri <p>
 *            [-slot_veip <n>] -voice_vendor 0 -pon_mac_filter_mc <0|1>
 *
 * The device type is always bridge and TR-069 over OMCI is off in v1
 * (-m disable). */
#include "omci.h"

#include <stdio.h>
#include <string.h>

static int add(struct omci_argv *a, const char *s)
{
	size_t n = strlen(s) + 1;

	if (a->argc >= OMCI_ARGV_MAX || a->used + n > sizeof(a->buf))
		return -1;
	memcpy(a->buf + a->used, s, n);
	a->argv[a->argc++] = a->buf + a->used;
	a->argv[a->argc] = NULL;
	a->used += n;
	return 0;
}

static int addn(struct omci_argv *a, long long v)
{
	char num[24];

	snprintf(num, sizeof(num), "%lld", v);
	return add(a, num);
}

int omci_build_argv(const struct cfg *c, struct omci_argv *a, char *err, size_t cap)
{
	const char *sn = cfg_str(c, K("identity.gpon_sn"));
	const char *vmode = cfg_str(c, K("vlan.mode"));
	const char *s;
	int r = 0;

	a->argc = 0;
	a->used = 0;
	a->argv[0] = NULL;
	if (!*sn) {
		snprintf(err, cap, "identity.gpon_sn is not set; omci_app needs it");
		return -1;
	}
	r |= add(a, ODI_OMCI_APP);
	r |= add(a, "-s");
	r |= add(a, sn);
	r |= add(a, "-f");
	r |= add(a, cfg_str(c, K("omci.log")));
	if (*(s = cfg_str(c, K("omci.log_mask"))))
		r |= add(a, s);
	r |= add(a, "-m");
	r |= add(a, "disable");
	r |= add(a, "-d");
	r |= add(a, cfg_str(c, K("omci.debug")));
	r |= add(a, "-t");
	r |= add(a, "bridge");
	if (*(s = cfg_str(c, K("identity.ploam_password")))) {
		r |= add(a, "-p");
		r |= add(a, s);
	}
	if (*(s = cfg_str(c, K("identity.loid")))) {
		r |= add(a, "-l");
		r |= add(a, s);
	}
	if (*(s = cfg_str(c, K("identity.loid_password")))) {
		r |= add(a, "-w");
		r |= add(a, s);
	}
	r |= add(a, "-cb");
	r |= addn(a, cfg_int(c, K("omci.custom.bdp")));
	r |= add(a, "-cr");
	r |= addn(a, cfg_int(c, K("omci.custom.rdp")));
	r |= add(a, "-cmc");
	r |= addn(a, cfg_int(c, K("omci.custom.mcast")));
	r |= add(a, "-cme");
	r |= addn(a, cfg_int(c, K("omci.custom.me")));
	/* runomci.sh: VLAN_CFG_TYPE 0 -> -iot_vt 0 -iot_vm 255 (mode
	 * unset) -iot_vid 65535 -iot_pri 255; type 1 mode 1 (PVID) ->
	 * the VID and priority; type 1 other modes -> 65535/255. */
	r |= add(a, "-iot_vt");
	r |= add(a, strcmp(vmode, "auto") ? "1" : "0");
	r |= add(a, "-iot_vm");
	r |= add(a, !strcmp(vmode, "pvid") ? "1" : !strcmp(vmode, "transparent") ? "0" : "255");
	r |= add(a, "-iot_vid");
	if (!strcmp(vmode, "pvid"))
		r |= addn(a, cfg_int(c, K("vlan.vid")));
	else
		r |= add(a, "65535");
	r |= add(a, "-iot_pri");
	if (!strcmp(vmode, "pvid"))
		r |= addn(a, cfg_int(c, K("vlan.priority")));
	else
		r |= add(a, "255");
	if (cfg_int(c, K("omci.veip_slot"))) {
		r |= add(a, "-slot_veip");
		r |= addn(a, cfg_int(c, K("omci.veip_slot")));
	}
	r |= add(a, "-voice_vendor");
	r |= add(a, "0");
	r |= add(a, "-pon_mac_filter_mc");
	r |= add(a, cfg_int(c, K("omci.mac_filter_mc")) ? "1" : "0");
	if (r) {
		snprintf(err, cap, "omci_app command line too long");
		return -1;
	}
	return 0;
}
