/* A configuration: values for registry keys (set or default) plus
 * unknown keys, which are kept and written back unchanged so both
 * firmware banks can share one odi.toml. Fixed size, no malloc. */
#ifndef ODI_CFG_H
#define ODI_CFG_H

#include <stdio.h>

#include "reg.h"
#include "toml.h"

#define REG_MAX 80
#define CFG_POOL 8192
#define CFG_MAX_UNK 24
#define CFG_FILE_MAX 16384

struct val {
	unsigned char set, type; /* type: TV_* (unknown keys) */
	unsigned short n;        /* list items */
	unsigned short off, len; /* bytes in pool (strings: incl. NUL) */
	long long i;
};

struct unk {
	char path[TOML_PATH_MAX];
	struct val v;
};

struct cfg {
	struct val v[REG_MAX];
	int nunk;
	struct unk unk[CFG_MAX_UNK];
	unsigned used;
	char pool[CFG_POOL];
};

void cfg_init(struct cfg *c);
void cfg_copy(struct cfg *dst, const struct cfg *src);

/* Parse TOML text. name is used in messages ("odi.toml:12: ...").
 * Unknown keys are kept and, if warn is non-NULL, reported there.
 * Returns 0, or -1 with err set. */
int cfg_load_text(struct cfg *c, const char *text, size_t len, const char *name,
		  FILE *warn, char *err, size_t cap);
/* Returns 0, 1 if the file does not exist (c left empty), -1 on error. */
int cfg_load_file(struct cfg *c, const char *path, FILE *warn, char *err, size_t cap);

/* Serialise the set keys (not defaults) as TOML. Returns the length, or
 * (size_t)-1 if it does not fit. */
size_t cfg_write(const struct cfg *c, char *buf, size_t cap);

/* Effective values (set, else default). */
long long cfg_int(const struct cfg *c, int k);
const char *cfg_str(const struct cfg *c, int k);
unsigned cfg_list_n(const struct cfg *c, int k);
const char *cfg_list_item(const struct cfg *c, int k, unsigned i);
int cfg_is_set(const struct cfg *c, int k);
/* By path; abort()s on an unknown path (a programming error). */
int K(const char *path);

/* Set from a parsed TOML value / from command-line words. 0 or -1. */
int cfg_set_tval(struct cfg *c, int k, const struct tval *v, char *err, size_t cap);
int cfg_set_args(struct cfg *c, int k, int argc, char **argv, char *err, size_t cap);
void cfg_unset(struct cfg *c, int k);

/* dst's key k becomes src's (set or unset). 0, or -1 with err. */
int cfg_copy_key(struct cfg *dst, const struct cfg *src, int k, char *err, size_t cap);

/* Do a and b have the same effective value for key k? */
int cfg_key_equal(const struct cfg *a, const struct cfg *b, int k);
/* Same unknown keys with the same values? */
int cfg_unknown_equal(const struct cfg *a, const struct cfg *b);

/* Cross-key checks (e.g. vlan.mode = pvid needs a vid). 0 or -1. */
int cfg_validate(const struct cfg *c, char *err, size_t cap);

/* Human-readable value; secrets masked unless reveal. */
void cfg_fmt(const struct cfg *c, int k, int reveal, char *buf, size_t cap);
/* The value of unknown key i, as TOML. */
void cfg_fmt_unknown(const struct cfg *c, int i, char *buf, size_t cap);

/* The built-in defaults (every key set). */
const struct cfg *cfg_defaults(void);

#endif
