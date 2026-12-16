/* Fuzz the stock settings import (import.c) with the input as a stock
 * lastgood*.xml: its line reader, entity decoding and the mapping into
 * config keys, then the flash shim's answers built from the result
 * (flash.c, what omci_app reads). The files come off the stick's flash,
 * written by the vendor's firmware: untrusted. Property: whatever the
 * import sets passes the config's own checks. */
#include "fuzz.h"

#include "../src/cfg.h"
#include "../src/flash.h"
#include "../src/import.h"
#include "../src/omci.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static struct xmlvals x;
	static struct cfg c, c2;
	static char text[CFG_FILE_MAX + 1];
	/* xml_read_file()'s line buffer */
	char line[512], err[160], out[256];
	struct xmlscan st;
	struct omci_vers v;
	const char *env_ver[2] = { "V1", "V2" };
	size_t o = 0;
	int k;

	memset(&x, 0, sizeof(x));
	memset(&st, 0, sizeof(st));
	while (o < size) {
		size_t n = 0;

		while (o < size && n < sizeof(line) - 1) {
			line[n++] = (char)data[o++];
			if (line[n - 1] == '\n')
				break;
		}
		line[n] = 0;
		/* As with fgets(), a NUL ends the string xml_line() sees. */
		if (xml_line(&st, line, &x, err, sizeof(err)))
			break;
	}
	for (k = 0; k < X_NVALS; k++)
		if (x.found[k])
			FUZZ_ASSERT(memchr(x.v[k], 0, sizeof(x.v[k])));

	cfg_init(&c);
	import_map(&x, &c, fuzz_devnull());
	cfg_validate(&c, err, sizeof(err));
	{
		/* The imported config saves and loads back. */
		size_t n = cfg_write(&c, text, sizeof(text));

		FUZZ_ASSERT(n != (size_t)-1);
		if (cfg_load_text(&c2, text, n, "imported.toml", NULL, err, sizeof(err))) {
			fprintf(stderr, "imported config does not load: %s\n%.*s\n", err, (int)n,
				text);
			FUZZ_FAIL("import_map output loads");
		}
	}
	omci_versions(&c, env_ver, "V0", &v);
	for (k = 0; flash_keys[k]; k++)
		flash_get(flash_keys[k], &c, &v, &x, out, sizeof(out));
	return 0;
}
