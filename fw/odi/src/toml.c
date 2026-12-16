/* Strict TOML-subset reader and writer; see toml.h for the subset. */
#include "toml.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

struct p {
	const char *s, *end;
	int line;
	toml_cb cb;
	void *ud;
	struct toml_err *err;
	char *scr;
	size_t scrcap;
	char table[TOML_PATH_MAX];
	char seen[TOML_MAX_TABLES][TOML_PATH_MAX];
	int nseen;
};

static int fail(struct p *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static int fail(struct p *p, const char *fmt, ...)
{
	va_list ap;

	p->err->line = p->line;
	va_start(ap, fmt);
	vsnprintf(p->err->msg, sizeof(p->err->msg), fmt, ap);
	va_end(ap);
	return -1;
}

static int bare_ch(int c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       c == '_' || c == '-';
}

static void skip_ws(struct p *p)
{
	while (p->s < p->end && (*p->s == ' ' || *p->s == '\t'))
		p->s++;
}

/* Skip whitespace, comments and newlines (inside arrays). */
static int skip_wsnl(struct p *p)
{
	for (;;) {
		skip_ws(p);
		if (p->s >= p->end)
			return 0;
		if (*p->s == '#') {
			while (p->s < p->end && *p->s != '\n')
				p->s++;
			continue;
		}
		if (*p->s == '\r') {
			if (p->s + 1 >= p->end || p->s[1] != '\n')
				return fail(p, "bare carriage return");
			p->s++;
		}
		if (*p->s == '\n') {
			p->s++;
			p->line++;
			continue;
		}
		return 0;
	}
}

/* After a value or header: optional comment, then newline or EOF. */
static int end_of_line(struct p *p)
{
	skip_ws(p);
	if (p->s < p->end && *p->s == '#') {
		while (p->s < p->end && *p->s != '\n') {
			unsigned char c = (unsigned char)*p->s;
			if ((c < 0x20 && c != '\t' && c != '\r') || c == 0x7f)
				return fail(p, "control character in comment");
			p->s++;
		}
	}
	if (p->s < p->end && *p->s == '\r')
		p->s++;
	if (p->s >= p->end)
		return 0;
	if (*p->s != '\n')
		return fail(p, "unexpected '%c' after value", *p->s);
	p->s++;
	p->line++;
	return 0;
}

static int put_utf8(struct p *p, char *out, size_t *o, size_t cap, unsigned long cp)
{
	unsigned char b[4];
	size_t n, k;

	if (cp == 0)
		return fail(p, "NUL is not allowed in strings");
	if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
		return fail(p, "invalid unicode escape");
	if (cp < 0x80) {
		b[0] = (unsigned char)cp;
		n = 1;
	} else if (cp < 0x800) {
		b[0] = (unsigned char)(0xc0 | (cp >> 6));
		b[1] = (unsigned char)(0x80 | (cp & 0x3f));
		n = 2;
	} else if (cp < 0x10000) {
		b[0] = (unsigned char)(0xe0 | (cp >> 12));
		b[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
		b[2] = (unsigned char)(0x80 | (cp & 0x3f));
		n = 3;
	} else {
		b[0] = (unsigned char)(0xf0 | (cp >> 18));
		b[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3f));
		b[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
		b[3] = (unsigned char)(0x80 | (cp & 0x3f));
		n = 4;
	}
	if (*o + n >= cap)
		return fail(p, "string too long");
	for (k = 0; k < n; k++)
		out[(*o)++] = (char)b[k];
	return 0;
}

/* Decode a basic or literal string at p->s into out (NUL-terminated).
 * *olen receives the length without the NUL. */
static int read_string(struct p *p, char *out, size_t cap, size_t *olen)
{
	char q = *p->s;
	size_t o = 0;

	if (p->end - p->s >= 3 && p->s[1] == q && p->s[2] == q)
		return fail(p, "multi-line strings are not supported");
	p->s++;
	for (;;) {
		unsigned char c;

		if (p->s >= p->end || *p->s == '\n' || *p->s == '\r')
			return fail(p, "unterminated string");
		c = (unsigned char)*p->s++;
		if (c == (unsigned char)q)
			break;
		if ((c < 0x20 && c != '\t') || c == 0x7f)
			return fail(p, "control character in string");
		if (c == '\\' && q == '"') {
			unsigned long cp = 0;
			int nhex = 0, k;

			if (p->s >= p->end)
				return fail(p, "unterminated string");
			c = (unsigned char)*p->s++;
			switch (c) {
			case 'b': c = '\b'; break;
			case 't': c = '\t'; break;
			case 'n': c = '\n'; break;
			case 'f': c = '\f'; break;
			case 'r': c = '\r'; break;
			case '"':
			case '\\': break;
			case 'u': nhex = 4; break;
			case 'U': nhex = 8; break;
			default: return fail(p, "invalid escape '\\%c'", c);
			}
			if (nhex) {
				for (k = 0; k < nhex; k++) {
					int h;

					if (p->s >= p->end)
						return fail(p, "short unicode escape");
					h = (unsigned char)*p->s++;
					if (h >= '0' && h <= '9')
						h -= '0';
					else if (h >= 'a' && h <= 'f')
						h -= 'a' - 10;
					else if (h >= 'A' && h <= 'F')
						h -= 'A' - 10;
					else
						return fail(p, "bad hex digit in unicode escape");
					cp = cp * 16 + (unsigned long)h;
				}
				if (put_utf8(p, out, &o, cap, cp))
					return -1;
				continue;
			}
		}
		if (o + 1 >= cap)
			return fail(p, "string too long");
		out[o++] = (char)c;
	}
	out[o] = 0;
	*olen = o;
	return 0;
}

/* One key segment (bare or quoted) appended to path at *plen. */
static int read_key_seg(struct p *p, char *path, size_t *plen)
{
	char seg[TOML_PATH_MAX];
	size_t n = 0, k;

	if (p->s < p->end && (*p->s == '"' || *p->s == '\'')) {
		if (read_string(p, seg, sizeof(seg), &n))
			return -1;
		if (n == 0)
			return fail(p, "empty key");
		for (k = 0; k < n; k++)
			if (!bare_ch((unsigned char)seg[k]))
				return fail(p, "key \"%s\": only A-Z a-z 0-9 _ - are supported in keys",
					    seg);
	} else {
		while (p->s < p->end && bare_ch((unsigned char)*p->s)) {
			if (n + 1 >= sizeof(seg))
				return fail(p, "key too long");
			seg[n++] = *p->s++;
		}
		if (n == 0) {
			if (p->s >= p->end || *p->s == '\n')
				return fail(p, "expected a key");
			return fail(p, "unexpected '%c', expected a key", *p->s);
		}
		seg[n] = 0;
	}
	if (*plen + (*plen ? 1 : 0) + n >= TOML_PATH_MAX)
		return fail(p, "key path too long");
	if (*plen)
		path[(*plen)++] = '.';
	memcpy(path + *plen, seg, n);
	*plen += n;
	path[*plen] = 0;
	return 0;
}

/* Dotted key, appended to path. */
static int read_key(struct p *p, char *path, size_t *plen)
{
	for (;;) {
		if (read_key_seg(p, path, plen))
			return -1;
		skip_ws(p);
		if (p->s < p->end && *p->s == '.') {
			p->s++;
			skip_ws(p);
			continue;
		}
		return 0;
	}
}

static int read_int(struct p *p, long long *out)
{
	const char *s = p->s;
	int neg = 0, base = 10, ndig = 0, last_us = 0;
	unsigned long long v = 0, lim;

	if (s < p->end && (*s == '+' || *s == '-')) {
		neg = *s == '-';
		s++;
	}
	if (p->end - s >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'o' || s[1] == 'b')) {
		if (s != p->s)
			return fail(p, "sign not allowed on prefixed integers");
		base = s[1] == 'x' ? 16 : s[1] == 'o' ? 8 : 2;
		s += 2;
	} else if (p->end - s >= 2 && s[0] == '0' && s[1] >= '0' && s[1] <= '9') {
		return fail(p, "leading zeros are not allowed");
	}
	lim = neg ? 9223372036854775808ULL : 9223372036854775807ULL;
	for (; s < p->end; s++) {
		int c = (unsigned char)*s, d;

		if (c == '_') {
			if (!ndig || last_us)
				return fail(p, "misplaced '_' in integer");
			last_us = 1;
			continue;
		}
		if (c >= '0' && c <= '9')
			d = c - '0';
		else if (c >= 'a' && c <= 'f')
			d = c - 'a' + 10;
		else if (c >= 'A' && c <= 'F')
			d = c - 'A' + 10;
		else
			d = 99;
		if (d >= base) {
			if (c == '.' || c == 'e' || c == 'E')
				return fail(p, "floats are not supported");
			if ((c == '-' || c == ':') && base == 10)
				return fail(p, "dates and times are not supported");
			if (bare_ch(c))
				return fail(p, "invalid digit '%c' in integer", c);
			break;
		}
		if (v > (lim - (unsigned)d) / (unsigned)base)
			return fail(p, "integer out of range");
		v = v * (unsigned)base + (unsigned)d;
		ndig++;
		last_us = 0;
	}
	if (last_us)
		return fail(p, "misplaced '_' in integer");
	if (!ndig)
		return fail(p, "malformed integer");
	p->s = s;
	*out = neg ? (long long)(0 - v) : (long long)v;
	return 0;
}

static int emit(struct p *p, const char *path, const struct tval *v)
{
	int line = p->line;

	p->err->msg[0] = 0;
	if (p->cb(p->ud, path, v, p->err)) {
		p->err->line = line;
		if (!p->err->msg[0])
			snprintf(p->err->msg, sizeof(p->err->msg), "%s: rejected", path);
		return -1;
	}
	return 0;
}

static int read_value(struct p *p, const char *path);

static int read_array(struct p *p, const char *path)
{
	struct tval v;
	size_t o = 0;
	unsigned n = 0;

	p->s++; /* [ */
	for (;;) {
		size_t len = 0;

		if (skip_wsnl(p))
			return -1;
		if (p->s >= p->end)
			return fail(p, "unterminated array");
		if (*p->s == ']')
			break;
		if (*p->s != '"' && *p->s != '\'')
			return fail(p, "%s: only arrays of strings are supported", path);
		if (read_string(p, p->scr + o, p->scrcap - o, &len))
			return -1;
		o += len + 1;
		n++;
		if (skip_wsnl(p))
			return -1;
		if (p->s < p->end && *p->s == ',') {
			p->s++;
			continue;
		}
		if (p->s < p->end && *p->s == ']')
			break;
		if (p->s >= p->end)
			return fail(p, "unterminated array");
		return fail(p, "expected ',' or ']' in array");
	}
	p->s++; /* ] */
	memset(&v, 0, sizeof(v));
	v.type = TV_LIST;
	v.s = p->scr;
	v.len = o;
	v.n = n;
	return emit(p, path, &v);
}

/* read_inline_table() and read_value() recurse for nested inline tables.
 * The depth is bounded: each level appends a key and a '.' to the path,
 * which is capped at TOML_PATH_MAX, so at most TOML_PATH_MAX / 2 levels. */
static int read_inline_table(struct p *p, const char *prefix) /* NOLINT(misc-no-recursion) */
{
	int first = 1;

	p->s++; /* { */
	skip_ws(p);
	if (p->s < p->end && *p->s == '}') {
		p->s++;
		return 0;
	}
	for (;;) {
		char path[TOML_PATH_MAX];
		size_t plen = strlen(prefix);

		memcpy(path, prefix, plen + 1);
		if (!first) {
			skip_ws(p);
		}
		first = 0;
		if (read_key(p, path, &plen))
			return -1;
		if (p->s >= p->end || *p->s != '=')
			return fail(p, "expected '=' after key");
		p->s++;
		skip_ws(p);
		if (read_value(p, path))
			return -1;
		skip_ws(p);
		if (p->s < p->end && *p->s == ',') {
			p->s++;
			skip_ws(p);
			if (p->s < p->end && *p->s == '}')
				return fail(p, "trailing comma in inline table");
			continue;
		}
		if (p->s < p->end && *p->s == '}') {
			p->s++;
			return 0;
		}
		return fail(p, "expected ',' or '}' in inline table");
	}
}

static int read_value(struct p *p, const char *path) /* NOLINT(misc-no-recursion) */
{
	struct tval v;
	char c;

	memset(&v, 0, sizeof(v));
	if (p->s >= p->end || *p->s == '\n' || *p->s == '\r' || *p->s == '#')
		return fail(p, "missing value for %s", path);
	c = *p->s;
	if (c == '"' || c == '\'') {
		size_t len = 0;

		if (read_string(p, p->scr, p->scrcap, &len))
			return -1;
		v.type = TV_STR;
		v.s = p->scr;
		v.len = len;
		return emit(p, path, &v);
	}
	if (c == '[')
		return read_array(p, path);
	if (c == '{')
		return read_inline_table(p, path);
	if (p->end - p->s >= 4 && !memcmp(p->s, "true", 4) &&
	    (p->end - p->s == 4 || !bare_ch((unsigned char)p->s[4]))) {
		p->s += 4;
		v.type = TV_BOOL;
		v.i = 1;
		return emit(p, path, &v);
	}
	if (p->end - p->s >= 5 && !memcmp(p->s, "false", 5) &&
	    (p->end - p->s == 5 || !bare_ch((unsigned char)p->s[5]))) {
		p->s += 5;
		v.type = TV_BOOL;
		v.i = 0;
		return emit(p, path, &v);
	}
	if ((c >= '0' && c <= '9') || c == '+' || c == '-') {
		if (p->end - p->s >= 4 && (!memcmp(p->s + 1, "inf", 3) || !memcmp(p->s + 1, "nan", 3)))
			return fail(p, "floats are not supported");
		v.type = TV_INT;
		if (read_int(p, &v.i))
			return -1;
		return emit(p, path, &v);
	}
	if (p->end - p->s >= 3 && (!memcmp(p->s, "inf", 3) || !memcmp(p->s, "nan", 3)))
		return fail(p, "floats are not supported");
	return fail(p, "invalid value for %s", path);
}

static int read_table_header(struct p *p)
{
	char path[TOML_PATH_MAX];
	size_t plen = 0;
	int k;

	p->s++; /* [ */
	if (p->s < p->end && *p->s == '[')
		return fail(p, "arrays of tables are not supported");
	skip_ws(p);
	path[0] = 0;
	if (read_key(p, path, &plen))
		return -1;
	if (p->s >= p->end || *p->s != ']')
		return fail(p, "expected ']' after table name");
	p->s++;
	for (k = 0; k < p->nseen; k++)
		if (!strcmp(p->seen[k], path))
			return fail(p, "table [%s] defined twice", path);
	if (p->nseen >= TOML_MAX_TABLES)
		return fail(p, "too many tables");
	memcpy(p->seen[p->nseen++], path, plen + 1);
	memcpy(p->table, path, plen + 1);
	return end_of_line(p);
}

int toml_parse(const char *text, size_t len, toml_cb cb, void *ud, struct toml_err *err)
{
	static char scratch[TOML_SCRATCH];
	struct p p;

	memset(&p, 0, sizeof(p));
	p.s = text;
	p.end = text + len;
	p.line = 1;
	p.cb = cb;
	p.ud = ud;
	p.err = err;
	p.scr = scratch;
	p.scrcap = sizeof(scratch);
	err->line = 0;
	err->msg[0] = 0;
	if (memchr(text, 0, len))
		return fail(&p, "NUL byte in file");
	while (p.s < p.end) {
		skip_ws(&p);
		if (p.s >= p.end)
			break;
		if (*p.s == '#' || *p.s == '\n' || *p.s == '\r') {
			if (end_of_line(&p))
				return -1;
			continue;
		}
		if (*p.s == '[') {
			if (read_table_header(&p))
				return -1;
			continue;
		}
		{
			char path[TOML_PATH_MAX];
			size_t plen = strlen(p.table);

			memcpy(path, p.table, plen + 1);
			if (read_key(&p, path, &plen))
				return -1;
			if (p.s >= p.end || *p.s != '=')
				return fail(&p, "expected '=' after key");
			p.s++;
			skip_ws(&p);
			if (read_value(&p, path))
				return -1;
			if (end_of_line(&p))
				return -1;
		}
	}
	return 0;
}

struct one {
	struct tval *out;
	int got;
};

static int one_cb(void *ud, const char *path, const struct tval *v, struct toml_err *err)
{
	struct one *o = ud;

	(void)path;
	(void)err;
	*o->out = *v;
	o->got = 1;
	return 0;
}

int toml_parse_value(const char *text, struct tval *out, char *scratch, size_t cap,
		     struct toml_err *err)
{
	struct p p;
	struct one o;

	memset(&p, 0, sizeof(p));
	p.s = text;
	p.end = text + strlen(text);
	p.line = 1;
	p.cb = one_cb;
	p.ud = &o;
	p.err = err;
	p.scr = scratch;
	p.scrcap = cap;
	o.out = out;
	o.got = 0;
	err->line = 0;
	err->msg[0] = 0;
	skip_ws(&p);
	if (*p.s == '{')
		return fail(&p, "inline tables are not values");
	if (read_value(&p, "value"))
		return -1;
	skip_ws(&p);
	if (p.s != p.end)
		return fail(&p, "trailing characters after value");
	return o.got ? 0 : -1;
}

size_t toml_put_raw(char *buf, size_t cap, size_t pos, const char *s, size_t n)
{
	if (pos == (size_t)-1 || pos + n >= cap)
		return (size_t)-1;
	memcpy(buf + pos, s, n);
	buf[pos + n] = 0;
	return pos + n;
}

size_t toml_put_str(char *buf, size_t cap, size_t pos, const char *s)
{
	pos = toml_put_raw(buf, cap, pos, "\"", 1);
	for (; *s && pos != (size_t)-1; s++) {
		unsigned char c = (unsigned char)*s;
		char e[8];

		switch (c) {
		case '"': pos = toml_put_raw(buf, cap, pos, "\\\"", 2); break;
		case '\\': pos = toml_put_raw(buf, cap, pos, "\\\\", 2); break;
		case '\n': pos = toml_put_raw(buf, cap, pos, "\\n", 2); break;
		case '\t': pos = toml_put_raw(buf, cap, pos, "\\t", 2); break;
		case '\r': pos = toml_put_raw(buf, cap, pos, "\\r", 2); break;
		default:
			if (c < 0x20 || c == 0x7f) {
				snprintf(e, sizeof(e), "\\u%04x", c);
				pos = toml_put_raw(buf, cap, pos, e, 6);
			} else {
				pos = toml_put_raw(buf, cap, pos, (const char *)s, 1);
			}
		}
	}
	return toml_put_raw(buf, cap, pos, "\"", 1);
}

size_t toml_put_key(char *buf, size_t cap, size_t pos, const char *key)
{
	const char *k;

	for (k = key; *k; k++)
		if (!bare_ch((unsigned char)*k))
			return toml_put_str(buf, cap, pos, key);
	return toml_put_raw(buf, cap, pos, key, strlen(key));
}
