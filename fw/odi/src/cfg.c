/* Configuration store: see cfg.h. */
#include "cfg.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rtdrv.h"
#include "util.h"

typedef char reg_fits[(REG_MAX >= 48) ? 1 : -1];

static int ferr(char *err, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static int ferr(char *err, size_t cap, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(err, cap, fmt, ap);
	va_end(ap);
	return -1;
}

void cfg_init(struct cfg *c)
{
	c->nunk = 0;
	c->used = 0;
	memset(c->v, 0, sizeof(c->v));
}

/* Rewrite the pool with only live values. */
static void compact(struct cfg *c)
{
	static char tmp[CFG_POOL];
	unsigned o = 0;
	int k;

	for (k = 0; k < reg_nkeys + c->nunk; k++) {
		struct val *v = k < reg_nkeys ? &c->v[k] : &c->unk[k - reg_nkeys].v;

		if (!v->set || !v->len)
			continue;
		memcpy(tmp + o, c->pool + v->off, v->len);
		v->off = (unsigned short)o;
		o += v->len;
	}
	memcpy(c->pool, tmp, o);
	c->used = o;
}

/* Store bytes in the pool; returns the offset, or -1 if full. */
static int store(struct cfg *c, const char *s, size_t n)
{
	int o;

	if (c->used + n > CFG_POOL)
		compact(c);
	if (c->used + n > CFG_POOL)
		return -1;
	memcpy(c->pool + c->used, s, n);
	o = (int)c->used;
	c->used += (unsigned)n;
	return o;
}

static const struct val *eff(const struct cfg *c, int k, const struct cfg **owner)
{
	if (c->v[k].set) {
		*owner = c;
		return &c->v[k];
	}
	c = cfg_defaults();
	*owner = c;
	return &c->v[k];
}

long long cfg_int(const struct cfg *c, int k)
{
	const struct cfg *o;

	return eff(c, k, &o)->i;
}

const char *cfg_str(const struct cfg *c, int k)
{
	const struct cfg *o;
	const struct val *v = eff(c, k, &o);

	return o->pool + v->off;
}

unsigned cfg_list_n(const struct cfg *c, int k)
{
	const struct cfg *o;

	return eff(c, k, &o)->n;
}

const char *cfg_list_item(const struct cfg *c, int k, unsigned i)
{
	const struct cfg *o;
	const struct val *v = eff(c, k, &o);
	const char *s = o->pool + v->off;

	if (i >= v->n)
		return NULL;
	while (i--)
		s += strlen(s) + 1;
	return s;
}

int cfg_is_set(const struct cfg *c, int k)
{
	return c->v[k].set;
}

int K(const char *path)
{
	int k = reg_find(path);

	if (k < 0) {
		fprintf(stderr, "odi: internal error: no key %s\n", path);
		abort();
	}
	return k;
}

static const char *type_name(int t)
{
	return t == VT_BOOL   ? "true or false"
	       : t == VT_INT  ? "an integer"
	       : t == VT_LIST ? "an array of strings"
			      : "a string";
}

static int check_str(const struct key *kd, const char *s, size_t len, const char *what, char *err,
		     size_t cap)
{
	char m[120];

	if (strlen(s) != len)
		return ferr(err, cap, "%s: NUL in string", what);
	if (len > kd->maxlen)
		return ferr(err, cap, "%s: longer than %u characters", what, kd->maxlen);
	if (kd->check && kd->check(s, m, sizeof(m)))
		return ferr(err, cap, "%s: %s", what, m);
	return 0;
}

int cfg_set_tval(struct cfg *c, int k, const struct tval *v, char *err, size_t cap)
{
	const struct key *kd = &reg_keys[k];
	struct val nv;
	int off = 0;

	memset(&nv, 0, sizeof(nv));
	nv.set = 1;
	switch (kd->type) {
	case VT_BOOL:
		if (v->type != TV_BOOL)
			goto badtype;
		nv.type = TV_BOOL;
		nv.i = v->i;
		break;
	case VT_INT:
		if (v->type != TV_INT)
			goto badtype;
		if (v->i < kd->min || v->i > kd->max)
			return ferr(err, cap, "%s: %lld is out of range %lld..%lld", kd->path, v->i,
				    kd->min, kd->max);
		nv.type = TV_INT;
		nv.i = v->i;
		break;
	case VT_ENUM:
		if (v->type != TV_STR)
			goto badtype;
		if ((nv.i = enum_index(kd->enums, v->s)) < 0) {
			char list[160];
			size_t o = 0;
			int e;

			list[0] = 0;
			for (e = 0; kd->enums[e]; e++)
				o += (size_t)snprintf(list + o,
						      o < sizeof(list) ? sizeof(list) - o : 0,
						      "%s%s", e ? ", " : "", kd->enums[e]);
			return ferr(err, cap, "%s: \"%s\" is not one of: %s", kd->path, v->s, list);
		}
		/* an enum is stored as its string too */
		FALLTHROUGH;
	case VT_STR:
		if (v->type != TV_STR)
			goto badtype;
		if (kd->type == VT_STR && check_str(kd, v->s, v->len, kd->path, err, cap))
			return -1;
		nv.type = TV_STR;
		nv.len = (unsigned short)(v->len + 1);
		if ((off = store(c, v->s, v->len + 1)) < 0)
			return ferr(err, cap, "%s: configuration too large", kd->path);
		nv.off = (unsigned short)off;
		break;
	case VT_LIST: {
		const char *s = v->s;
		unsigned i;

		if (v->type != TV_LIST)
			goto badtype;
		if (v->n < kd->min || v->n > kd->max) {
			if (kd->min == kd->max)
				return ferr(err, cap, "%s: needs exactly %lld items", kd->path,
					    kd->min);
			return ferr(err, cap, "%s: needs %lld to %lld items", kd->path, kd->min,
				    kd->max);
		}
		for (i = 0; i < v->n; i++) {
			char what[TOML_PATH_MAX + 16];
			size_t n = strlen(s);

			snprintf(what, sizeof(what), "%s[%u]", kd->path, i);
			if (check_str(kd, s, n, what, err, cap))
				return -1;
			s += n + 1;
		}
		nv.type = TV_LIST;
		nv.n = (unsigned short)v->n;
		nv.len = (unsigned short)v->len;
		if (v->len && (off = store(c, v->s, v->len)) < 0)
			return ferr(err, cap, "%s: configuration too large", kd->path);
		nv.off = v->len ? (unsigned short)off : 0;
		break;
	}
	default: return ferr(err, cap, "%s: bad registry type", kd->path);
	}
	c->v[k] = nv;
	return 0;
badtype:
	return ferr(err, cap, "%s: expected %s", kd->path, type_name(kd->type));
}

int cfg_set_args(struct cfg *c, int k, int argc, char **argv, char *err, size_t cap)
{
	static char scr[CFG_POOL];
	const struct key *kd = &reg_keys[k];
	struct toml_err te;
	struct tval v;

	memset(&v, 0, sizeof(v));
	if (argc < 1)
		return ferr(err, cap, "%s: missing value", kd->path);
	if (kd->type == VT_LIST) {
		size_t o = 0;
		int a;

		if (argc == 1 && argv[0][0] == '[') {
			if (toml_parse_value(argv[0], &v, scr, sizeof(scr), &te))
				return ferr(err, cap, "%s: %s", kd->path, te.msg);
			return cfg_set_tval(c, k, &v, err, cap);
		}
		for (a = 0; a < argc; a++) {
			size_t n = strlen(argv[a]) + 1;

			if (o + n > sizeof(scr))
				return ferr(err, cap, "%s: too long", kd->path);
			memcpy(scr + o, argv[a], n);
			o += n;
		}
		v.type = TV_LIST;
		v.s = scr;
		v.len = o;
		v.n = (unsigned)argc;
		return cfg_set_tval(c, k, &v, err, cap);
	}
	if (argc != 1)
		return ferr(err, cap, "%s: takes one value (quote it if it has spaces)", kd->path);
	if (kd->type == VT_STR || kd->type == VT_ENUM) {
		v.type = TV_STR;
		v.s = argv[0];
		v.len = strlen(argv[0]);
		return cfg_set_tval(c, k, &v, err, cap);
	}
	if (kd->type == VT_BOOL) {
		if (strcmp(argv[0], "true") && strcmp(argv[0], "false"))
			return ferr(err, cap, "%s: expected true or false", kd->path);
	}
	if (toml_parse_value(argv[0], &v, scr, sizeof(scr), &te))
		return ferr(err, cap, "%s: expected %s", kd->path, type_name(kd->type));
	return cfg_set_tval(c, k, &v, err, cap);
}

void cfg_unset(struct cfg *c, int k)
{
	memset(&c->v[k], 0, sizeof(c->v[k]));
}

static int val_equal(const struct cfg *a, const struct val *x, const struct cfg *b,
		     const struct val *y)
{
	if (x->type != y->type || x->i != y->i || x->n != y->n || x->len != y->len)
		return 0;
	return !x->len || !memcmp(a->pool + x->off, b->pool + y->off, x->len);
}

int cfg_copy_key(struct cfg *dst, const struct cfg *src, int k, char *err, size_t cap)
{
	const struct val *x = &src->v[k];
	struct tval t;

	if (!x->set) {
		cfg_unset(dst, k);
		return 0;
	}
	memset(&t, 0, sizeof(t));
	t.type = x->type;
	t.i = x->i;
	t.s = src->pool + x->off;
	t.n = x->n;
	t.len = x->type == TV_STR ? (size_t)x->len - 1 : x->len;
	return cfg_set_tval(dst, k, &t, err, cap);
}

int cfg_key_equal(const struct cfg *a, const struct cfg *b, int k)
{
	const struct cfg *oa, *ob;
	const struct val *x = eff(a, k, &oa), *y = eff(b, k, &ob);

	return val_equal(oa, x, ob, y);
}

int cfg_unknown_equal(const struct cfg *a, const struct cfg *b)
{
	int i, j;

	if (a->nunk != b->nunk)
		return 0;
	for (i = 0; i < a->nunk; i++) {
		for (j = 0; j < b->nunk; j++)
			if (!strcmp(a->unk[i].path, b->unk[j].path))
				break;
		if (j == b->nunk || !val_equal(a, &a->unk[i].v, b, &b->unk[j].v))
			return 0;
	}
	return 1;
}

/* Is one of the paths a table holding the other? */
static int path_conflict(const char *a, const char *b)
{
	size_t la = strlen(a), lb = strlen(b);

	if (la < lb)
		return !strncmp(a, b, la) && b[la] == '.';
	if (lb < la)
		return !strncmp(a, b, lb) && a[lb] == '.';
	return 0;
}

struct load {
	struct cfg *c;
	FILE *warn;
	const char *name;
};

static int load_cb(void *ud, const char *path, const struct tval *v, struct toml_err *e)
{
	struct load *L = ud;
	struct cfg *c = L->c;
	int k = reg_find(path), j;

	for (j = 0; j < reg_nkeys + c->nunk; j++) {
		const char *other = j < reg_nkeys ? reg_keys[j].path : c->unk[j - reg_nkeys].path;
		int present = j < reg_nkeys ? c->v[j].set : 1;

		if (!present)
			continue;
		if (!strcmp(other, path)) {
			snprintf(e->msg, sizeof(e->msg), "%s is defined twice", path);
			return -1;
		}
		if (path_conflict(other, path)) {
			snprintf(e->msg, sizeof(e->msg), "%s conflicts with %s", path, other);
			return -1;
		}
	}
	if (k >= 0)
		return cfg_set_tval(c, k, v, e->msg, sizeof(e->msg));
	/* A key in a registry table position (e.g. a key under a known
	 * scalar) is caught above; anything else is an unknown key. */
	for (j = 0; j < reg_nkeys; j++)
		if (path_conflict(reg_keys[j].path, path)) {
			snprintf(e->msg, sizeof(e->msg), "%s conflicts with %s", path,
				 reg_keys[j].path);
			return -1;
		}
	if (c->nunk < 0 || c->nunk >= CFG_MAX_UNK) {
		snprintf(e->msg, sizeof(e->msg), "too many unknown keys");
		return -1;
	}
	{
		struct unk *u = &c->unk[c->nunk];
		int off = 0;
		size_t n = v->type == TV_STR ? v->len + 1 : v->type == TV_LIST ? v->len : 0;

		if (n && (off = store(c, v->s, n)) < 0) {
			snprintf(e->msg, sizeof(e->msg), "configuration too large");
			return -1;
		}
		memset(u, 0, sizeof(*u));
		snprintf(u->path, sizeof(u->path), "%s", path);
		u->v.set = 1;
		u->v.type = (unsigned char)v->type;
		u->v.i = v->i;
		u->v.n = (unsigned short)v->n;
		u->v.len = (unsigned short)n;
		u->v.off = (unsigned short)off;
		c->nunk++;
	}
	if (L->warn)
		fprintf(L->warn, "%s: unknown key %s (kept)\n", L->name, path);
	return 0;
}

int cfg_load_text(struct cfg *c, const char *text, size_t len, const char *name, FILE *warn,
		  char *err, size_t cap)
{
	struct load L;
	struct toml_err te;

	cfg_init(c);
	L.c = c;
	L.warn = warn;
	L.name = name;
	if (toml_parse(text, len, load_cb, &L, &te))
		return ferr(err, cap, "%s:%d: %s", name, te.line, te.msg);
	return 0;
}

int cfg_load_file(struct cfg *c, const char *path, FILE *warn, char *err, size_t cap)
{
	static char buf[CFG_FILE_MAX + 1];
	ssize_t n;
	size_t got = 0;
	int fd;

	cfg_init(c);
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		if (errno == ENOENT)
			return 1;
		return ferr(err, cap, "%s: %s", path, strerror(errno));
	}
	while ((n = read(fd, buf + got, sizeof(buf) - got)) > 0)
		got += (size_t)n;
	close(fd);
	if (n < 0)
		return ferr(err, cap, "%s: %s", path, strerror(errno));
	if (got > CFG_FILE_MAX)
		return ferr(err, cap, "%s: larger than %d bytes", path, CFG_FILE_MAX);
	return cfg_load_text(c, buf, got, path, warn, err, cap);
}

