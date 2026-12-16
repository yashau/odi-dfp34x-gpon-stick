/* The `flash` shim; see flash.h. */
#include "flash.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ctl.h"
#include "hw.h"
#include "show.h"
#include "util.h"

/* The 13 keys omci_app reads (MAC_KEY .. OMCI_SW_VER2), then the three
 * the hsq plugin adds. */
const char *const flash_keys[] = { "MAC_KEY",
				   "ELAN_MAC_ADDR",
				   "PORT_REMAPPING",
				   "OMCI_WAN_QOS_QUEUE_NUM",
				   "OMCI_FAKE_OK",
				   "HW_HWVER",
				   "PON_VENDOR_ID",
				   "OMCI_TM_OPT",
				   "OMCC_VER",
				   "GPON_ONU_MODEL",
				   "OMCI_VENDOR_PRODUCT_CODE",
				   "OMCI_SW_VER1",
				   "OMCI_SW_VER2",
				   "GPON_SN",
				   "HW_SERIAL_NO",
				   "HW_CWMP_MANUFACTURER",
				   NULL };

/* omci_app's built-in ELAN MAC, the Realtek SDK placeholder (also the
 * configd default). mac_check() accepts it without a MAC_KEY, so it is
 * the answer for identity.mac = "auto" when no stock setting exists. */
#define SDK_MAC "00e04c867001"

/* The stock MAC is used only with its key: a MAC that is not the SDK's
 * without a matching MAC_KEY makes omci_app exit ("mac_check fail"). */
static int xml_pair(const struct xmlvals *x)
{
	return x && x->found[X_MAC] && x->found[X_MAC_KEY] && x->v[X_MAC_KEY][0];
}

static int put(char *out, size_t cap, const char *key, const char *val)
{
	return snprintf(out, cap, "%s=%s", key, val) < (int)cap ? 0 : -1;
}

static int puti(char *out, size_t cap, const char *key, long long v)
{
	char n[24];

	snprintf(n, sizeof(n), "%lld", v);
	return put(out, cap, key, n);
}

int flash_get(const char *key, const struct cfg *c, const struct omci_vers *v,
	      const struct xmlvals *x, char *out, size_t cap)
{
	const char *s;

	if (!strcmp(key, "GPON_SN")) {
		s = cfg_str(c, K("identity.gpon_sn"));
		return *s ? put(out, cap, key, s) : -1;
	}
	if (!strcmp(key, "PON_VENDOR_ID")) {
		char vid[5];

		s = cfg_str(c, K("identity.vendor_id"));
		if (!*s) {
			snprintf(vid, sizeof(vid), "%s", cfg_str(c, K("identity.gpon_sn")));
			s = vid;
		}
		return strlen(s) == 4 ? put(out, cap, key, s) : -1;
	}
	if (!strcmp(key, "HW_SERIAL_NO"))
		return put(out, cap, key, cfg_str(c, K("identity.hw_serial")));
	if (!strcmp(key, "GPON_ONU_MODEL"))
		return put(out, cap, key, cfg_str(c, K("identity.onu_model")));
	if (!strcmp(key, "HW_HWVER"))
		return put(out, cap, key, cfg_str(c, K("identity.hw_version")));
	if (!strcmp(key, "OMCI_VENDOR_PRODUCT_CODE"))
		return puti(out, cap, key, cfg_int(c, K("identity.vendor_product_code")));
	if (!strcmp(key, "OMCI_TM_OPT"))
		return puti(out, cap, key, cfg_int(c, K("omci.tm_option")));
	if (!strcmp(key, "OMCC_VER"))
		return puti(out, cap, key, v->omcc);
	if (!strcmp(key, "OMCI_SW_VER1") || !strcmp(key, "OMCI_SW_VER2")) {
		s = v->sw[!strcmp(key, "OMCI_SW_VER2")];
		return *s ? put(out, cap, key, s) : -1;
	}
	if (!strcmp(key, "ELAN_MAC_ADDR")) {
		char hex[13];
		size_t k;

		s = cfg_str(c, K("identity.mac"));
		if (!strcmp(s, "auto"))
			return put(out, cap, key, xml_pair(x) ? x->v[X_MAC] : SDK_MAC);
		for (k = 0; k < 6; k++) {
			hex[k * 2] = s[k * 3];
			hex[k * 2 + 1] = s[k * 3 + 1];
		}
		hex[12] = 0;
		return put(out, cap, key, hex);
	}
	if (!strcmp(key, "MAC_KEY")) {
		s = cfg_str(c, K("identity.mac_key"));
		if (!strcmp(s, "auto"))
			s = xml_pair(x) ? x->v[X_MAC_KEY] : "";
		return put(out, cap, key, s);
	}
	if (!strcmp(key, "PORT_REMAPPING"))
		return put(out, cap, key, cfg_str(c, K("omci.port_remapping")));
	if (!strcmp(key, "OMCI_WAN_QOS_QUEUE_NUM"))
		return puti(out, cap, key, cfg_int(c, K("omci.wan_qos_queues")));
	if (!strcmp(key, "OMCI_FAKE_OK"))
		return puti(out, cap, key, cfg_int(c, K("omci.fake_ok")));
	if (!strcmp(key, "HW_CWMP_MANUFACTURER"))
		return put(out, cap, key, cfg_str(c, K("identity.manufacturer")));
	return -1;
}

