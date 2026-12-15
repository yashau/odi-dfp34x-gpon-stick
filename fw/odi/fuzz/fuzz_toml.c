/* Fuzz the TOML reader (toml.c) and the config loader on top of it
 * (cfg.c: registry types, ranges, validators, unknown keys), with
 * odi.toml, pending.toml or applied.toml as the input. Properties:
 * every value the reader hands out is NUL-terminated within its length,
 * and a config that loads writes back to text that loads to the same
 * config (cfg_write() is what saves odi.toml). */
#include "fuzz.h"

#include "../src/cfg.h"
#include "../src/toml.h"

static int leaf(void *ud, const char *path, const struct tval *v, struct toml_err *err)
{
	size_t k, o = 0;

	(void)ud;
	(void)err;
	FUZZ_ASSERT(strlen(path) < TOML_PATH_MAX);
	switch (v->type) {
	case TV_STR:
		FUZZ_ASSERT(strlen(v->s) == v->len);
		break;
	case TV_LIST:
		for (k = 0; k < v->n; k++) {
			FUZZ_ASSERT(o < v->len);
			o += strlen(v->s + o) + 1;
		}
		FUZZ_ASSERT(o == v->len);
		break;
	case TV_INT:
	case TV_BOOL:
		break;
	default:
		FUZZ_FAIL("unknown value type");
	}
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static struct cfg c, c2;
	static char out[CFG_FILE_MAX + 1], out2[CFG_FILE_MAX + 1], scratch[TOML_SCRATCH],
		text[4096], v[1200];
	const char *t = (const char *)data;
	struct toml_err terr;
	struct tval tv;
	char err[256];
	int k;

	toml_parse(t, size, leaf, NULL, &terr);

	/* One value literal, as `odi set` and the registry defaults use. */
	if (toml_parse_value(fuzz_cstr(text, sizeof(text), data, size), &tv, scratch,
			     sizeof(scratch), &terr) == 0)
		leaf(NULL, "value", &tv, &terr);

	if (cfg_load_text(&c, t, size, "fuzz.toml", fuzz_devnull(), err, sizeof(err)))
		return 0;
	cfg_validate(&c, err, sizeof(err));
	for (k = 0; k < reg_nkeys; k++) {
		cfg_fmt(&c, k, 0, v, sizeof(v));
		cfg_fmt(&c, k, 1, v, sizeof(v));
	}
	for (k = 0; k < c.nunk; k++)
		cfg_fmt_unknown(&c, k, v, sizeof(v));

	/* What was loaded saves to text that loads back the same. */
	{
		size_t n = cfg_write(&c, out, sizeof(out)), n2;

		if (n == (size_t)-1)
			return 0;
		if (cfg_load_text(&c2, out, n, "written.toml", NULL, err, sizeof(err))) {
			fprintf(stderr, "written config does not load: %s\n%.*s\n", err, (int)n, out);
			FUZZ_FAIL("cfg_write output loads");
		}
		n2 = cfg_write(&c2, out2, sizeof(out2));
		FUZZ_ASSERT(n2 == n && !memcmp(out, out2, n));
		for (k = 0; k < reg_nkeys; k++)
			FUZZ_ASSERT(cfg_key_equal(&c, &c2, k));
		FUZZ_ASSERT(cfg_unknown_equal(&c, &c2));
	}
	return 0;
}