static size_t put_val(char *buf, size_t cap, size_t pos, const struct cfg *c, const struct val *v)
{
	char num[24];

	switch (v->type) {
	case TV_BOOL: return toml_put_raw(buf, cap, pos, v->i ? "true" : "false", v->i ? 4 : 5);
	case TV_INT:
		snprintf(num, sizeof(num), "%lld", v->i);
		return toml_put_raw(buf, cap, pos, num, strlen(num));
	case TV_STR: return toml_put_str(buf, cap, pos, c->pool + v->off);
	case TV_LIST: {
		const char *s = c->pool + v->off;
		unsigned i;

		pos = toml_put_raw(buf, cap, pos, "[", 1);
		for (i = 0; i < v->n; i++) {
			if (i)
				pos = toml_put_raw(buf, cap, pos, ", ", 2);
			pos = toml_put_str(buf, cap, pos, s);
			s += strlen(s) + 1;
		}
		return toml_put_raw(buf, cap, pos, "]", 1);
	}
	default: return (size_t)-1;
	}
}

/* Entries to write: registry keys that are set, then unknown keys. */
static int entry(const struct cfg *c, int j, const char **path, const struct val **v)
{
	if (j < reg_nkeys) {
		if (!c->v[j].set)
			return 0;
		*path = reg_keys[j].path;
		*v = &c->v[j];
		return 1;
	}
	*path = c->unk[j - reg_nkeys].path;
	*v = &c->unk[j - reg_nkeys].v;
	return 1;
}

