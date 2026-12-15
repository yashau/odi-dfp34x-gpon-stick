/* Shared pieces of the fuzz harnesses (fuzz_*.c). Each harness is a
 * libFuzzer target: LLVMFuzzerTestOneInput() gets one input, must not
 * keep state between inputs, and treats every crash, sanitizer report or
 * abort() as a bug in odi. The same files build with AFL++ (afl-clang-fast
 * -fsanitize=fuzzer) and, through replay.c, with any compiler. */
#ifndef ODI_FUZZ_H
#define ODI_FUZZ_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ftw.h>
#include <sys/stat.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
/* Optional: a harness that needs set-up defines it. */
int LLVMFuzzerInitialize(int *argc, char ***argv);

/* A property of odi the input broke: report it and abort(), which the
 * fuzzer records as a crash. */
#define FUZZ_ASSERT(cond)                                                                 \
	do {                                                                              \
		if (!(cond)) {                                                            \
			fprintf(stderr, "%s:%d: fuzz property failed: %s\n", __FILE__,    \
				__LINE__, #cond);                                         \
			abort();                                                          \
		}                                                                         \
	} while (0)

#define FUZZ_FAIL(what)                                                                   \
	do {                                                                              \
		fprintf(stderr, "%s:%d: fuzz property failed: %s\n", __FILE__, __LINE__,      \
			what);                                                            \
		abort();                                                                  \
	} while (0)

/* The input as a NUL-terminated string in buf (cut at cap - 1 bytes). */
static inline const char *fuzz_cstr(char *buf, size_t cap, const uint8_t *data, size_t size)
{
	size_t n = size < cap - 1 ? size : cap - 1;

	if (n)
		memcpy(buf, data, n);
	buf[n] = 0;
	return buf;
}

/* A sink for the output of the code under test: formatting runs, nothing
 * is kept. */
static inline FILE *fuzz_devnull(void)
{
	static FILE *f;

	if (!f && !(f = fopen("/dev/null", "w")))
		abort();
	return f;
}

static int fuzz_rm_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)st;
	(void)flag;
	(void)ftw;
	return remove(path);
}

static char fuzz_dir[256];

static void fuzz_rm_dir(void)
{
	if (fuzz_dir[0])
		nftw(fuzz_dir, fuzz_rm_one, 16, FTW_DEPTH | FTW_PHYS);
}

/* A new empty directory under $TMPDIR (else /tmp) for the code under test
 * to read and write, removed with everything in it at exit. */
static inline const char *fuzz_tmpdir(const char *name)
{
	const char *tmp = getenv("TMPDIR");

	snprintf(fuzz_dir, sizeof(fuzz_dir), "%s/odi-fuzz-%s.XXXXXX", tmp && *tmp ? tmp : "/tmp",
		 name);
	if (!mkdtemp(fuzz_dir) || atexit(fuzz_rm_dir))
		abort();
	return fuzz_dir;
}

/* Reads the input from front to back: the harnesses that answer several
 * calls (rtdrv gets, file reads) take each answer from here, zeros once
 * it runs out. */
struct fuzz_stream {
	const uint8_t *p;
	size_t n;
};

static inline uint8_t fuzz_u8(struct fuzz_stream *s)
{
	uint8_t v = 0;

	if (s->n) {
		v = *s->p++;
		s->n--;
	}
	return v;
}

static inline size_t fuzz_take(struct fuzz_stream *s, void *out, size_t len)
{
	size_t n = len < s->n ? len : s->n;

	memset(out, 0, len);
	if (n)
		memcpy(out, s->p, n);
	s->p += n;
	s->n -= n;
	return n;
}

#endif
