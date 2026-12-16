/* Boot-loop safe mode; see safe.h. */
#include "safe.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"

static int write_count(int n)
{
	char b[16];

	snprintf(b, sizeof(b), "%d\n", n);
	return atomic_write(odi_path(P_BOOTS), b, strlen(b)) < 0 ? -1 : 0;
}

int safe_threshold(void)
{
	static struct cfg c;
	char e[256];
	long long v;

	/* only this key matters here; a file that does not load counts as unset */
	if (cfg_load_file(&c, odi_path(P_STARTUP), NULL, e, sizeof(e)) < 0)
		return SAFE_AFTER;
	v = cfg_int(&c, K("system.safe_mode.boots"));
	return v < 0 || v > 20 ? SAFE_AFTER : (int)v;
}

int safe_boots(void)
{
	char b[16];
	FILE *f = fopen(odi_path(P_BOOTS), "r");
	int n = 0;

	if (!f)
		return 0;
	if (fgets(b, sizeof(b), f))
		n = (int)str_num(b, 0, 999);
	fclose(f);
	return n < 0 ? 0 : n > 999 ? 999 : n;
}

int safe_boot(FILE *o, char *why, size_t cap)
{
	int n = safe_boots(), t;

	/* counted before anything else can hang this boot */
	if (write_count(n + 1 > 999 ? 999 : n + 1))
		fprintf(o, "odi init:   %s: %s; the boot-loop count is not kept\n",
			odi_path(P_BOOTS), strerror(errno));
	t = safe_threshold();
	if (!t || n < t)
		return 0;
	snprintf(why, cap, "%d boots in a row were not healthy (odi daemon up %d s with SSH)", n,
		 SAFE_HEALTHY_S);
	return 1;
}

int safe_active(char *why, size_t cap)
{
	FILE *f = fopen(odi_path(P_SAFE), "r");

	if (!f)
		return 0;
	if (why && cap) {
		why[0] = 0;
		if (fgets(why, (int)cap, f))
			why[strcspn(why, "\n")] = 0;
	}
	fclose(f);
	return 1;
}

int safe_mark(const char *why)
{
	char b[160];

	snprintf(b, sizeof(b), "%s\n", why);
	return atomic_write(odi_path(P_SAFE), b, strlen(b)) < 0 ? -1 : 0;
}

void safe_config(struct cfg *c, const struct cfg *startup, FILE *o)
{
	char e[256];
	int k, n = 0;

	cfg_init(c);
	if (!startup)
		return;
	for (k = 0; k < reg_nkeys; k++) {
		if (strncmp(reg_keys[k].path, "log.", 4) && strncmp(reg_keys[k].path, "snmp.", 5))
			continue;
		if (cfg_copy_key(c, startup, k, e, sizeof(e)))
			break;
		n += cfg_is_set(startup, k);
	}
	if (k < reg_nkeys || cfg_validate(c, e, sizeof(e))) {
		fprintf(o, "odi init:   [log] and [snmp] from odi.toml not usable (%s): defaults\n",
			e);
		cfg_init(c);
	} else if (n) {
		fprintf(o, "odi init:   [log] and [snmp] taken from odi.toml (%d setting%s)\n", n,
			n == 1 ? "" : "s");
	}
}

int safe_healthy(void)
{
	if (safe_active(NULL, 0) || safe_boots() == 0)
		return 0;
	return write_count(0) ? -1 : 1;
}

int safe_off(void)
{
	return write_count(0);
}