static size_t table_len(const char *path)
{
	const char *d = strrchr(path, '.');

	return d ? (size_t)(d - path) : 0;
}

size_t cfg_write(const struct cfg *c, char *buf, size_t cap)
{
	static const char hdr[] =
	    "# odi configuration: change it with `odi set`, see docs/custom-firmware.md\n";
	int n = reg_nkeys + c->nunk, j, t;
	size_t pos = toml_put_raw(buf, cap, 0, hdr, sizeof(hdr) - 1);

	/* Each distinct table, in order of first appearance; the root
	 * table (keys without a dot) first. */
	for (t = -1; t < n; t++) {
		const char *tp = "";
		size_t tl = 0;
		const struct val *v;
		int first = 1;

		if (t >= 0) {
			if (!entry(c, t, &tp, &v) || !(tl = table_len(tp)))
				continue;
			for (j = 0; j < t; j++) {
				const char *p2;

				if (entry(c, j, &p2, &v) && table_len(p2) == tl &&
				    !strncmp(p2, tp, tl))
					break;
			}
			if (j < t)
				continue; /* table already written */
		}
		for (j = 0; j < n; j++) {
			const char *p;

			if (!entry(c, j, &p, &v) || table_len(p) != tl || strncmp(p, tp, tl))
				continue;
			if (first && tl) {
				pos = toml_put_raw(buf, cap, pos, "\n[", 2);
				pos = toml_put_raw(buf, cap, pos, tp, tl);
				pos = toml_put_raw(buf, cap, pos, "]\n", 2);
			}
			first = 0;
			pos = toml_put_key(buf, cap, pos, p + (tl ? tl + 1 : 0));
			pos = toml_put_raw(buf, cap, pos, " = ", 3);
			pos = put_val(buf, cap, pos, c, v);
			pos = toml_put_raw(buf, cap, pos, "\n", 1);
		}
	}
	return pos;
}

