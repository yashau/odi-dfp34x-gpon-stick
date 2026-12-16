/* Fuzz the image manifest reader (fw_manifest_read, fw.c): the manifest
 * travels with a firmware image (in its rootfs, or as the build's
 * sidecar), so it is outside input to `odi system firmware install` and
 * `odi version`. The first byte picks the sidecar form; the rest is the
 * file. Property: a manifest that is accepted has every field
 * NUL-terminated inside its buffer, with the lengths the reader checks. */
#include "fuzz.h"

#include "../src/fw.h"

static char path[300];

/* The signature is libFuzzer's. */
int LLVMFuzzerInitialize(int *argc, char ***argv) /* NOLINT(readability-non-const-parameter) */
{
	(void)argc;
	(void)argv;
	snprintf(path, sizeof(path), "%s/manifest", fuzz_tmpdir("odi-fuzz-manifest"));
	return 0;
}

static size_t bounded_len(const char *s, size_t cap)
{
	const char *z = memchr(s, 0, cap);

	FUZZ_ASSERT(z != NULL);
	return (size_t)(z - s);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct manifest m;
	char err[200];
	FILE *f;
	int sidecar;

	if (size < 1)
		return 0;
	sidecar = data[0] & 1;
	f = fopen(path, "wb");
	FUZZ_ASSERT(f != NULL);
	if (size > 1)
		FUZZ_ASSERT(fwrite(data + 1, 1, size - 1, f) == size - 1);
	FUZZ_ASSERT(fclose(f) == 0);

	err[0] = 0;
	if (fw_manifest_read(path, sidecar, &m, err, sizeof(err)) == 0) {
		size_t n = bounded_len(m.device, sizeof(m.device));

		FUZZ_ASSERT(n >= 1);
		n = bounded_len(m.version, sizeof(m.version));
		FUZZ_ASSERT(n >= 1 && n <= 64);
		FUZZ_ASSERT(bounded_len(m.commit, sizeof(m.commit)) == 40);
		FUZZ_ASSERT(bounded_len(m.payload, sizeof(m.payload)) == 64);
		FUZZ_ASSERT(bounded_len(m.md5, sizeof(m.md5)) == (sidecar ? 32 : 0));
		FUZZ_ASSERT(m.build_time >= 0);
	} else {
		FUZZ_ASSERT(err[0] != 0); /* every refusal says why */
		bounded_len(err, sizeof(err));
	}
	return 0;
}
