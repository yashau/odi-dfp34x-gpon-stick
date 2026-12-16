/* main() for a fuzz harness built without libFuzzer: runs each file named
 * on the command line (or stdin, with none) through
 * LLVMFuzzerTestOneInput() once. `make test` replays the seed corpora
 * this way under GCC's ASan and UBSan, so every input in fuzz/corpus/ (the
 * reproducers of fixed bugs included) is a regression test even where
 * there is no clang. AFL++'s afl-gcc-fast can use it too, with @@. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fuzz.h"

/* Optional, as in libFuzzer: NULL where the harness has none. */
#pragma weak LLVMFuzzerInitialize

#define REPLAY_MAX (1024 * 1024)

static int replay(const char *path, FILE *f)
{
	static uint8_t buf[REPLAY_MAX];
	size_t n = fread(buf, 1, sizeof(buf), f);

	if (ferror(f)) {
		fprintf(stderr, "replay: %s: %s\n", path, strerror(errno));
		return 1;
	}
	if (!feof(f)) {
		fprintf(stderr, "replay: %s: larger than %d bytes\n", path, REPLAY_MAX);
		return 1;
	}
	LLVMFuzzerTestOneInput(buf, n);
	return 0;
}

int main(int argc, char **argv)
{
	int k, bad = 0;

	if (LLVMFuzzerInitialize)
		LLVMFuzzerInitialize(&argc, &argv);
	if (argc < 2)
		return replay("stdin", stdin);
	for (k = 1; k < argc; k++) {
		FILE *f = fopen(argv[k], "rb");

		if (!f) {
			fprintf(stderr, "replay: %s: %s\n", argv[k], strerror(errno));
			bad = 1;
			continue;
		}
		bad |= replay(argv[k], f);
		fclose(f);
	}
	return bad;
}