int cfg_validate(const struct cfg *c, char *err, size_t cap)
{
	const char *mode = cfg_str(c, K("vlan.mode")), *use;
	unsigned long a;
	int p;

	if (!strcmp(mode, "pvid") && cfg_int(c, K("vlan.vid")) == 0)
		return ferr(err, cap, "vlan.mode = \"pvid\" needs vlan.vid (1..4094)");
	if (strcmp(mode, "pvid") && cfg_int(c, K("vlan.vid")) != 0)
		return ferr(err, cap, "vlan.vid is only used with vlan.mode = \"pvid\"");
	if (!strcmp(cfg_str(c, K("identity.mac")), "auto") !=
	    !strcmp(cfg_str(c, K("identity.mac_key")), "auto"))
		return ferr(err, cap, "identity.mac and identity.mac_key must change together");
	if (cfg_int(c, K("snmp.enable")) && !*cfg_str(c, K("snmp.community")))
		return ferr(err, cap, "snmp.enable needs snmp.community");
	if (*cfg_str(c, K("management.gateway"))) {
		unsigned long gw, mask;

		parse_cidr(cfg_str(c, K("management.address")), &a, &p);
		parse_ipv4(cfg_str(c, K("management.gateway")), &gw);
		mask = (0xffffffffUL << (32 - p)) & 0xffffffffUL;
		if ((gw & mask) != (a & mask) || gw == a)
			return ferr(err, cap,
				    "management.gateway is not on management.address's subnet");
	}
	if ((use = rt_rg_vlan_use(cfg_int(c, K("management.vlan")))))
		return ferr(err, cap,
			    "management.vlan %lld is %s: RG refuses a LAN interface there "
			    "(4000-4002, 4005, 4009 and 4012-4017 are RG's or odi's)",
			    cfg_int(c, K("management.vlan")), use);
	p = (int)cfg_int(c, K("log.ring_kb"));
	if (p & (p - 1))
		return ferr(err, cap, "log.ring_kb must be a power of two: 4, 8, 16, 32 or 64");
	return 0;
}