static void kmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void kmsg(const char *fmt, ...)
{
	FILE *f = fopen("/dev/kmsg", "w");
	va_list ap;

	if (f) {
		fputs("odi: ", f);
		va_start(ap, fmt);
		vfprintf(f, fmt, ap);
		va_end(ap);
		fputc('\n', f);
		fclose(f);
	}
}

static int valid_key(const char *k)
{
	if (!*k || strlen(k) > 40)
		return 0;
	for (; *k; k++)
		if (!(isupper((unsigned char)*k) || isdigit((unsigned char)*k) || *k == '_'))
			return 0;
	return 1;
}

/* A value omci_app set earlier in this boot (the last one wins). */
static int override(const char *key, char *out, size_t cap)
{
	FILE *f = fopen(odi_path(P_FLASHSET), "r");
	size_t kl = strlen(key);
	char buf[256];
	int found = 0;

	if (!f)
		return 0;
	while (fgets(buf, sizeof(buf), f)) {
		buf[strcspn(buf, "\n")] = 0;
		if (!strncmp(buf, key, kl) && buf[kl] == '=') {
			snprintf(out, cap, "%s", buf + kl + 1);
			found = 1;
		}
	}
	fclose(f);
	return found;
}

struct answers {
	int loaded;
	struct omci_vers v;
	struct xmlvals x;
};

static void prepare(struct answers *a)
{
	static struct envpair ep;
	struct hw_ro ro = hw_readonly(odi_hw());
	const char *env[2] = { NULL, NULL };
	char ver[32], e[160];
	const char *etc = NULL;
	long n;

	if (a->loaded)
		return;
	a->loaded = 1;
	if (load_applied(&ca) < 0)
		cfg_init(&ca); /* a broken file: answer the defaults */
	if (env_load(&ro, &ep) == 0 && ep.pick >= 0) {
		env[0] = env_get(&ep.e[ep.pick], "sw_version0");
		env[1] = env_get(&ep.e[ep.pick], "sw_version1");
	}
	if ((n = ro.read_file(ro.ctx, "/etc/version", ver, sizeof(ver) - 1)) > 0) {
		ver[n] = 0;
		ver[strcspn(ver, " \r\n")] = 0;
		etc = ver;
	}
	omci_versions(&ca, env, etc, &a->v);
	memset(&a->x, 0, sizeof(a->x));
	if (xml_read_file(odi_path(P_XML_HS), &a->x, e, sizeof(e)) < 0)
		memset(&a->x, 0, sizeof(a->x));
}

static void answer(struct answers *a, const char *key)
{
	char line[192], ov[192];

	if (override(key, ov, sizeof(ov))) {
		printf("%s=%s\n", key, ov);
		return;
	}
	prepare(a);
	if (flash_get(key, &ca, &a->v, &a->x, line, sizeof(line)) == 0)
		printf("%s\n", line);
	else
		printf("[ERR] entry(%s) get failed\n", key);
}

static int flash_set(int argc, char **argv)
{
	char val[160], line[256];
	size_t o = 0;
	int i;
	FILE *f;

	if (argc < 4 || !valid_key(argv[2])) {
		fprintf(stderr, "usage: flash set MIB-NAME MIB-VALUE\n");
		return 1;
	}
	/* Several values: the vendor script joins them with commas. */
	for (i = 3; i < argc; i++) {
		int n = snprintf(val + o, sizeof(val) - o, "%s%s", i > 3 ? "," : "", argv[i]);

		if (n < 0 || (size_t)n >= sizeof(val) - o) {
			fprintf(stderr, "flash: value too long\n");
			return 1;
		}
		o += (size_t)n;
	}
	if (strchr(val, '\n')) {
		fprintf(stderr, "flash: bad value\n");
		return 1;
	}
	if (ensure_dir(odi_path(P_RUNDIR)) || !(f = fopen(odi_path(P_FLASHSET), "a"))) {
		fprintf(stderr, "flash: %s: %s\n", odi_path(P_FLASHSET), strerror(errno));
		return 1;
	}
	snprintf(line, sizeof(line), "%s=%s", argv[2], val);
	fprintf(f, "%s\n", line);
	fclose(f);
	kmsg("flash set %s (RAM only, not saved)", line);
	printf("%s\n", line);
	return 0;
}

int flash_main(int argc, char **argv)
{
	struct answers a;
	int k;

	a.loaded = 0;
	if (argc >= 3 && (!strcmp(argv[1], "get") || !strcmp(argv[1], "gethw"))) {
		answer(&a, argv[2]);
		return 0;
	}
	if (argc >= 2 && (!strcmp(argv[1], "set") || !strcmp(argv[1], "sethw")))
		return flash_set(argc, argv);
	if (argc >= 2 && !strcmp(argv[1], "default")) {
		kmsg("refused flash default %s", argc > 2 ? argv[2] : "");
		fprintf(stderr, "flash: default is refused: odi.toml is the only settings store\n");
		return 1;
	}
	if (argc >= 2 && !strcmp(argv[1], "all")) {
		for (k = 0; flash_keys[k]; k++)
			answer(&a, flash_keys[k]);
		return 0;
	}
	fprintf(stderr, "usage: flash get|set|all (odi's flash shim)\n");
	return 1;
}
