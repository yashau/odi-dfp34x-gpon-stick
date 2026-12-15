/* Strict reader and writer for the TOML subset odi.toml uses.
 *
 * Supported: comments, [table] and [a.b] headers, bare and quoted keys,
 * dotted keys, basic ("...") and literal ('...') strings, integers
 * (decimal, 0x, 0o, 0b, with _ separators), booleans, arrays of strings
 * (may span lines) and inline tables (flattened). Everything else
 * (floats, dates, multi-line strings, arrays of tables, arrays of
 * non-strings) is rejected with the line number.
 *
 * The reader does not build a tree: it calls back once per leaf value
 * with the full dotted path. Values point into a scratch buffer that is
 * only valid during the callback.
 */
#ifndef ODI_TOML_H
#define ODI_TOML_H

#include <stddef.h>

#define TOML_PATH_MAX 64
#define TOML_SCRATCH 8192
#define TOML_MAX_TABLES 32

enum { TV_STR = 1, TV_INT, TV_BOOL, TV_LIST };

struct tval {
	int type;
	long long i;     /* TV_INT, TV_BOOL */
	const char *s;   /* TV_STR: NUL-terminated; TV_LIST: n strings, each NUL-terminated, back to back */
	size_t len;      /* TV_STR: strlen; TV_LIST: total bytes incl. NULs */
	unsigned n;      /* TV_LIST: item count */
};

struct toml_err {
	int line;
	char msg[160];
};

/* Return 0 to continue; nonzero aborts the parse. The callback fills
 * err->msg itself when it fails; err->line is set by the parser. */
typedef int (*toml_cb)(void *ud, const char *path, const struct tval *v,
		       struct toml_err *err);

/* 0 on success, -1 on error (err filled). */
int toml_parse(const char *text, size_t len, toml_cb cb, void *ud,
	       struct toml_err *err);

/* Parse one value literal (used for `odi set` lists and registry
 * defaults). Same rules as a value in a file. */
int toml_parse_value(const char *text, struct tval *out, char *scratch,
		     size_t cap, struct toml_err *err);

/* Writer helpers: append to buf (bounded). Return the new length, or
 * (size_t)-1 once cap would be exceeded. */
size_t toml_put_raw(char *buf, size_t cap, size_t pos, const char *s, size_t n);
size_t toml_put_str(char *buf, size_t cap, size_t pos, const char *s);
size_t toml_put_key(char *buf, size_t cap, size_t pos, const char *key);

#endif