void cfg_fmt(const struct cfg *c, int k, int reveal, char *buf, size_t cap)
{
	const struct key *kd = &reg_keys[k];
	size_t pos;

	if ((kd->flags & KF_SECRET) && !reveal) {
		const char *s = cfg_str(c, k);

		snprintf(buf, cap, "%s",
			 !*s                  ? "\"\""
			 : !strcmp(s, "auto") ? "\"auto\""
					      : "(set, hidden)");
		return;
	}
	{
		const struct cfg *o;
		const struct val *v = eff(c, k, &o);

		pos = put_val(buf, cap, 0, o, v);
		if (pos == (size_t)-1 && cap > 4)
			memcpy(buf + cap - 4, "...", 4);
	}
}

void cfg_fmt_unknown(const struct cfg *c, int i, char *buf, size_t cap)
{
	if (put_val(buf, cap, 0, c, &c->unk[i].v) == (size_t)-1 && cap > 4)
		memcpy(buf + cap - 4, "...", 4);
}

const struct cfg *cfg_defaults(void)
{
	static struct cfg d;
	static int done;
	static char scr[1024];
	int k;

	if (done)
		return &d;
	cfg_init(&d);
	for (k = 0; k < reg_nkeys; k++) {
		struct tval v;
		struct toml_err te;
		char err[200];

		if (toml_parse_value(reg_keys[k].def, &v, scr, sizeof(scr), &te) ||
		    cfg_set_tval(&d, k, &v, err, sizeof(err))) {
			fprintf(stderr, "odi: internal error: bad default for %s\n",
				reg_keys[k].path);
			abort();
		}
	}
	done = 1;
	return &d;
}
