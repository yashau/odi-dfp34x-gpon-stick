/* Host unit tests for odi. Run by `make test` under ASan/UBSan. */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../src/apply.h"
#include "../src/boot.h"
#include "../src/cfg.h"
#include "../src/confirm.h"
#include "../src/ctl.h"
#include "../src/flash.h"
#include "../src/fw.h"
#include "../src/guard.h"
#include "../src/import.h"
#include "../src/md5.h"
#include "../src/omci.h"
#include "../src/pin.h"
#include "../src/rtdrv.h"
#include "../src/show.h"
#include "../src/toml.h"
#include "../src/ubootenv.h"
#include "../src/util.h"
#include "check.h"
#include "fake_hw.h"

int fails, checks;

static struct cfg c1, c2;

/* ---- TOML ---- */

struct coll {
	char out[4096];
	size_t o;
};

static int coll_cb(void *ud, const char *path, const struct tval *v, struct toml_err *e)
{
	struct coll *c = ud;
	unsigned i;
	const char *s;

	(void)e;
	c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, "%s=", path);
	switch (v->type) {
	case TV_STR:
		c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, "s:%s;", v->s);
		break;
	case TV_INT:
		c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, "i:%lld;", v->i);
		break;
	case TV_BOOL:
		c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, "b:%lld;", v->i);
		break;
	case TV_LIST:
		c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, "l%u:", v->n);
		for (i = 0, s = v->s; i < v->n; i++, s += strlen(s) + 1)
			c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, "[%s]", s);
		c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, ";");
		break;
	default: c->o += (size_t)snprintf(c->out + c->o, sizeof(c->out) - c->o, "?;"); break;
	}
	return 0;
}

static const char *parse(const char *text, struct toml_err *e)
{
	static struct coll c;

	memset(&c, 0, sizeof(c));
	if (toml_parse(text, strlen(text), coll_cb, &c, e))
		return NULL;
	return c.out;
}

static void expect_err(const char *text, int line, const char *msg)
{
	struct toml_err e;

	checks++;
	if (parse(text, &e)) {
		fails++;
		fprintf(stderr, "parse of %s succeeded, want error \"%s\"\n", text, msg);
		return;
	}
	if (e.line != line || !strstr(e.msg, msg)) {
		fails++;
		fprintf(stderr, "error for %s: line %d \"%s\", want line %d \"%s\"\n", text, e.line,
			e.msg, line, msg);
	}
}

static void test_toml(void)
{
	struct toml_err e;
	struct tval v;
	char scr[256], buf[128];
	size_t n;

	CHECK_STR(parse("# c\n\na = 1\n[t]\nb = \"x\\ty\\u00e9\" # c\nc = 'lit\\n'\n"
			"[t.u]\nd = true\ne = [\"p\", 'q',\n  # c\n  \"r\",\n]\n"
			"f = { g = 0x1F, h.i = -1_000 }\nj . k = false\n",
			&e),
		  "a=i:1;t.b=s:x\ty\xc3\xa9;t.c=s:lit\\n;t.u.d=b:1;t.u.e=l3:[p][q][r];"
		  "t.u.f.g=i:31;t.u.f.h.i=i:-1000;t.u.j.k=b:0;");
	CHECK_STR(parse("x = []\r\ny = 0o17\nz = 0b101\nw = +9223372036854775807\n", &e),
		  "x=l0:;y=i:15;z=i:5;w=i:9223372036854775807;");
	CHECK_STR(parse("v = -9223372036854775808", &e), "v=i:-9223372036854775808;");
	CHECK_STR(parse("\"quoted\" = 1\n", &e), "quoted=i:1;");

	expect_err("a = 1\nb = 1.5\n", 2, "floats are not supported");
	expect_err("a = 1e3\n", 1, "floats");
	expect_err("a = inf\n", 1, "floats");
	expect_err("a = 1979-05-27\n", 1, "dates");
	expect_err("a = \"open\n", 1, "unterminated string");
	expect_err("\n\na = \"\\q\"\n", 3, "invalid escape");
	expect_err("a = [1, 2]\n", 1, "only arrays of strings");
	expect_err("a = \"\"\"x\"\"\"\n", 1, "multi-line strings");
	expect_err("a = 007\n", 1, "leading zeros");
	expect_err("a = 1 2\n", 1, "unexpected '2'");
	expect_err("[[t]]\n", 1, "arrays of tables");
	expect_err("[t]\n[u]\n[t]\n", 3, "defined twice");
	expect_err("a = 9223372036854775808\n", 1, "out of range");
	expect_err("a = 1_\n", 1, "'_'");
	expect_err("a = 1\rb = 2\n", 1, "");
	expect_err("a\n", 1, "expected '='");
	expect_err("a =\n", 1, "missing value");
	expect_err("a = { b = 1, }\n", 1, "trailing comma");
	expect_err("a = [\"x\"\n", 2, "unterminated array");
	expect_err("a = \"\\u0000\"\n", 1, "NUL");
	expect_err("\"a.b\" = 1\n", 1, "only A-Z");
	expect_err("a = -0x1\n", 1, "sign not allowed");
	expect_err("a = tru\n", 1, "invalid value");

	CHECK(toml_parse_value("[\"a\", \"b\"]", &v, scr, sizeof(scr), &e) == 0 && v.n == 2);
	CHECK(toml_parse_value("12 x", &v, scr, sizeof(scr), &e) != 0);

	n = toml_put_str(buf, sizeof(buf), 0, "a\"b\\c\nd\x01");
	CHECK(n != (size_t)-1);
	CHECK_STR(buf, "\"a\\\"b\\\\c\\nd\\u0001\"");
	CHECK(toml_put_str(buf, 4, 0, "long") == (size_t)-1);
	toml_put_key(buf, sizeof(buf), 0, "needs.quote");
	CHECK_STR(buf, "\"needs.quote\"");
}

/* ---- registry and config ---- */

static void test_registry(void)
{
	const struct cfg *d = cfg_defaults();
	static char text[CFG_FILE_MAX];
	char err[256];
	int k, j;

	CHECK(reg_nkeys <= REG_MAX);
	for (k = 0; k < reg_nkeys; k++) {
		const struct key *kd = &reg_keys[k];

		CHECK(cfg_is_set(d, k));
		CHECK(kd->path && strchr(kd->path, '.') && strlen(kd->path) < TOML_PATH_MAX);
		CHECK(kd->aclass >= AC_LIVE && kd->aclass <= AC_REBOOT);
		CHECK(kd->backend < BK_COUNT);
		CHECK(kd->help && *kd->help);
		if (kd->type == VT_ENUM)
			CHECK(kd->enums && kd->enums[0]);
		if (kd->type == VT_STR || kd->type == VT_LIST)
			CHECK(kd->maxlen > 0);
		if (kd->type == VT_INT)
			CHECK(kd->min <= cfg_int(d, k) && cfg_int(d, k) <= kd->max);
		for (j = 0; j < k; j++) {
			size_t lj = strlen(reg_keys[j].path), lk = strlen(kd->path);

			CHECK(strcmp(reg_keys[j].path, kd->path));
			/* no key may be a table of another */
			CHECK(!(lj < lk && !strncmp(reg_keys[j].path, kd->path, lj) &&
				kd->path[lj] == '.'));
			CHECK(!(lk < lj && !strncmp(reg_keys[j].path, kd->path, lk) &&
				reg_keys[j].path[lk] == '.'));
		}
	}
	/* Defaults are consistent, and survive write -> load. */
	CHECK(cfg_validate(d, err, sizeof(err)) == 0);
	CHECK(cfg_write(d, text, sizeof(text)) != (size_t)-1);
	CHECK(cfg_load_text(&c1, text, strlen(text), "defaults", NULL, err, sizeof(err)) == 0);
	for (k = 0; k < reg_nkeys; k++)
		CHECK(cfg_key_equal(&c1, d, k));
	/* Registry order keeps each table together (the writer and
	 * `config show` rely on it for readable output). */
	for (k = 1; k < reg_nkeys; k++) {
		const char *a = reg_keys[k - 1].path, *b = reg_keys[k].path;
		size_t ta = (size_t)(strrchr(a, '.') - a), tb = (size_t)(strrchr(b, '.') - b);

		if (ta != tb || strncmp(a, b, ta))
			for (j = k + 1; j < reg_nkeys; j++)
				CHECK(strlen(reg_keys[j].path) <= ta ||
				      strncmp(reg_keys[j].path, a, ta) ||
				      reg_keys[j].path[ta] != '.' ||
				      strchr(reg_keys[j].path + ta + 1, '.'));
	}
}

/* cfg_set_args() takes main()'s argv: writable strings. */
static char *argdup(char *buf, size_t cap, const char *s)
{
	if (strlen(s) >= cap) {
		fprintf(stderr, "argdup: \"%.20s...\" too long\n", s);
		abort();
	}
	memcpy(buf, s, strlen(s) + 1);
	return buf;
}

static int set1(struct cfg *c, const char *key, const char *val, char *err, size_t cap)
{
	char a[2048], *argv[1];

	argv[0] = argdup(a, sizeof(a), val);
	return cfg_set_args(c, K(key), 1, argv, err, cap);
}

static void test_validators(void)
{
	char m[128];
	unsigned long a;
	int p;

	CHECK(chk_gpon_sn("ABCD0123abcd", m, sizeof(m)) == 0);
	CHECK(chk_gpon_sn("", m, sizeof(m)) == 0);
	CHECK(chk_gpon_sn("abcd01234567", m, sizeof(m)) != 0);
	CHECK(chk_gpon_sn("ABCD0123456g", m, sizeof(m)) != 0);
	CHECK(chk_gpon_sn("ABCD0123456", m, sizeof(m)) != 0);
	CHECK(chk_mac("02:11:22:33:44:55", m, sizeof(m)) == 0);
	CHECK(chk_mac("auto", m, sizeof(m)) == 0);
	CHECK(chk_mac("01:11:22:33:44:55", m, sizeof(m)) != 0); /* multicast */
	CHECK(chk_mac("02-11-22-33-44-55", m, sizeof(m)) != 0);
	CHECK(chk_cidr("192.168.1.1/24", m, sizeof(m)) == 0);
	CHECK(chk_cidr("192.168.1.0/24", m, sizeof(m)) != 0);
	CHECK(chk_cidr("192.168.1.255/24", m, sizeof(m)) != 0);
	CHECK(chk_cidr("192.168.1.1", m, sizeof(m)) != 0);
	CHECK(chk_cidr("192.168.01.1/24", m, sizeof(m)) != 0);
	CHECK(chk_cidr("256.1.1.1/24", m, sizeof(m)) != 0);
	CHECK(chk_cidr("10.0.0.1/33", m, sizeof(m)) != 0);
	CHECK(chk_cidr("127.0.0.1/8", m, sizeof(m)) != 0);
	CHECK(parse_cidr("10.0.2.1/30", &a, &p) == 0 && a == 0x0a000201UL && p == 30);
	CHECK(chk_ssh_key("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIExampleKeyBody0123456789 me@host",
			  m, sizeof(m)) == 0);
	CHECK(chk_ssh_key("ssh-dss AAAAB3NzaC1kc3MAAACBAP", m, sizeof(m)) != 0);
	CHECK(chk_ssh_key("ssh-rsa AAAAB3NzaC1yc2EAAAADAQABAAABAQC me@host", m, sizeof(m)) != 0);
	CHECK(chk_ssh_key("ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTY me@host", m,
			  sizeof(m)) != 0);
	CHECK(chk_ssh_key("ssh-ed25519 short", m, sizeof(m)) != 0);
	CHECK(chk_ssh_key("ssh-ed25519 AAAAC3Nz!aC1lZDI1NTE5AAAA", m, sizeof(m)) != 0);
	CHECK(sds_mode_value("1000base-x") == 1 && sds_mode_value("sgmii-mac") == 3 &&
	      sds_mode_value("sgmii-force") == 7 && sds_mode_value("hsgmii") == -1);
	/* 4 (forced 2.5G) only inside auto; auto boots in 0, what stock
	 * 2IY3's runlansds.sh writes before boa searches; 2, 5, 6 neutral */
	CHECK(sds_mode_value("2500-force") == -1 && sds_mode_value("auto") == 0 &&
	      sds_mode_value("mode4") == -1 && sds_mode_value("mode2") == 2 &&
	      sds_mode_value("mode5") == 5);
	CHECK(sds_auto_cycle[0] == 1 && sds_auto_cycle[1] == 3 && sds_auto_cycle[2] == 4 &&
	      sds_auto_cycle[3] == 7);
	CHECK(chk_port_remap("00,01,00,00", m, sizeof(m)) == 0);
	CHECK(chk_port_remap("0a,FF,00,00", m, sizeof(m)) == 0);
	CHECK(chk_port_remap("00,01,00", m, sizeof(m)) != 0);
	CHECK(chk_port_remap("00:01:00:00", m, sizeof(m)) != 0);
	CHECK(chk_port_remap("00,01,00,0g", m, sizeof(m)) != 0);
	CHECK(chk_feature_opt("bdp:00000080=3", m, sizeof(m)) == 0);
	CHECK(chk_feature_opt("me:00100000=c", m, sizeof(m)) == 0);
	CHECK(chk_feature_opt("mc:00000400=ffffffff", m, sizeof(m)) == 0);
	CHECK(chk_feature_opt("rdp:00000020=", m, sizeof(m)) != 0);
	CHECK(chk_feature_opt("xx:00000020=1", m, sizeof(m)) != 0);
	CHECK(chk_feature_opt("bdp:0080=3", m, sizeof(m)) != 0);
	CHECK(chk_feature_opt("bdp:00000080=123456789", m, sizeof(m)) != 0);
	CHECK(chk_feature_opt("bdp:00000080=3g", m, sizeof(m)) != 0);
	CHECK(chk_feature_opt("bdp00000080=3", m, sizeof(m)) != 0);
	CHECK(chk_mib_line("! 277 65280 0x01 0x0ccc", m, sizeof(m)) == 0);
	CHECK(chk_mib_line("277 0x0100 1 2 3", m, sizeof(m)) == 0);
	CHECK(chk_mib_line("!^ 277 1", m, sizeof(m)) == 0);
	CHECK(chk_mib_line("277", m, sizeof(m)) != 0);
	CHECK(chk_mib_line("!277 1 2", m, sizeof(m)) != 0); /* the flags are a token of their own */
	CHECK(chk_mib_line("ME 277 1", m, sizeof(m)) != 0);
	CHECK(chk_mib_line("277 0xzz 1", m, sizeof(m)) != 0);
	CHECK(chk_mib_line("277 1\t2", m, sizeof(m)) != 0); /* printable only */
	CHECK(chk_mib_line("", m, sizeof(m)) != 0);
}

static void test_omci_files(void)
{
	static char buf[4096];
	char err[200];
	size_t n;

	cfg_init(&c1);
	n = omci_render_opt(&c1, buf, sizeof(buf));
	CHECK(n == strlen(buf));
	/* the stock file's two lines, in its format */
	CHECK(strstr(buf, "\n0 00000080 3\n3 00100000 c\n") != NULL);
	CHECK(set1(&c1, "omci.feature_options", "[\"rdp:00000020=2\", \"mc:00000400=3\"]", err,
		   sizeof(err)) == 0);
	omci_render_opt(&c1, buf, sizeof(buf));
	CHECK(strstr(buf, "\n1 00000020 2\n2 00000400 3\n") != NULL);
	CHECK(strstr(buf, "00000080") == NULL);
	CHECK(omci_render_opt(&c1, buf, 40) == (size_t)-1);

	/* no extra lines: the image file unchanged */
	strcpy(buf, "a\nb");
	CHECK(omci_render_mib(&c1, buf, 3, sizeof(buf)) == 3 && !strcmp(buf, "a\nb"));
	CHECK(set1(&c1, "omci.mib_cfg", "[\"277 65280 0x01\", \"! 277 65281 0x02\"]", err,
		   sizeof(err)) == 0);
	strcpy(buf, "a\nb");
	n = omci_render_mib(&c1, buf, 3, sizeof(buf));
	CHECK(n == strlen(buf));
	CHECK_STR(buf,
		  "a\nb\n# odi: omci.mib_cfg from odi.toml\n277 65280 0x01\n! 277 65281 0x02\n");
	strcpy(buf, "a\n");
	CHECK(omci_render_mib(&c1, buf, 2, 20) == (size_t)-1);
	CHECK(omci_render_mib(&c1, buf, 20, 20) == (size_t)-1);
	CHECK(set1(&c1, "omci.mib_cfg", "[\"not a line\"]", err, sizeof(err)) != 0);
	CHECK(strstr(err, "omci.mib_cfg[0]") != NULL);
}

static void test_cfg(void)
{
	static char text[CFG_FILE_MAX];
	char err[256], v[64];
	char lan[] = "lan", pon[] = "pon", *two[2];
	const char *file = "# a comment\n"
			   "[identity]\n"
			   "gpon_sn = \"ABCD12345678\"\n"
			   "[omci]\n"
			   "future_knob = 8   # unknown: kept\n"
			   "custom = { bdp = 200 }\n"
			   "[future]\n"
			   "list = [\"a\", \"b\"]\n";

	two[0] = lan;
	two[1] = pon;
	CHECK(cfg_load_text(&c1, file, strlen(file), "odi.toml", NULL, err, sizeof(err)) == 0);
	CHECK_STR(cfg_str(&c1, K("identity.gpon_sn")), "ABCD12345678");
	CHECK(cfg_int(&c1, K("omci.custom.bdp")) == 200);
	CHECK(cfg_int(&c1, K("omci.custom.me")) == 36928); /* default */
	CHECK(!cfg_is_set(&c1, K("omci.custom.me")));
	CHECK(c1.nunk == 2);
	CHECK(cfg_write(&c1, text, sizeof(text)) != (size_t)-1);
	CHECK_STR(text, "# odi configuration: change it with `odi set`, see docs/odi-toml.md\n"
			"\n[identity]\ngpon_sn = \"ABCD12345678\"\n"
			"\n[omci.custom]\nbdp = 200\n"
			"\n[omci]\nfuture_knob = 8\n"
			"\n[future]\nlist = [\"a\", \"b\"]\n");
	CHECK(cfg_load_text(&c2, text, strlen(text), "again", NULL, err, sizeof(err)) == 0);
	CHECK(cfg_unknown_equal(&c1, &c2));

	/* Load errors carry file name and line. */
	CHECK(cfg_load_text(&c2, "[vlan]\nvid = \"7\"\n", 17, "odi.toml", NULL, err, sizeof(err)) < 0);
	CHECK_STR(err, "odi.toml:2: vlan.vid: expected an integer");
	CHECK(cfg_load_text(&c2, "[vlan]\nvid = 5000\n", 18, "f", NULL, err, sizeof(err)) < 0);
	CHECK_STR(err, "f:2: vlan.vid: 5000 is out of range 0..4094");
	CHECK(cfg_load_text(&c2, "[vlan]\nmode = \"tagged\"\n", 22, "f", NULL, err, sizeof(err)) < 0);
	CHECK(strstr(err, "f:2: vlan.mode: \"tagged\" is not one of: auto, pvid") != NULL);
	CHECK(cfg_load_text(&c2, "vlan.vid = 1\n[vlan]\nvid = 2\n", 27, "f", NULL, err,
			    sizeof(err)) < 0);
	CHECK_STR(err, "f:3: vlan.vid is defined twice");
	CHECK(cfg_load_text(&c2, "[vlan]\nvid.x = 2\n", 17, "f", NULL, err, sizeof(err)) < 0);
	CHECK(strstr(err, "conflicts with vlan.vid") != NULL);
	CHECK(cfg_load_text(&c2, "[switch]\nstorm_control = 5\n", 27, "f", NULL, err, sizeof(err)) <
	      0);
	CHECK(strstr(err, "conflicts with") != NULL);
	CHECK(cfg_load_text(&c2, "[omci]\nsw_version = [\"a\"]\n", 26, "f", NULL, err, sizeof(err)) <
	      0);
	CHECK(strstr(err, "needs exactly 2 items") != NULL);

	/* Command-line values. */
	cfg_init(&c2);
	CHECK(set1(&c2, "vlan.vid", "0x10", err, sizeof(err)) == 0 &&
	      cfg_int(&c2, K("vlan.vid")) == 16);
	CHECK(set1(&c2, "vlan.vid", "abc", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "pon.cdr_reset", "yes", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "pon.cdr_reset", "false", err, sizeof(err)) == 0 &&
	      !cfg_int(&c2, K("pon.cdr_reset")));
	CHECK(set1(&c2, "identity.loid", "has space", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "identity.loid", "0123456789012345678901234", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "switch.storm_control.ports", "[\"pon\"]", err, sizeof(err)) == 0);
	CHECK(cfg_list_n(&c2, K("switch.storm_control.ports")) == 1);
	CHECK(cfg_set_args(&c2, K("switch.storm_control.ports"), 2, two, err, sizeof(err)) == 0);
	CHECK_STR(cfg_list_item(&c2, K("switch.storm_control.ports"), 1), "pon");
	CHECK(set1(&c2, "switch.storm_control.ports", "cpu", err, sizeof(err)) != 0);
	/* PLOAM: 20 hex digits, or up to 10 characters; nothing between */
	CHECK(set1(&c2, "identity.ploam_password", "0123456789abcdefABCD", err, sizeof(err)) == 0);
	CHECK(set1(&c2, "identity.ploam_password", "dummypass1", err, sizeof(err)) == 0);
	CHECK(set1(&c2, "identity.ploam_password", "dummypass12", err, sizeof(err)) != 0);
	CHECK(strstr(err, "20 hex digits") != NULL);
	CHECK(set1(&c2, "identity.ploam_password", "0123456789abcdefABCX", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "identity.ploam_password", "0123456789abcdefABCD0", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "identity.ploam_password", "dummy pw", err, sizeof(err)) != 0);
	/* omci_app -f always takes a decimal mask */
	CHECK(set1(&c2, "omci.log_mask", "", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "omci.log_mask", "0xff", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "omci.log_mask", "4294967296", err, sizeof(err)) != 0);
	CHECK(set1(&c2, "omci.log_mask", "4294967295", err, sizeof(err)) == 0);
	CHECK(set1(&c2, "identity.ploam_password", "secret123", err, sizeof(err)) == 0);
	cfg_fmt(&c2, K("identity.ploam_password"), 0, v, sizeof(v));
	CHECK_STR(v, "(set, hidden)");
	cfg_fmt(&c2, K("identity.ploam_password"), 1, v, sizeof(v));
	CHECK_STR(v, "\"secret123\"");
	cfg_unset(&c2, K("vlan.vid"));
	CHECK(!cfg_is_set(&c2, K("vlan.vid")) && cfg_int(&c2, K("vlan.vid")) == 0);

	/* Repeated sets don't run out of pool (compaction). */
	{
		int i, ok = 1;
		char key[600];

		memset(key, 0, sizeof(key));
		snprintf(key, sizeof(key), "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAI");
		memset(key + strlen(key), 'A', 500);
		for (i = 0; i < 200 && ok; i++)
			ok = set1(&c2, "ssh.authorized_keys", key, err, sizeof(err)) == 0;
		CHECK(ok);
		CHECK(c2.used < CFG_POOL);
		CHECK_STR(cfg_str(&c2, K("identity.ploam_password")), "secret123");
	}

	/* Cross-key validation. */
	cfg_init(&c2);
	CHECK(cfg_validate(&c2, err, sizeof(err)) == 0);
	set1(&c2, "vlan.mode", "pvid", err, sizeof(err));
	CHECK(cfg_validate(&c2, err, sizeof(err)) != 0);
	set1(&c2, "vlan.vid", "100", err, sizeof(err));
	CHECK(cfg_validate(&c2, err, sizeof(err)) == 0);
	set1(&c2, "identity.mac", "02:11:22:33:44:55", err, sizeof(err));
	CHECK(cfg_validate(&c2, err, sizeof(err)) != 0); /* mac_key still auto */
	set1(&c2, "identity.mac_key", "0123abcd", err, sizeof(err));
	CHECK(cfg_validate(&c2, err, sizeof(err)) == 0);
	set1(&c2, "management.gateway", "10.9.9.9", err, sizeof(err));
	CHECK(cfg_validate(&c2, err, sizeof(err)) != 0);
	set1(&c2, "management.gateway", "192.168.1.254", err, sizeof(err));
	CHECK(cfg_validate(&c2, err, sizeof(err)) == 0);
}

/* ---- plan ---- */

static void test_plan(void)
{
	struct plan p;
	char err[200];

	cfg_init(&c1);
	cfg_init(&c2);
	plan_build(&c1, &c2, &p);
	CHECK(p.n == 0 && !p.unknown && !p.backends);
	/* Setting a key to its default is not a change. */
	set1(&c2, "switch.max_frame", "1536", err, sizeof(err));
	plan_build(&c1, &c2, &p);
	CHECK(p.n == 0);

	set1(&c2, "switch.storm_control.broadcast", "500", err, sizeof(err));
	set1(&c2, "switch.storm_control.unit", "kbps", err, sizeof(err));
	plan_build(&c1, &c2, &p);
	CHECK(p.n == 2 && p.backends == 1u << BK_STORM && !p.reboot && !p.confirm);

	/* omci keys, omci.debug too: the next boot, never a live restart */
	set1(&c2, "omci.debug", "dbg", err, sizeof(err));
	plan_build(&c1, &c2, &p);
	CHECK(p.reboot && !p.confirm && (p.backends & (1u << BK_OMCI)));

	cfg_init(&c2);
	set1(&c2, "management.address", "10.0.2.1/24", err, sizeof(err));
	plan_build(&c1, &c2, &p);
	CHECK(p.confirm && !p.reboot && (p.backends & (1u << BK_MGMT)));

	cfg_init(&c2);
	set1(&c2, "host.sds_mode", "1000base-x", err, sizeof(err));
	plan_build(&c1, &c2, &p);
	CHECK(p.reboot && p.confirm && !p.mac);

	cfg_init(&c2);
	set1(&c2, "identity.mac", "02:11:22:33:44:55", err, sizeof(err));
	set1(&c2, "identity.mac_key", "0123abcd", err, sizeof(err));
	plan_build(&c1, &c2, &p);
	CHECK(p.mac && p.confirm && p.reboot && p.n == 2);

	cfg_init(&c2);
	set1(&c2, "system.watchdog", "false", err, sizeof(err));
	plan_build(&c1, &c2, &p);
	CHECK(p.reboot && !p.confirm);

	CHECK(cfg_load_text(&c2, "[x]\ny = 1\n", 10, "f", NULL, err, sizeof(err)) == 0);
	plan_build(&c1, &c2, &p);
	CHECK(p.n == 0 && p.unknown);
}

/* ---- omci_app argv ---- */

static const char *joined(const struct omci_argv *a)
{
	static char b[600];
	size_t o = 0;
	int i;

	b[0] = 0;
	for (i = 0; i < a->argc; i++)
		o += (size_t)snprintf(b + o, sizeof(b) - o, "%s%s", i ? " " : "", a->argv[i]);
	return b;
}

static void test_argv(void)
{
	struct omci_argv a;
	char err[200];

	cfg_init(&c1);
	CHECK(omci_build_argv(&c1, &a, err, sizeof(err)) != 0);
	CHECK(strstr(err, "gpon_sn") != NULL);
	set1(&c1, "identity.gpon_sn", "ABCD12345678", err, sizeof(err));
	CHECK(omci_build_argv(&c1, &a, err, sizeof(err)) == 0);
	/* The defaults give exactly what stock runomci.sh renders from the
	 * configd program defaults (OMCI_LOGFILE 0 mask 0, OMCI_DBGLVL 0 =
	 * err, OMCI_VEIP_SLOT_ID 255). */
	CHECK_STR(
	    joined(&a),
	    "/bin/omci_app -s ABCD12345678 -f off 0 -m disable -d err -t bridge "
	    "-cb 136 -cr 0 -cmc 0 -cme 36928 -iot_vt 0 -iot_vm 255 -iot_vid 65535 -iot_pri 255 "
	    "-slot_veip 255 -voice_vendor 0 -pon_mac_filter_mc 0");
	CHECK(a.argv[a.argc] == NULL);

	set1(&c1, "identity.ploam_password", "pw", err, sizeof(err));
	set1(&c1, "identity.loid", "user", err, sizeof(err));
	set1(&c1, "identity.loid_password", "lpw", err, sizeof(err));
	set1(&c1, "omci.log", "both", err, sizeof(err));
	CHECK(set1(&c1, "omci.log_mask", "255", err, sizeof(err)) == 0);
	set1(&c1, "omci.debug", "warn", err, sizeof(err));
	set1(&c1, "omci.veip_slot", "3", err, sizeof(err));
	set1(&c1, "omci.mac_filter_mc", "true", err, sizeof(err));
	set1(&c1, "vlan.mode", "pvid", err, sizeof(err));
	set1(&c1, "vlan.vid", "100", err, sizeof(err));
	set1(&c1, "vlan.priority", "5", err, sizeof(err));
	CHECK(omci_build_argv(&c1, &a, err, sizeof(err)) == 0);
	CHECK_STR(joined(&a),
		  "/bin/omci_app -s ABCD12345678 -f both 255 -m disable -d warn -t bridge "
		  "-p 70770000000000000000 -l user -w lpw -cb 136 -cr 0 -cmc 0 -cme 36928 "
		  "-iot_vt 1 -iot_vm 1 -iot_vid 100 -iot_pri 5 -slot_veip 3 "
		  "-voice_vendor 0 -pon_mac_filter_mc 1");
	/* omci_app hex-decodes -p: 20 hex digits as they are, a shorter
	 * password hex-encoded and 00-padded, as boa's ASCII format */
	set1(&c1, "identity.ploam_password", "0123456789abcdefABCD", err, sizeof(err));
	CHECK(omci_build_argv(&c1, &a, err, sizeof(err)) == 0);
	CHECK(strstr(joined(&a), " -p 0123456789abcdefABCD -l ") != NULL);
	set1(&c1, "identity.ploam_password", "dummypass1", err, sizeof(err));
	CHECK(omci_build_argv(&c1, &a, err, sizeof(err)) == 0);
	CHECK(strstr(joined(&a), " -p 64756d6d797061737331 -l ") != NULL);
	{
		char hx[OMCI_PLOAM_HEX + 1];

		CHECK(omci_ploam_from_stock("", hx) == 0 && !strcmp(hx, ""));
		CHECK(omci_ploam_from_stock("0a1b", hx) == 0);
		CHECK_STR(hx, "0a1b0000000000000000");
		CHECK(omci_ploam_from_stock("0a1", hx) == 0); /* odd digit ignored */
		CHECK_STR(hx, "0a000000000000000000");
		CHECK(omci_ploam_from_stock("0123456789abcdefABCD", hx) == 0);
		CHECK_STR(hx, "0123456789abcdefABCD");
		CHECK(omci_ploam_from_stock("0123456789abcdefABCD012", hx) == 0); /* 11 bytes */
		CHECK_STR(hx, "0123456789abcdefABCD");
		CHECK(omci_ploam_from_stock("0123456789abcdefABCD0123", hx) != 0); /* 12 */
		CHECK(omci_ploam_from_stock("plm", hx) != 0);
	}

	/* manual transparent (-iot_vm 0) is not offered */
	CHECK(set1(&c1, "vlan.mode", "transparent", err, sizeof(err)) != 0);
	CHECK(strstr(err, "is not one of: auto, pvid") != NULL);
}

/* ---- confirm state machine ---- */

static void test_confirm(void)
{
	struct cstate s;
	unsigned a;

	memset(&s, 0, sizeof(s));
	CHECK(confirm_step(&s, CE_APPLY, 100, 0, 0) == 0 && s.st == CS_IDLE); /* plain apply */
	CHECK(confirm_step(&s, CE_CONFIRM, 100, 0, 0) == CA_REFUSE);
	CHECK(confirm_step(&s, CE_ROLLBACK, 100, 0, 0) == CA_REFUSE);
	CHECK(confirm_step(&s, CE_TICK, 1000, 0, 0) == 0);
	CHECK(confirm_step(&s, CE_BOOT, 1, 0, 0) == 0);

	/* live apply, confirmed */
	a = confirm_step(&s, CE_APPLY, 100, 300, 0);
	CHECK(a == (CA_SAVE_POINT | CA_START_TIMER) && s.st == CS_ARMED && s.deadline == 400);
	CHECK(confirm_step(&s, CE_APPLY, 101, 300, 0) == CA_REFUSE);
	CHECK(confirm_step(&s, CE_TICK, 399, 0, 0) == 0 && s.st == CS_ARMED);
	CHECK(confirm_step(&s, CE_CONFIRM, 200, 0, 0) == CA_DROP_POINT && s.st == CS_IDLE);

	/* live apply, expires */
	confirm_step(&s, CE_APPLY, 100, 300, 0);
	CHECK(confirm_step(&s, CE_TICK, 400, 0, 0) == (CA_RESTORE_APPLIED | CA_DROP_POINT));
	CHECK(s.st == CS_IDLE);

	/* live apply, manual rollback */
	confirm_step(&s, CE_APPLY, 100, 300, 0);
	CHECK(confirm_step(&s, CE_ROLLBACK, 150, 0, 0) == (CA_RESTORE_APPLIED | CA_DROP_POINT));

	/* live apply, then a reboot: nothing to restore */
	confirm_step(&s, CE_APPLY, 100, 300, 0);
	CHECK(confirm_step(&s, CE_BOOT, 5, 0, 0) == CA_DROP_POINT && s.st == CS_IDLE);

	/* reboot-class apply, expires before the reboot */
	confirm_step(&s, CE_APPLY, 100, 300, 1);
	CHECK(confirm_step(&s, CE_TICK, 500, 0, 0) ==
	      (CA_RESTORE_APPLIED | CA_RESTORE_STARTUP | CA_DROP_POINT));

	/* reboot-class apply, reboot, confirmed in the trial */
	confirm_step(&s, CE_APPLY, 100, 300, 1);
	{
		unsigned id = s.id;

		CHECK(confirm_step(&s, CE_BOOT, 20, 0, 0) == CA_START_TIMER);
		CHECK(s.st == CS_TRIAL && s.deadline == 320 && s.id != id);
	}
	CHECK(confirm_step(&s, CE_CONFIRM, 30, 0, 0) == CA_DROP_POINT && s.st == CS_IDLE);

	/* trial expires: old startup back, reboot */
	confirm_step(&s, CE_APPLY, 100, 300, 1);
	confirm_step(&s, CE_BOOT, 20, 0, 0);
	CHECK(confirm_step(&s, CE_TICK, 319, 0, 0) == 0);
	CHECK(confirm_step(&s, CE_TICK, 320, 0, 0) ==
	      (CA_RESTORE_STARTUP | CA_REBOOT | CA_DROP_POINT));

	/* trial, power cycled before confirming: restore at boot */
	confirm_step(&s, CE_APPLY, 100, 300, 1);
	confirm_step(&s, CE_BOOT, 20, 0, 0);
	CHECK(confirm_step(&s, CE_BOOT, 20, 0, 0) == (CA_RESTORE_STARTUP | CA_DROP_POINT));
	CHECK(s.st == CS_IDLE);

	/* MAC check: only in a trial after a MAC change */
	confirm_step(&s, CE_APPLY, 100, 300, 1);
	s.mac = 1;
	CHECK(confirm_omci_check(&s, 0) == 0 && s.misses == 0); /* armed: old omci_app */
	confirm_step(&s, CE_BOOT, 20, 0, 0);
	CHECK(confirm_omci_check(&s, 0) == 0 && s.misses == 1);
	CHECK(confirm_omci_check(&s, 1) == 0 && s.misses == 0);
	CHECK(confirm_omci_check(&s, 0) == 0);
	CHECK(confirm_omci_check(&s, 0) == 0);
	CHECK(confirm_omci_check(&s, 0) == (CA_RESTORE_STARTUP | CA_REBOOT | CA_DROP_POINT));
	CHECK(s.st == CS_IDLE);
	/* without a MAC change, omci_app going away is not a MAC failure */
	confirm_step(&s, CE_APPLY, 100, 300, 1);
	confirm_step(&s, CE_BOOT, 20, 0, 0);
	CHECK(confirm_omci_check(&s, 0) == 0 && confirm_omci_check(&s, 0) == 0 &&
	      confirm_omci_check(&s, 0) == 0 && s.st == CS_TRIAL);

	CHECK(confirm_parse_time("5m") == 300);
	CHECK(confirm_parse_time("90s") == 90);
	CHECK(confirm_parse_time("120") == 120);
	CHECK(confirm_parse_time("1h") == 3600);
	CHECK(confirm_parse_time("10") == -1);
	CHECK(confirm_parse_time("2d") == -1);
	CHECK(confirm_parse_time("-5m") == -1);
	CHECK(confirm_parse_time("25h") == -1);
}

/* ---- RTDRV encoders/decoders against the disassembly ---- */

struct word {
	unsigned off;
	uint32_t v;
};

/* buf must be all zero except the listed big-endian words. */
static int buf_is(const uint8_t *buf, unsigned len, const struct word *w, int n)
{
	uint8_t want[RT_BUF_MAX];
	int i;

	memset(want, 0, sizeof(want));
	for (i = 0; i < n; i++)
		rt_put32(want + w[i].off, w[i].v);
	if (memcmp(buf, want, len)) {
		unsigned o;

		for (o = 0; o < len; o++)
			if (buf[o] != want[o])
				fprintf(stderr, "  byte 0x%x: got %02x want %02x\n", o, buf[o],
					want[o]);
		return 0;
	}
	return 1;
}

#define BUF_IS(buf, call, ...)                                                                 \
	do {                                                                                   \
		static const struct word w_[] = { __VA_ARGS__ };                               \
		CHECK(buf_is(buf, rt_calls[call].len, w_, (int)(sizeof(w_) / sizeof(w_[0])))); \
	} while (0)

/* A transport that records the last call and answers the RG index. */
static struct {
	int opt, gets, sets;
	unsigned len;
	uint8_t in[RT_BUF_MAX];
} rgio;

static int rgio_get(void *ctx, int opt, void *buf, unsigned len)
{
	(void)ctx;
	rgio.gets++;
	rgio.opt = opt;
	rgio.len = len;
	memcpy(rgio.in, buf, len);
	if (opt == 13220) /* librtk hands the index back from @0x48 */
		rt_put32((uint8_t *)buf + 0x48, 5);
	return 0;
}

static int rgio_set(void *ctx, int opt, const void *buf, unsigned len)
{
	(void)ctx;
	(void)opt;
	(void)buf;
	(void)len;
	rgio.sets++;
	return 0;
}

/* struct rt_rg_lan has padding after gmac: compare field by field. */
static int rg_lan_eq(const struct rt_rg_lan *a, const struct rt_rg_lan *b)
{
	return a->ip_version == b->ip_version && !memcmp(a->gmac, b->gmac, 6) && a->ip == b->ip &&
	       a->mask == b->mask && !memcmp(a->ipv6, b->ipv6, 16) &&
	       a->ipv6_prefix == b->ipv6_prefix && a->port_mask == b->port_mask &&
	       a->untag_mask == b->untag_mask && a->vlan == b->vlan &&
	       a->vlan_pri_enable == b->vlan_pri_enable && a->vlan_pri == b->vlan_pri &&
	       a->mtu == b->mtu && a->ivl == b->ivl && a->replace_subnet == b->replace_subnet;
}

/* The RG calls odi init makes, against libmib's Init_rg_api,
 * Init_RG_ELan and RTK_RG_gatewayService_add and the librtk wrappers
 * (2IY3): rtdrv.c and boot.c give the addresses. */
static void test_rtdrv_rg(void)
{
	static const struct rt_rg_init stock = { 1, 1, 1, 0, 4001, 4002, 4000, 4005, 4012 };
	static const uint8_t mac[6] = { 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0x01 };
	struct rtio_rw io = { { NULL, rgio_get }, rgio_set };
	uint8_t b[RT_BUF_MAX];
	struct rt_rg_init ri;
	struct rt_rg_lan l, l2;

	/* every rtk_rg_* call is a getsockopt in and out ('r') */
	CHECK(rt_calls[RT_RG_INIT_SET].opt == 13219 && rt_calls[RT_RG_INIT_SET].len == 156 &&
	      rt_calls[RT_RG_INIT_SET].dir == 'r');
	CHECK(rt_calls[RT_RG_LAN_ADD].opt == 13220 && rt_calls[RT_RG_LAN_ADD].len == 76 &&
	      rt_calls[RT_RG_LAN_ADD].dir == 'r');
	CHECK(rt_calls[RT_RG_GWSVC_ADD].opt == 13308 && rt_calls[RT_RG_GWSVC_ADD].len == 16 &&
	      rt_calls[RT_RG_GWSVC_ADD].dir == 'r');
	CHECK(RT_RG_LAN_CONF == 72 && RT_RG_INTF_LANCONF == 0x24);

	/* initParam: word 0 is igmpSnooping 31:30, macBasedTag 29,
	 * wanPortGponMode 28, ivlMulticast 27; then the five VLANs */
	memset(b, 0xee, sizeof(b));
	rt_enc_rg_init(b, &stock);
	BUF_IS(b, RT_RG_INIT_SET, { 0, 0x70000000 }, { 4, 4001 }, { 8, 4002 }, { 0xc, 4000 },
	       { 0x10, 4005 }, { 0x14, 4012 });
	{
		static const struct rt_rg_init all = { 3, 1, 1, 1, 1, 2, 3, 4, 5 };

		rt_enc_rg_init(b, &all);
		BUF_IS(b, RT_RG_INIT_SET, { 0, 0xf8000000 }, { 4, 1 }, { 8, 2 }, { 0xc, 3 },
		       { 0x10, 4 }, { 0x14, 5 });
		rt_dec_rg_init(b, &ri);
		CHECK(!memcmp(&ri, &all, sizeof(ri)));
	}
	rt_enc_rg_init(b, &stock);
	rt_dec_rg_init(b, &ri);
	CHECK(!memcmp(&ri, &stock, sizeof(ri)));

	/* lanIntfConf: 72 bytes, the index @0x48 */
	memset(&l, 0, sizeof(l));
	l.ip_version = 2;
	memcpy(l.gmac, mac, 6);
	l.ip = 0xc0a80101;
	l.mask = 0xffffff00;
	l.port_mask = 0x19;
	l.untag_mask = 0x01;
	l.vlan = 4009;
	l.vlan_pri = -1;
	l.mtu = 1500;
	memset(b, 0xee, sizeof(b));
	rt_enc_rg_lan(b, &l, -1);
	BUF_IS(b, RT_RG_LAN_ADD, { 0, 2 }, { 4, 0x02aabbcc }, { 8, 0xdd010000 },
	       { 0xc, 0xc0a80101 }, { 0x10, 0xffffff00 }, { 0x28, 0x19 }, { 0x2c, 1 },
	       { 0x30, 4009 }, { 0x38, 0xffffffff }, { 0x3c, 1500 }, { 0x48, 0xffffffff });
	rt_dec_rg_lan(b, &l2);
	CHECK(rg_lan_eq(&l, &l2) && rt_dec_rg_lan_idx(b) == -1);
	/* the fields stock leaves 0, each at its own offset */
	{
		static const uint8_t v6[16] = { 0x20, 0x01, 0x0d, 0xb8, [15] = 1 };

		memset(&l, 0, sizeof(l));
		memcpy(l.ipv6, v6, 16);
		l.ipv6_prefix = 64;
		l.vlan_pri_enable = 1;
		l.ivl = 1;
		l.replace_subnet = 1;
		rt_enc_rg_lan(b, &l, 3);
		BUF_IS(b, RT_RG_LAN_ADD, { 0x14, 0x20010db8 }, { 0x20, 1 }, { 0x24, 64 },
		       { 0x34, 1 }, { 0x40, 1 }, { 0x44, 1 }, { 0x48, 3 });
		rt_dec_rg_lan(b, &l2);
		CHECK(rg_lan_eq(&l, &l2) && rt_dec_rg_lan_idx(b) == 3);
	}

	/* gatewayServicePortRegister: valid @0, u16 port @4, type @8 */
	memset(b, 0xee, sizeof(b));
	rt_enc_rg_gwsvc(b, 53, 1);
	BUF_IS(b, RT_RG_GWSVC_ADD, { 0, 1 }, { 4, 0x00350000 }, { 8, 1 });
	rt_enc_rg_gwsvc(b, 0x1234, 2);
	BUF_IS(b, RT_RG_GWSVC_ADD, { 0, 1 }, { 4, 0x12340000 }, { 8, 2 });

	/* aclFilterAndQos_add: 416 bytes + index @0x1a0 = 424; every field
	 * at its own offset (the bits are boot.c's to choose) */
	CHECK(rt_calls[RT_RG_ACL_ADD].opt == 13250 && rt_calls[RT_RG_ACL_ADD].len == 424 &&
	      rt_calls[RT_RG_ACL_ADD].dir == 'r' && RT_RG_ACL_IDX == 0x1a0);
	CHECK(rt_calls[RT_RG_METER_SET].opt == 13253 && rt_calls[RT_RG_METER_SET].len == 12 &&
	      rt_calls[RT_RG_METER_SET].dir == 's');
	{
		struct rt_rg_acl a;
		static const uint8_t m[6] = { 1, 2, 3, 4, 5, 6 }, mm[6] = { 7, 8, 9, 10, 11, 12 };
		uint8_t v6[16], v6m[16];
		int i;

		for (i = 0; i < 16; i++) {
			v6[i] = (uint8_t)(0x10 + i);
			v6m[i] = (uint8_t)(0x30 + i);
		}
		memset(&a, 0, sizeof(a));
		a.fields_hi = 0x11111111;
		a.fields_lo = 0x22222222;
		a.weight = 400;
		a.port_mask = 5;
		a.ethertype = 0x86dd;
		memcpy(a.dmac, m, 6);
		a.sport_lo = 0x0102;
		a.sport_hi = 0x0304;
		a.dport_lo = 0x0506;
		a.dport_hi = 0x0708;
		memcpy(a.dip6, v6, 16);
		a.ipv4_tagif = 0x0a0b;
		a.ipv6_tagif = 0x0c0d;
		memcpy(a.dmac_mask, mm, 6);
		a.ethertype_mask = 0xffff;
		memcpy(a.dip6_mask, v6m, 16);
		a.action = 3;
		a.qos_actions = 0xa0;
		a.share_meter = 14;
		a.priority = 7;
		memset(b, 0xee, sizeof(b));
		rt_enc_rg_acl(b, &a);
		/* dmac @0x6a..0x6f, dip6 @0xf6..0x105, dmac mask @0x11a..0x11f */
		BUF_IS(b, RT_RG_ACL_ADD, { 0, 0x11111111 }, { 4, 0x22222222 }, { 0xc, 400 },
		       { 0x10, 5 }, { 0x34, 0x86dd }, { 0x68, 0x0102 }, { 0x6c, 0x03040506 },
		       { 0xc0, 0x01020304 }, { 0xc4, 0x05060708 }, { 0xf4, 0x1011 },
		       { 0xf8, 0x12131415 }, { 0xfc, 0x16171819 }, { 0x100, 0x1a1b1c1d },
		       { 0x104, 0x1e1f0000 }, { 0x10c, 0x0a0b0c0d }, { 0x118, 0x0708 },
		       { 0x11c, 0x090a0b0c }, { 0x124, 0xffff }, { 0x140, 0x30313233 },
		       { 0x144, 0x34353637 }, { 0x148, 0x38393a3b }, { 0x14c, 0x3c3d3e3f },
		       { 0x154, 3 }, { 0x158, 0xa0 }, { 0x160, 0x0e000007 });
		/* the find answers the same struct: decoded field for field */
		{
			struct rt_rg_acl d;

			rt_dec_rg_acl(b, &d);
			CHECK(d.fields_hi == a.fields_hi && d.fields_lo == a.fields_lo &&
			      d.weight == a.weight && d.port_mask == a.port_mask &&
			      d.ethertype == a.ethertype && !memcmp(d.dmac, a.dmac, 6) &&
			      d.sport_lo == a.sport_lo && d.sport_hi == a.sport_hi &&
			      d.dport_lo == a.dport_lo && d.dport_hi == a.dport_hi &&
			      !memcmp(d.dip6, a.dip6, 16) && d.ipv4_tagif == a.ipv4_tagif &&
			      d.ipv6_tagif == a.ipv6_tagif && !memcmp(d.dmac_mask, a.dmac_mask, 6) &&
			      d.ethertype_mask == a.ethertype_mask &&
			      !memcmp(d.dip6_mask, a.dip6_mask, 16) && d.action == a.action &&
			      d.qos_actions == a.qos_actions && d.share_meter == a.share_meter &&
			      d.priority == a.priority);
		}
	}
	/* aclFilterAndQos_find: the index in and out @0x1a0 */
	memset(b, 0xee, sizeof(b));
	rt_enc_rg_acl_find(b, 3);
	BUF_IS(b, RT_RG_ACL_FIND, { 0x1a0, 3 });
	rt_put32(b + 0x1a0, 9);
	CHECK(rt_dec_rg_acl_idx(b) == 9);
	memset(b, 0xee, sizeof(b));
	rt_enc_rg_meter(b, 14, 80, 1);
	BUF_IS(b, RT_RG_METER_SET, { 0, 14 }, { 4, 80 }, { 8, 1 });

	/* intfInfo_find: the index in and out @0x188 */
	memset(b, 0xee, sizeof(b));
	rt_enc_rg_intf_find(b, 2);
	BUF_IS(b, RT_RG_INTF_FIND, { 0x188, 2 });
	rt_put32(b + 0x188, 0xffffffff);
	CHECK(rt_dec_rg_intf_idx(b) == -1);

	/* interface_del: a set, 13219 (initParam_set's number on the get
	 * side), the index alone */
	CHECK(rt_calls[RT_RG_INTF_DEL].opt == 13219 && rt_calls[RT_RG_INTF_DEL].len == 4 &&
	      rt_calls[RT_RG_INTF_DEL].dir == 's');
	memset(b, 0xee, sizeof(b));
	rt_enc_rg_intf_del(b, 3);
	BUF_IS(b, RT_RG_INTF_DEL, { 0, 3 });

	/* an 'r' call goes out as a getsockopt with the whole struct and
	 * comes back with it; the get and set paths refuse it, and it
	 * refuses a get or a set */
	memset(&rgio, 0, sizeof(rgio));
	rt_enc_rg_lan(b, &l, -1);
	CHECK(rt_do_rg(&io, RT_RG_LAN_ADD, b) == 0);
	CHECK(rgio.gets == 1 && rgio.sets == 0 && rgio.opt == 13220 && rgio.len == 76);
	CHECK(rt_be32(rgio.in + 0x48) == 0xffffffff && rt_be32(rgio.in + 0x44) == 1);
	CHECK(rt_dec_rg_lan_idx(b) == 5);
	rt_enc_rg_init(b, &stock);
	CHECK(rt_do_rg(&io, RT_RG_INIT_SET, b) == 0 && rgio.opt == 13219 && rgio.len == 156);
	CHECK(rt_be32(rgio.in) == 0x70000000);
	rt_enc_rg_gwsvc(b, 123, 1);
	CHECK(rt_do_rg(&io, RT_RG_GWSVC_ADD, b) == 0 && rgio.opt == 13308 && rgio.len == 16);
	CHECK(rgio.gets == 3);
	CHECK(rt_do_get(&io.ro, RT_RG_LAN_ADD, b) == -22);
	CHECK(rt_do_set(&io, RT_RG_INIT_SET, b) == -22);
	CHECK(rt_do_rg(&io, RT_RG_INIT_GET, b) == -22);
	CHECK(rt_do_rg(&io, RT_STORM_PORT_SET, b) == -22);
	CHECK(rgio.gets == 3 && rgio.sets == 0);
}

/* The management pins' calls (pin.h), against the librtk wrappers and
 * diag's l2-table and acl commands (2IY3): rtdrv.c gives the addresses.
 * Not yet seen on a stick: each table entry says unverified. */
static void test_rtdrv_pin(void)
{
	static const enum rt_call calls[] = {
		RT_L2_ADDR_ADD,   RT_ACL_FIELD_ADD,   RT_ACL_ENTRY_ADD,  RT_ACL_ENTRY_DEL,
		RT_VLAN_PORT_SET, RT_PVID_SET,        RT_VLAN_EN_SET,    RT_ACL_ENTRY_GET,
		RT_ACL_STATE_GET, RT_VLAN_ACCEPT_GET, RT_VLAN_IGRFLT_GET
	};
	struct rt_l2_ucast u = { 0 }, ud;
	struct rt_acl_entry ad;
	uint8_t b[RT_BUF_MAX];
	unsigned k;

	CHECK(rt_calls[RT_L2_ADDR_ADD].opt == 10837 && rt_calls[RT_L2_ADDR_ADD].len == 516 &&
	      rt_calls[RT_L2_ADDR_ADD].dir == 's');
	CHECK(rt_calls[RT_ACL_FIELD_ADD].opt == 10222 && rt_calls[RT_ACL_ENTRY_ADD].opt == 10223 &&
	      rt_calls[RT_ACL_ENTRY_DEL].opt == 10224 && rt_calls[RT_ACL_ENTRY_GET].opt == 10221 &&
	      rt_calls[RT_ACL_ENTRY_ADD].len == 500 && rt_calls[RT_ACL_ENTRY_GET].dir == 'g');
	for (k = 0; k < sizeof(calls) / sizeof(calls[0]); k++)
		CHECK(!rt_calls[calls[k]].verified);

	/* br0's MAC static on the CPU port in VLAN 66, by VLAN */
	u.vid = 66;
	memcpy(u.mac, "\x02\xaa\xbb\xcc\xdd\x01", 6);
	u.fid = 2;
	u.port = RT_PORT_CPU;
	u.flags = RT_L2_STATIC | RT_L2_IVL;
	memset(b, 0xee, sizeof(b));
	rt_enc_l2_addr(b, RT_L2_ADDR_ADD, &u);
	BUF_IS(b, RT_L2_ADDR_ADD, { 0x140, 66 }, { 0x144, 0x02aabbcc }, { 0x148, 0xdd010000 },
	       { 0x14c, 2 }, { 0x154, 3 }, { 0x15c, 0x44 });
	rt_put32(b + 0x16c, 37);
	rt_dec_l2_addr(b, &ud);
	CHECK(ud.vid == 66 && !memcmp(ud.mac, u.mac, 6) && ud.fid == 2 && ud.port == 3 &&
	      ud.flags == 0x44 && ud.index == 37);

	/* an entry get's answer: the index and template are halfwords */
	memset(b, 0, sizeof(b));
	rt_put32(b + 0x30, 63u << 16);
	rt_put32(b + 0x78, 2u << 16);
	rt_put32(b + 0xb4, 1);
	rt_put32(b + 0xc8, 1);
	rt_put32(b + 0x100, 3);
	rt_put32(b + 0x104, 8);
	rt_put32(b + 0x12c, 1);
	rt_dec_acl(b, &ad);
	CHECK(ad.index == 63 && ad.tmpl == 2 && ad.ports == 1 && ad.fwd_en == 1 &&
	      ad.fwd_act == 3 && ad.fwd_ports == 8 && ad.valid == 1);
	memset(b, 0xee, sizeof(b));
	rt_enc_acl_get(b, 5);
	BUF_IS(b, RT_ACL_ENTRY_GET, { 0x30, 5u << 16 });
	memset(b, 0xee, sizeof(b));
	rt_enc_acl_state_get(b, 3);
	BUF_IS(b, RT_ACL_STATE_GET, { 0x15c, 3 });
	rt_put32(b + 0x164, 1);
	CHECK(rt_dec_acl_state(b) == 1);

	/* each port's VLAN ingress */
	memset(b, 0xee, sizeof(b));
	rt_enc_vlan_port_word(b, RT_VLAN_ACCEPT_GET, 3);
	BUF_IS(b, RT_VLAN_ACCEPT_GET, { 0x34, 3 });
	rt_put32(b + 0x38, 2);
	rt_put32(b + 0x2c, 1);
	CHECK(rt_dec_vlan_accept(b) == 2 && rt_dec_vlan_igrflt(b) == 1);
}

static void test_rtdrv(void)
{
	uint8_t b[RT_BUF_MAX];
	uint32_t x, y;
	char sn[13];
	double v;
	int k;

	/* option numbers and lengths: librtk.so wrappers */
	CHECK(rt_calls[RT_PON_STATUS].opt == 12519 && rt_calls[RT_PON_STATUS].len == 4);
	CHECK(rt_calls[RT_STAT_GET].opt == 11822 && rt_calls[RT_STAT_GET].len == 376);
	CHECK(rt_calls[RT_PVID_GET].opt == 12434 && rt_calls[RT_PVID_GET].len == 132);
	CHECK(rt_calls[RT_MAXPKT_SET].opt == 12127 && rt_calls[RT_MAXPKT_SET].len == 656);
	CHECK(rt_calls[RT_STORM_PORT_SET].opt == 12726 && rt_calls[RT_STORM_PORT_SET].dir == 's');
	CHECK(rt_calls[RT_DEVINFO].opt == 12119 && rt_calls[RT_DEVINFO].dir == 'g');
	CHECK(rt_calls[RT_RG_INIT_GET].opt == 13218 && rt_calls[RT_RG_INIT_GET].len == 156 &&
	      rt_calls[RT_RG_INIT_GET].dir == 'g');
	CHECK(rt_calls[RT_RG_INTF_FIND].opt == 13235 && rt_calls[RT_RG_INTF_FIND].len == 396 &&
	      rt_calls[RT_RG_INTF_FIND].dir == 'g');
	CHECK(rt_calls[RT_RG_ACL_FIND].opt == 13251 && rt_calls[RT_RG_ACL_FIND].len == 424 &&
	      rt_calls[RT_RG_ACL_FIND].dir == 'g');
	for (k = 0; k < RT_NCALLS; k++) {
		CHECK(rt_calls[k].len <= RT_BUF_MAX && rt_calls[k].name);
		/* verified from both sticks' binaries: the MAC table calls and
		 * the host link, the lookup-miss and PON LED writes */
		CHECK(rt_calls[k].verified == (k >= RT_L2_AGING_GET && k <= RT_L2_FLUSH_GET) +
						  (k >= RT_L2_AGING_SET && k <= RT_L2_FLUSH_SET) +
						  (k == RT_PORT_LINK_GET) + (k == RT_L2_LMISS_SET) +
						  (k == RT_PON_LED_SET));
	}

	memset(b, 0xee, sizeof(b));
	rt_enc_alarm(b, 3);
	BUF_IS(b, RT_ALARM, { 0, 3 });
	memset(b, 0xee, sizeof(b));
	rt_enc_link(b, 1);
	BUF_IS(b, RT_LINK, { 0x40, 1 });
	rt_enc_trcv(b, 6);
	BUF_IS(b, RT_TRCV, { 0x24, 6 });
	rt_enc_stat_get(b, 2, 17);
	BUF_IS(b, RT_STAT_GET, { 0, 2 }, { 0x20, 17 });
	rt_enc_stat_reset(b, 2);
	BUF_IS(b, RT_STAT_RESET, { 0, 2 });
	rt_enc_pvid_get(b, 2);
	BUF_IS(b, RT_PVID_GET, { 0x34, 2 });
	rt_enc_meter_get(b, 7);
	BUF_IS(b, RT_METER_GET, { 0x1c, 7 });
	rt_enc_meter_set(b, 7, 1000, 1);
	BUF_IS(b, RT_METER_SET, { 0x4, 1000 }, { 0x8, 1 }, { 0x1c, 7 });
	rt_enc_meter_mode_set(b, 7, 1);
	BUF_IS(b, RT_METER_MODE_SET, { 0x1c, 7 }, { 0x34, 1 });
	rt_enc_meter_mode_get(b, 6);
	BUF_IS(b, RT_METER_MODE_GET, { 0x1c, 6 });
	rt_enc_storm_port_set(b, 2, 3, 1);
	BUF_IS(b, RT_STORM_PORT_SET, { 0, 2 }, { 0xc, 1 }, { 0x18, 3 });
	rt_enc_storm_port_get(b, 2, 3);
	BUF_IS(b, RT_STORM_PORT_GET, { 0, 2 }, { 0x18, 3 });
	rt_enc_storm_idx_set(b, 0, 1, 7);
	BUF_IS(b, RT_STORM_IDX_SET, { 0x18, 1 }, { 0x1c, 7 });
	rt_enc_storm_idx_get(b, 2, 0);
	BUF_IS(b, RT_STORM_IDX_GET, { 0, 2 });
	rt_enc_maxpkt_set(b, 2, 1536);
	BUF_IS(b, RT_MAXPKT_SET, { 0x240, 2 }, { 0x24c, 1536 });
	rt_enc_maxpkt_get(b, 0);
	BUF_IS(b, RT_MAXPKT_GET, { 0x240, 0 });
	/* MAC table: both sticks' librtk.so, 516-byte buffers */
	CHECK(rt_calls[RT_L2_AGING_SET].opt == 10829 && rt_calls[RT_L2_AGING_GET].opt == 10830);
	CHECK(rt_calls[RT_L2_LIMIT_SET].opt == 10827 && rt_calls[RT_L2_LIMIT_GET].opt == 10828);
	CHECK(rt_calls[RT_L2_LIMACT_SET].opt == 10828 && rt_calls[RT_L2_LIMACT_GET].opt == 10829);
	CHECK(rt_calls[RT_L2_FLUSH_SET].opt == 10820 && rt_calls[RT_L2_FLUSH_GET].opt == 10819);
	for (k = RT_L2_AGING_GET; k <= RT_L2_FLUSH_GET; k++)
		CHECK(rt_calls[k].len == 516 && rt_calls[k].dir == 'g');
	for (k = RT_L2_AGING_SET; k <= RT_L2_FLUSH_SET; k++)
		CHECK(rt_calls[k].len == 516 && rt_calls[k].dir == 's');
	rt_enc_l2_aging_set(b, 3000);
	BUF_IS(b, RT_L2_AGING_SET, { 0x38, 3000 });
	rt_enc_l2_limit_set(b, 0, 64);
	BUF_IS(b, RT_L2_LIMIT_SET, { 0x2c, 64 }, { 0x34, 0 });
	rt_enc_l2_limit_set(b, 2, 64);
	BUF_IS(b, RT_L2_LIMIT_SET, { 0x2c, 64 }, { 0x34, 2 });
	rt_enc_l2_limact_set(b, 2, RT_LIMACT_DROP);
	BUF_IS(b, RT_L2_LIMACT_SET, { 0x30, 1 }, { 0x34, 2 });
	rt_enc_l2_limit_get(b, RT_L2_LIMACT_GET, 2);
	BUF_IS(b, RT_L2_LIMACT_GET, { 0x34, 2 });
	rt_enc_l2_flush_set(b, 1);
	BUF_IS(b, RT_L2_FLUSH_SET, { 0, 1 });
	CHECK(rt_calls[RT_L2_LMISS_SET].opt == 10832 && rt_calls[RT_L2_LMISS_SET].len == 516 &&
	      rt_calls[RT_L2_LMISS_SET].dir == 's' && rt_calls[RT_L2_LMISS_SET].verified);
	rt_enc_l2_lmiss_set(b, RT_PORT_PON, RT_LMISS_IPMC, RT_ACTION_FORWARD);
	BUF_IS(b, RT_L2_LMISS_SET, { 0x34, 2 }, { 0x3c, 0 }, { 0x40, 0 });
	rt_enc_l2_lmiss_set(b, 7, 4, 2);
	BUF_IS(b, RT_L2_LMISS_SET, { 0x34, 7 }, { 0x3c, 4 }, { 0x40, 2 });
	CHECK(rt_calls[RT_PON_LED_SET].opt == 13719 && rt_calls[RT_PON_LED_SET].len == 12 &&
	      rt_calls[RT_PON_LED_SET].dir == 's');
	memset(b, 0xee, sizeof(b));
	rt_enc_pon_led_set(b, 0);
	BUF_IS(b, RT_PON_LED_SET, { 0, 0 });
	rt_enc_pon_led_set(b, 5);
	BUF_IS(b, RT_PON_LED_SET, { 0, 5 });
	test_rtdrv_rg();
	test_rtdrv_pin();
	memset(b, 0, sizeof(b));
	rt_put32(b + 0x38, 3000);
	rt_put32(b + 0x2c, 64);
	rt_put32(b + 0x30, 1);
	CHECK(rt_dec_l2_aging(b) == 3000 && rt_dec_l2_limit(b) == 64 && rt_dec_l2_limact(b) == 1);
	rt_put32(b + 0x160, 2048);
	CHECK(rt_dec_devinfo_learn_max(b) == 2048 && rt_dec_l2_flush(b) == 0);

	/* decoders, from buffers laid out as the wrappers read them */
	memset(b, 0, sizeof(b));
	rt_put32(b + 4, 1);
	CHECK(rt_dec_alarm(b) == 1);
	rt_put32(b + 0x40, 1);
	rt_put32(b + 0x44, 1);
	rt_put32(b + 0x48, 0);
	rt_dec_link(b, &x, &y);
	CHECK(rt_dec_pon_mode(b) == 1 && x == 1 && y == 0);
	memset(b, 0, sizeof(b));
	rt_put32(b + 0x10, 0x00000001);
	rt_put32(b + 0x14, 0x80000000);
	CHECK(rt_dec_stat(b) == 0x180000000ULL);
	rt_put32(b + 0x44, 100);
	CHECK(rt_dec_pvid(b) == 100);
	memset(b, 0, sizeof(b));
	rt_put32(b + 4, 1000);
	rt_put32(b + 8, 1);
	rt_dec_meter(b, &x, &y);
	CHECK(x == 1000 && y == 1);
	rt_put32(b + 0xc, 1);
	CHECK(rt_dec_storm_port(b) == 1);
	rt_put32(b + 0x1c, 7);
	CHECK(rt_dec_storm_idx(b) == 7);
	rt_put32(b + 0x34, 1);
	CHECK(rt_dec_meter_mode(b) == 1);
	memset(b, 0, sizeof(b));
	rt_put32(b + 0x24c, 1536);
	CHECK(rt_dec_maxpkt(b) == 1536);
	rt_put32(b + 0xb4, 8);
	CHECK(rt_dec_devinfo_meters(b) == 8);
	{
		static const uint8_t pat[8] = { 'A', 'B', 'C', 'D', 0x01, 0x23, 0xab, 0xcd };

		memcpy(b, pat, sizeof(pat));
		rt_dec_serial(b, sn);
		CHECK_STR(sn, "ABCD0123ABCD");
	}
	memset(b, 0, sizeof(b));
	b[0x28] = 0x12;
	CHECK(rt_dec_trcv(b)[0] == 0x12);

	/* SFF-8472 scaling */
	CHECK(rt_trcv_value(RT_TRCV_TEMP, (const uint8_t *)"\x2d\x80", &v) == 0 &&
	      fabs(v - 45.5) < 1e-9);
	CHECK(rt_trcv_value(RT_TRCV_TEMP, (const uint8_t *)"\xff\x00", &v) == 0 &&
	      fabs(v + 1.0) < 1e-9);
	CHECK(rt_trcv_value(RT_TRCV_VOLT, (const uint8_t *)"\x80\xe8", &v) == 0 &&
	      fabs(v - 3.3) < 1e-9);
	CHECK(rt_trcv_value(RT_TRCV_BIAS, (const uint8_t *)"\x1b\x58", &v) == 0 &&
	      fabs(v - 14.0) < 1e-9);
	CHECK(rt_trcv_value(RT_TRCV_RXPWR, (const uint8_t *)"\x00\x64", &v) == 0 &&
	      fabs(v + 20.0) < 1e-9);
	CHECK(rt_trcv_value(RT_TRCV_TXPWR, (const uint8_t *)"\x27\x10", &v) == 0 && fabs(v) < 1e-9);
	CHECK(rt_trcv_value(RT_TRCV_VENDOR, (const uint8_t *)"AB", &v) == -1);

	/* get/set direction is enforced */
	{
		struct hw *h = fake_hw();

		CHECK(rt_do_get(&h->rt.ro, RT_METER_SET, b) == -22);
		CHECK(rt_do_set(&h->rt, RT_PON_STATUS, b) == -22);
	}
}

/* ---- backends through the fake ---- */

static int set_is(int i, int call, unsigned off1, uint32_t v1, unsigned off2, uint32_t v2,
		  unsigned off3, uint32_t v3)
{
	return i < fake.nsets && fake.sets[i].call == call &&
	       rt_be32(fake.sets[i].buf + off1) == v1 && rt_be32(fake.sets[i].buf + off2) == v2 &&
	       rt_be32(fake.sets[i].buf + off3) == v3;
}

static void test_apply_port(void)
{
	struct hw *h = fake_hw();
	char err[200];
	FILE *null = fopen("/dev/null", "w");
	const uint8_t *b;
	struct rt_macab m;
	uint8_t buf[RT_BUF_MAX];

	if (!null) {
		perror("/dev/null");
		abort();
	}
	/* on-wire layout: port at 0, the ability's 11 words from 0xcc, state at 0x18 */
	memset(&m, 0, sizeof(m));
	m.w[RT_MA_SPEED] = 2;
	m.w[RT_MA_LPIGIGA] = 9;
	rt_enc_macforce_set(buf, 0, &m);
	CHECK(rt_be32(buf) == 0 && rt_be32(buf + 0xcc) == 2 && rt_be32(buf + 0xf4) == 9);
	rt_enc_macforce_st_set(buf, 0, 1);
	CHECK(rt_be32(buf + 0x18) == 1);
	CHECK(rt_calls[RT_MACFORCE_SET].opt == 11445 && rt_calls[RT_MACFORCE_ST_SET].opt == 11446);
	CHECK(rt_calls[RT_MACFORCE_GET].opt == 11450 && rt_calls[RT_MACFORCE_ST_GET].opt == 11451);
	/* the host link: port at 0, link at 4 */
	memset(buf, 0xee, RT_BUF_MAX);
	rt_enc_port_link_get(buf, 0);
	BUF_IS(buf, RT_PORT_LINK_GET, { 0, 0 });
	rt_put32(buf + 4, 1);
	CHECK(rt_dec_port_link(buf) == 1);
	CHECK(rt_calls[RT_PORT_LINK_GET].opt == 11419 && rt_calls[RT_PORT_LINK_GET].dir == 'g' &&
	      rt_calls[RT_PORT_LINK_GET].len == 260);
	/* the host SerDes status register (boa's sfp_port_linkstatus_get):
	 * rtusr_reg_address_get, the address at 0, the value at 4 */
	memset(buf, 0xee, RT_BUF_MAX);
	rt_enc_reg_get(buf, RT_SDS_LINK_REG);
	BUF_IS(buf, RT_REG_GET, { 0, 0xbb021a78u });
	rt_put32(buf + 4, RT_SDS_LINK_UP);
	CHECK(rt_dec_reg(buf) == 0x111);
	CHECK(rt_calls[RT_REG_GET].opt == 12822 && rt_calls[RT_REG_GET].dir == 'g' &&
	      rt_calls[RT_REG_GET].len == 8);
	/* and boa's write with LAN_SDS_MODE 1 */
	memset(buf, 0xee, RT_BUF_MAX);
	rt_enc_reg_set(buf, RT_SDS_FIBER_REG, RT_SDS_FIBER_VAL);
	BUF_IS(buf, RT_REG_SET, { 0, 0xbb021808u }, { 4, 0x70e0 });
	CHECK(rt_calls[RT_REG_SET].opt == 12819 && rt_calls[RT_REG_SET].dir == 's' &&
	      rt_calls[RT_REG_SET].len == 8);

	/* all auto: force off, nothing else */
	fake_reset();
	cfg_init(&c1);
	CHECK(!port_forced(&c1));
	CHECK(apply_port(&c1, &h->rt, null) == 0);
	CHECK(fake.nsets == 1 && set_is(0, RT_MACFORCE_ST_SET, 0, 0, 0x18, 0, 0x18, 0));

	/* 100 Mb/s: read-modify-write, full duplex, pause as read, link up, no
	 * N-way, then force on */
	fake_reset();
	CHECK(set1(&c1, "host.speed", "100", err, sizeof(err)) == 0);
	CHECK(port_forced(&c1));
	CHECK(apply_port(&c1, &h->rt, null) == 0);
	CHECK(fake.nsets == 2);
	b = fake.sets[0].buf;
	CHECK(fake.sets[0].call == RT_MACFORCE_SET && rt_be32(b) == 0);
	CHECK(rt_be32(b + 0xcc) == RT_SPEED_100 && rt_be32(b + 0xd0) == 1);
	CHECK(rt_be32(b + 0xd8) == 1 && rt_be32(b + 0xdc) == 1 && rt_be32(b + 0xe0) == 1);
	CHECK(rt_be32(b + 0xe4) == 0);
	CHECK(set_is(1, RT_MACFORCE_ST_SET, 0, 0, 0x18, 1, 0x18, 1));

	/* half duplex, pause off; speed auto = 1000 */
	fake_reset();
	cfg_init(&c1);
	set1(&c1, "host.duplex", "half", err, sizeof(err));
	set1(&c1, "host.flow_control", "off", err, sizeof(err));
	CHECK(apply_port(&c1, &h->rt, null) == 0);
	b = fake.sets[0].buf;
	CHECK(rt_be32(b + 0xcc) == RT_SPEED_1000 && rt_be32(b + 0xd0) == 0);
	CHECK(rt_be32(b + 0xdc) == 0 && rt_be32(b + 0xe0) == 0);
	CHECK(set1(&c1, "host.speed", "2500", err, sizeof(err)) != 0);

	/* a failed set stops before the force goes on */
	fake_reset();
	fake.set_rc = 5;
	CHECK(apply_port(&c1, &h->rt, null) != 0);
	CHECK(fake.nsets == 1);
	fclose(null);
}

static void test_apply_storm(void)
{
	struct hw *h = fake_hw();
	char err[200];
	FILE *null = fopen("/dev/null", "w");
	int i;

	if (!null) {
		perror("/dev/null");
		abort();
	}
	/* stock defaults: bc, uu, umc at 1000 pps, ports lan and pon */
	fake_reset();
	cfg_init(&c1);
	CHECK(apply_storm(&c1, &h->rt, null) == 0);
	/* one meter (index 13, the meter map's first storm meter): its mode (packets) before its rate,
	 * which the switch scales by the mode it has then; no global per-type
	 * enable (a no-op on this chip); then per port */
	CHECK(set_is(0, RT_METER_MODE_SET, 0x1c, 13, 0x34, 1, 0, 0));
	CHECK(set_is(1, RT_METER_SET, 0x1c, 13, 4, 1000, 8, 0));
	/* lan: uu (idx, enable), umc (idx, enable), mc (disable), bc (idx, enable) */
	CHECK(set_is(2, RT_STORM_IDX_SET, 0, 0, 0x18, 0, 0x1c, 13));
	CHECK(set_is(3, RT_STORM_PORT_SET, 0, 0, 0x18, 0, 0xc, 1));
	CHECK(set_is(4, RT_STORM_IDX_SET, 0, 0, 0x18, 1, 0x1c, 13));
	CHECK(set_is(5, RT_STORM_PORT_SET, 0, 0, 0x18, 1, 0xc, 1));
	CHECK(set_is(6, RT_STORM_PORT_SET, 0, 0, 0x18, 2, 0xc, 0));
	CHECK(set_is(7, RT_STORM_IDX_SET, 0, 0, 0x18, 3, 0x1c, 13));
	CHECK(set_is(8, RT_STORM_PORT_SET, 0, 0, 0x18, 3, 0xc, 1));
	CHECK(set_is(9, RT_STORM_IDX_SET, 0, 2, 0x18, 0, 0x1c, 13));
	CHECK(fake.nsets == 2 + 2 * 7);

	/* distinct rates get distinct meters; unlisted port disabled */
	fake_reset();
	set1(&c1, "switch.storm_control.broadcast", "200", err, sizeof(err));
	set1(&c1, "switch.storm_control.multicast", "1000", err, sizeof(err));
	set1(&c1, "switch.storm_control.unit", "kbps", err, sizeof(err));
	set1(&c1, "switch.storm_control.ports", "[\"pon\"]", err, sizeof(err));
	CHECK(apply_storm(&c1, &h->rt, null) == 0);
	CHECK(set_is(0, RT_METER_MODE_SET, 0x1c, 13, 0x34, 0, 0, 0));
	CHECK(set_is(1, RT_METER_SET, 0x1c, 13, 4, 1000, 8, 0));
	CHECK(set_is(2, RT_METER_MODE_SET, 0x1c, 12, 0x34, 0, 0, 0));
	CHECK(set_is(3, RT_METER_SET, 0x1c, 12, 4, 200, 8, 0));
	for (i = 4; i < 8; i++) /* lan: all four disabled, no index set */
		CHECK(set_is(i, RT_STORM_PORT_SET, 0, 0, 0xc, 0, 0x18, (uint32_t)(i - 4)));
	CHECK(set_is(14, RT_STORM_IDX_SET, 0, 2, 0x18, 3, 0x1c, 12)); /* pon bc -> meter 12 */

	/* four distinct rates: meters 13 down to 10, never the DHCPv6 ACLs'
	 * (14) or pf_rg's own (15); a switch with fewer than 16 is refused */
	fake_reset();
	set1(&c1, "switch.storm_control.unknown_unicast", "300", err, sizeof(err));
	set1(&c1, "switch.storm_control.unknown_multicast", "400", err, sizeof(err));
	CHECK(apply_storm(&c1, &h->rt, null) == 0);
	for (i = 0; i < 8; i += 2)
		CHECK(set_is(i, RT_METER_MODE_SET, 0x1c, (uint32_t)(13 - i / 2), 0x34, 0, 0, 0));
	for (i = 0; i < fake.nsets; i++)
		CHECK(fake.sets[i].call != RT_STORM_IDX_SET ||
		      (rt_be32(fake.sets[i].buf + 0x1c) >= 10 &&
		       rt_be32(fake.sets[i].buf + 0x1c) <= 13));
	fake_reset();
	fake.meters = 8;
	CHECK(apply_storm(&c1, &h->rt, null) != 0);
	CHECK(fake.nsets == 0);

	/* all off: no meters; each port/type disabled, nothing else */
	fake_reset();
	cfg_init(&c1);
	set1(&c1, "switch.storm_control.broadcast", "0", err, sizeof(err));
	set1(&c1, "switch.storm_control.unknown_unicast", "0", err, sizeof(err));
	set1(&c1, "switch.storm_control.unknown_multicast", "0", err, sizeof(err));
	CHECK(apply_storm(&c1, &h->rt, null) == 0);
	CHECK(fake.nsets == 2 * 4);
	for (i = 0; i < fake.nsets; i++)
		CHECK(set_is(i, RT_STORM_PORT_SET, 0, i < 4 ? 0 : 2, 0xc, 0, 0x18, (uint32_t)(i % 4)));

	/* the largest rate the packet-mode field holds (19 bits) */
	CHECK(set1(&c1, "switch.storm_control.broadcast", "524287", err, sizeof(err)) == 0);
	CHECK(set1(&c1, "switch.storm_control.broadcast", "524288", err, sizeof(err)) != 0);

	/* a kernel error stops the sequence and is reported */
	fake_reset();
	fake.set_rc = 0x1003;
	CHECK(apply_storm(&c1, &h->rt, null) != 0);
	CHECK(fake.nsets == 1);

	/* max frame: the PON profile and the shared one */
	fake_reset();
	cfg_init(&c1);
	set1(&c1, "switch.max_frame", "2000", err, sizeof(err));
	CHECK(apply_maxframe(&c1, &h->rt, null) == 0);
	CHECK(set_is(0, RT_MAXPKT_SET, 0x240, 0, 0x24c, 2000, 0, 0));
	CHECK(set_is(1, RT_MAXPKT_SET, 0x240, 2, 0x24c, 2000, 0, 0));
	fclose(null);
}

/* ---- U-Boot environment ---- */

static void put_crc(uint8_t *blob, size_t len, int hdr, int be)
{
	uint32_t c = crc32_ieee(blob + hdr, len - (size_t)hdr);

	if (be)
		rt_put32(blob, c);
	else {
		blob[0] = (uint8_t)c;
		blob[1] = (uint8_t)(c >> 8);
		blob[2] = (uint8_t)(c >> 16);
		blob[3] = (uint8_t)(c >> 24);
	}
}

static void test_env(void)
{
	static const char vars[] = "sw_active=1\0sw_commit=0\0empty=\0";
	uint8_t a[256], b[256];
	struct envblob ea, eb;

	CHECK(crc32_ieee((const uint8_t *)"123456789", 9) == 0xcbf43926u);
	memset(a, 0, sizeof(a));
	memcpy(a + 4, vars, sizeof(vars));
	put_crc(a, sizeof(a), 4, 0);
	CHECK(env_check(&ea, a, sizeof(a)) == 0 && ea.hdr == 4 && !ea.big_endian);
	CHECK_STR(env_get(&ea, "sw_active"), "1");
	CHECK_STR(env_get(&ea, "sw_commit"), "0");
	CHECK_STR(env_get(&ea, "empty"), "");
	CHECK(env_get(&ea, "sw") == NULL);
	CHECK(env_get(&ea, "missing") == NULL);

	memset(b, 0, sizeof(b));
	b[4] = 1; /* flags: active */
	memcpy(b + 5, vars, sizeof(vars));
	b[5 + 10] = '0'; /* sw_active=0 */
	put_crc(b, sizeof(b), 5, 1);
	CHECK(env_check(&eb, b, sizeof(b)) == 0 && eb.hdr == 5 && eb.big_endian && eb.flags == 1);
	CHECK_STR(env_get(&eb, "sw_active"), "0");

	a[100] ^= 1; /* corrupt */
	CHECK(env_check(&ea, a, sizeof(a)) != 0 && env_get(&ea, "sw_active") == NULL);
	CHECK(env_pick(&ea, &eb) == 1);
	a[100] ^= 1;
	memset(a, 0, sizeof(a));
	a[4] = 0; /* obsolete */
	memcpy(a + 5, vars, sizeof(vars));
	put_crc(a, sizeof(a), 5, 0);
	env_check(&ea, a, sizeof(a));
	CHECK(ea.hdr == 5 && env_pick(&ea, &eb) == 1);
	b[4] = 0;
	put_crc(b, sizeof(b), 5, 1);
	env_check(&eb, b, sizeof(b));
	a[4] = 255;
	put_crc(a, sizeof(a), 5, 0);
	env_check(&ea, a, sizeof(a));
	CHECK(env_pick(&ea, &eb) == 1); /* 0 after 255 wraps: newer */
}

/* ---- atomic writes ---- */

/* ---- util: numbers and /proc/mtd lines ---- */

static void test_util(void)
{
	unsigned long size = 0;
	const char *name = NULL;
	int idx = -1;

	CHECK(str_num("42", 0, 100) == 42);
	CHECK(str_num("  -7 trailing", -10, 10) == -7);
	CHECK(str_num("", -5, 5) == 0);
	CHECK(str_num("abc", 1, 5) == 1); /* 0 clamps to lo */
	CHECK(str_num("2000", 0, 1) == 1);
	CHECK(str_num("99999999999999999999999", 0, INT_MAX) == INT_MAX);
	CHECK(str_num("-99999999999999999999999", INT_MIN, 0) == INT_MIN);
	CHECK(str_num("2147483648", INT_MIN, INT_MAX) == INT_MAX);

	CHECK(mtd_line("mtd7: 00800000 00010000 \"r1\"\n", &idx, &size, &name) == 0);
	CHECK(idx == 7 && size == 0x800000 && name && !strncmp(name, "\"r1\"", 4));
	CHECK(mtd_line("mtd12: 4000 1000 \"env2\"", &idx, &size, &name) == 0 && idx == 12 &&
	      size == 0x4000);
	CHECK(mtd_line("dev:    size   erasesize  name", &idx, &size, &name) == -1);
	CHECK(mtd_line("mtd: 00800000 00010000 \"r1\"", &idx, &size, &name) == -1);
	CHECK(mtd_line("mtd-1: 00800000 00010000 \"r1\"", &idx, &size, &name) == -1);
	CHECK(mtd_line("mtd99999999999: 0 0 \"x\"", &idx, &size, &name) == -1);
	CHECK(mtd_line("mtd3 00800000 \"r1\"", &idx, &size, &name) == -1);
	CHECK(mtd_line("mtd3: 00800000 00010000 r1", &idx, &size, &name) == -1);
	CHECK(mtd_line("mtd3:", &idx, &size, &name) == -1);
}

static void test_atomic(void)
{
	char dir[256], path[300], buf[16];
	const char *t = getenv("TMPDIR");
	struct stat st1, st2;
	FILE *f;
	size_t n;

	snprintf(dir, sizeof(dir), "%s/odi-unit-XXXXXX", t ? t : ".");
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof(path), "%s/f", dir);
	CHECK(atomic_write(path, "abc", 3) == 0);
	CHECK(stat(path, &st1) == 0 && st1.st_size == 3 && (st1.st_mode & 0777) == 0600);
	CHECK(atomic_write(path, "abc", 3) == 1); /* unchanged: no write */
	CHECK(stat(path, &st2) == 0 && st2.st_ino == st1.st_ino);
	CHECK(atomic_write(path, "ab", 2) == 0);
	CHECK(atomic_write(path, "abcd", 4) == 0);
	f = fopen(path, "r");
	n = f ? fread(buf, 1, sizeof(buf), f) : 0;
	if (f)
		fclose(f);
	CHECK(n == 4 && !memcmp(buf, "abcd", 4));
	snprintf(buf, sizeof(buf), "x");
	CHECK(access(path, F_OK) == 0);
	{
		char tmp[310];

		snprintf(tmp, sizeof(tmp), "%s.tmp", path);
		CHECK(access(tmp, F_OK) != 0);
	}
	snprintf(path, sizeof(path), "%s/nodir/f", dir);
	CHECK(atomic_write(path, "x", 1) < 0 && errno == ENOENT);
	snprintf(path, sizeof(path), "%s/f", dir);
	unlink(path);
	rmdir(dir);
}

/* ---- MD5 ---- */

static const char *md5s(const char *s, size_t chunk)
{
	static char hex[33];
	struct md5 m;
	size_t n = strlen(s), o;

	md5_init(&m);
	for (o = 0; o < n; o += chunk)
		md5_update(&m, s + o, n - o < chunk ? n - o : chunk);
	md5_hex(&m, hex);
	return hex;
}

static void test_md5(void)
{
	static char big[1000];
	char a[33];
	size_t i;

	CHECK_STR(md5s("", 1), "d41d8cd98f00b204e9800998ecf8427e");
	CHECK_STR(md5s("abc", 1), "900150983cd24fb0d6963f7d28e17f72");
	CHECK_STR(md5s("The quick brown fox jumps over the lazy dog", 64),
		  "9e107d9d372bb6826bd81d3542a419d6");
	/* RFC 1321 suite, 80 bytes: crosses a block boundary */
	CHECK_STR(md5s("1234567890123456789012345678901234567890"
		       "1234567890123456789012345678901234567890",
		       80),
		  "57edf4a22be3c955ac49da2e2107b67a");
	for (i = 0; i < sizeof(big) - 1; i++)
		big[i] = (char)('a' + i % 26);
	snprintf(a, sizeof(a), "%s", md5s(big, sizeof(big)));
	CHECK_STR(md5s(big, 1), a);
	CHECK_STR(md5s(big, 63), a);
	CHECK_STR(md5s(big, 65), a);
}

/* ---- omci.olt_mode versions (libmib checkOMCImib) ---- */

static int set2(struct cfg *c, const char *key, const char *a, const char *b)
{
	char err[200], a1[64], b1[64], *argv[2];

	argv[0] = argdup(a1, sizeof(a1), a);
	argv[1] = argdup(b1, sizeof(b1), b);
	return cfg_set_args(c, K(key), 2, argv, err, sizeof(err));
}

static void test_versions(void)
{
	static const char *const env[2] = { "V9.1", "V9.2" };
	static const char *const env0[2] = { "0", "0" };
	static const char *const env1[2] = { "V9.1", NULL };
	struct omci_vers v;
	char err[200];

	cfg_init(&c1);
	omci_versions(&c1, env, &v);
	CHECK_STR(v.sw[0], "V9.1");
	CHECK_STR(v.sw[1], "V9.2");
	CHECK(v.omcc == 0x80);
	/* both 0 (chk_swver.sh's case), one 0, unset or unreadable: stock
	 * 2IY3's version, never 0 and never odi's */
	omci_versions(&c1, env0, &v);
	CHECK_STR(v.sw[0], "V1.1.4-250620");
	CHECK_STR(v.sw[1], "V1.1.4-250620");
	omci_versions(&c1, env1, &v);
	CHECK_STR(v.sw[0], "V9.1");
	CHECK_STR(v.sw[1], "V1.1.4-250620");
	omci_versions(&c1, NULL, &v);
	CHECK_STR(v.sw[0], "V1.1.4-250620");
	CHECK_STR(v.sw[1], "V1.1.4-250620");

	set1(&c1, "omci.olt_mode", "huawei", err, sizeof(err));
	omci_versions(&c1, env, &v);
	CHECK_STR(v.sw[0], "V1R007C00S001");
	CHECK_STR(v.sw[1], "V1R007C00S001");
	CHECK(v.omcc == 0x86);
	set1(&c1, "omci.olt_mode", "zte", err, sizeof(err));
	omci_versions(&c1, env, &v);
	CHECK_STR(v.sw[0], "V1.7.1");
	CHECK_STR(v.sw[1], "V1.7.1");
	CHECK(v.omcc == 0xa0);
	set1(&c1, "omci.olt_mode", "custom", err, sizeof(err));
	omci_versions(&c1, env, &v);
	CHECK_STR(v.sw[0], "V1.7.1");
	CHECK(v.omcc == 0x80);

	/* explicit values override the table, in any mode */
	set1(&c1, "omci.olt_mode", "huawei", err, sizeof(err));
	CHECK(set2(&c1, "omci.sw_version", "A1", "") == 0);
	set1(&c1, "omci.omcc_version", "160", err, sizeof(err));
	omci_versions(&c1, env, &v);
	CHECK_STR(v.sw[0], "A1");
	CHECK_STR(v.sw[1], "V1R007C00S001");
	CHECK(v.omcc == 160);
	set1(&c1, "omci.olt_mode", "generic", err, sizeof(err));
	omci_versions(&c1, env, &v);
	CHECK_STR(v.sw[0], "A1");
	CHECK_STR(v.sw[1], "V9.2");

	/* the stock base: /etc/version's first word, whole */
	{
		char b[40];

		stock_base("V1.1.4-250620 --  Fri Jun 20 04:58:34 PM CST 2025\n", b, sizeof(b));
		CHECK_STR(b, "V1.1.4-250620");
		stock_base("  V2.0.0-odi\r\n", b, sizeof(b));
		CHECK_STR(b, "V2.0.0-odi");
		stock_base("", b, sizeof(b));
		CHECK_STR(b, "unknown");
		stock_base("V1234567890", b, 6);
		CHECK_STR(b, "V1234");
	}
}

/* ---- flash shim ---- */

static const char *fget(const char *key, const struct cfg *c, const struct xmlvals *x)
{
	static char out[200];
	struct omci_vers v;
	static const char *const env[2] = { "V9.1", "V9.2" };

	omci_versions(c, env, &v);
	if (flash_get(key, c, &v, x, out, sizeof(out)))
		return "(fail)";
	return out;
}

static void test_flash(void)
{
	struct xmlvals x;
	char err[200];
	int k;

	cfg_init(&c1);
	/* no serial: GPON_SN and the vendor id derived from it fail the way
	 * the vendor script fails (no '=') */
	CHECK_STR(fget("GPON_SN", &c1, NULL), "(fail)");
	CHECK_STR(fget("PON_VENDOR_ID", &c1, NULL), "(fail)");
	CHECK_STR(fget("NOPE", &c1, NULL), "(fail)");
	/* the configd defaults, from the keys */
	CHECK_STR(fget("PORT_REMAPPING", &c1, NULL), "PORT_REMAPPING=00,01,00,00");
	CHECK_STR(fget("OMCI_WAN_QOS_QUEUE_NUM", &c1, NULL), "OMCI_WAN_QOS_QUEUE_NUM=1");
	CHECK_STR(fget("OMCI_FAKE_OK", &c1, NULL), "OMCI_FAKE_OK=1");
	CHECK_STR(fget("HW_CWMP_MANUFACTURER", &c1, NULL), "HW_CWMP_MANUFACTURER=Realtek");
	set1(&c1, "omci.port_remapping", "01,00,00,00", err, sizeof(err));
	set1(&c1, "omci.wan_qos_queues", "8", err, sizeof(err));
	set1(&c1, "omci.fake_ok", "0", err, sizeof(err));
	set1(&c1, "identity.manufacturer", "Example Co", err, sizeof(err));
	CHECK_STR(fget("PORT_REMAPPING", &c1, NULL), "PORT_REMAPPING=01,00,00,00");
	CHECK_STR(fget("OMCI_WAN_QOS_QUEUE_NUM", &c1, NULL), "OMCI_WAN_QOS_QUEUE_NUM=8");
	CHECK_STR(fget("OMCI_FAKE_OK", &c1, NULL), "OMCI_FAKE_OK=0");
	CHECK_STR(fget("HW_CWMP_MANUFACTURER", &c1, NULL), "HW_CWMP_MANUFACTURER=Example Co");
	CHECK(set1(&c1, "omci.wan_qos_queues", "9", err, sizeof(err)) != 0);
	cfg_init(&c1);
	CHECK_STR(fget("HW_HWVER", &c1, NULL), "HW_HWVER=RTL960x");
	CHECK_STR(fget("GPON_ONU_MODEL", &c1, NULL), "GPON_ONU_MODEL=IGD");
	CHECK_STR(fget("OMCI_VENDOR_PRODUCT_CODE", &c1, NULL), "OMCI_VENDOR_PRODUCT_CODE=15");
	CHECK_STR(fget("OMCI_TM_OPT", &c1, NULL), "OMCI_TM_OPT=2");
	CHECK_STR(fget("OMCC_VER", &c1, NULL), "OMCC_VER=128");
	CHECK_STR(fget("OMCI_SW_VER1", &c1, NULL), "OMCI_SW_VER1=V9.1");
	CHECK_STR(fget("OMCI_SW_VER2", &c1, NULL), "OMCI_SW_VER2=V9.2");
	CHECK_STR(fget("HW_SERIAL_NO", &c1, NULL), "HW_SERIAL_NO=");
	/* auto MAC without the stock XML: the SDK placeholder omci_app's
	 * mac_check accepts without a key */
	CHECK_STR(fget("ELAN_MAC_ADDR", &c1, NULL), "ELAN_MAC_ADDR=00e04c867001");
	CHECK_STR(fget("MAC_KEY", &c1, NULL), "MAC_KEY=");
	/* auto MAC with the stock XML: its pair */
	memset(&x, 0, sizeof(x));
	strcpy(x.v[X_MAC], "0a0b0c0d0e0f");
	strcpy(x.v[X_MAC_KEY], "k3y");
	x.found[X_MAC] = x.found[X_MAC_KEY] = 1;
	CHECK_STR(fget("ELAN_MAC_ADDR", &c1, &x), "ELAN_MAC_ADDR=0a0b0c0d0e0f");
	CHECK_STR(fget("MAC_KEY", &c1, &x), "MAC_KEY=k3y");
	x.found[X_MAC_KEY] = 0; /* a MAC without its key is no pair */
	CHECK_STR(fget("MAC_KEY", &c1, &x), "MAC_KEY=");
	CHECK_STR(fget("ELAN_MAC_ADDR", &c1, &x), "ELAN_MAC_ADDR=00e04c867001");

	set1(&c1, "identity.gpon_sn", "ABCD12345678", err, sizeof(err));
	CHECK_STR(fget("GPON_SN", &c1, NULL), "GPON_SN=ABCD12345678");
	CHECK_STR(fget("PON_VENDOR_ID", &c1, NULL), "PON_VENDOR_ID=ABCD");
	set1(&c1, "identity.vendor_id", "WXYZ", err, sizeof(err));
	CHECK_STR(fget("PON_VENDOR_ID", &c1, NULL), "PON_VENDOR_ID=WXYZ");
	set1(&c1, "identity.mac", "02:11:22:33:44:5a", err, sizeof(err));
	set1(&c1, "identity.mac_key", "5ec2e7", err, sizeof(err));
	CHECK_STR(fget("ELAN_MAC_ADDR", &c1, &x), "ELAN_MAC_ADDR=02112233445a");
	CHECK_STR(fget("MAC_KEY", &c1, &x), "MAC_KEY=5ec2e7");
	set1(&c1, "omci.olt_mode", "huawei", err, sizeof(err));
	CHECK_STR(fget("OMCC_VER", &c1, NULL), "OMCC_VER=134");
	CHECK_STR(fget("OMCI_SW_VER1", &c1, NULL), "OMCI_SW_VER1=V1R007C00S001");

	/* every listed key answers once a serial is set; omci_app's 13 are
	 * among them */
	for (k = 0; flash_keys[k]; k++)
		CHECK(strcmp(fget(flash_keys[k], &c1, NULL), "(fail)") != 0);
	CHECK(k == 16);
}

/* ---- stock XML import ---- */

static int xml_feed(struct xmlvals *x, const char *text, char *err, size_t cap)
{
	struct xmlscan st;
	char line[300];
	const char *p = text, *nl;

	memset(&st, 0, sizeof(st));
	memset(x, 0, sizeof(*x));
	while (*p) {
		nl = strchr(p, '\n');
		if (!nl)
			nl = p + strlen(p);
		snprintf(line, sizeof(line), "%.*s", (int)(nl - p), p);
		if (xml_line(&st, line, x, err, cap))
			return -1;
		p = *nl ? nl + 1 : nl;
	}
	return 0;
}

static const char *import_warn(const struct xmlvals *x, struct cfg *c, int *n)
{
	static char buf[2048];
	FILE *f = fmemopen(buf, sizeof(buf), "w");

	if (!f) {
		perror("fmemopen");
		abort();
	}
	buf[0] = 0;
	*n = import_map(x, c, f);
	fclose(f);
	return buf;
}

static void test_import(void)
{
	static const char hs[] =
	    "<Config_Information_File_8671>\n"
	    "<Dir Name=\"HW_MIB_TABLE\">\n"
	    "\t<Value Name=\"GPON_SN\" Value=\"ABCD12345678\"/>\n"
	    "\t<Value Name=\"ELAN_MAC_ADDR\" Value=\"0a0b0c0d0e0f\"/>\n"
	    "\t<Value Name=\"MAC_KEY\" Value=\"a1&#98;2&#x63;3\"/>\n"
	    "\t<Value Name=\"LAN_SDS_MODE\" Value=\"3\"/>\n"
	    "\t<Value Name=\"HW_HWVER\" Value=\"R &lt;1&gt;\"/>\n"
	    "\t<Value Name=\"CWMP_ACS_URL\" Value=\"" /* long, not imported */
	    "http://"
	    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\""
	    "/>\n"
	    "</Dir>\n"
	    "<Dir Name=\"MIB_TABLE\">\n"
	    "\t<Value Name=\"GPON_PLOAM_PASSWD\" Value=\"0a1b\"/>\n"
	    "\t<Value Name=\"LOID\" Value=\"new\"/>\n"
	    "\t<Value Name=\"LOID_PASSWD\" Value=\"npw\"/>\n"
	    "\t<Value Name=\"LOID_OLD\" Value=\"old\"/>\n"
	    "\t<Value Name=\"LOID_PASSWD_OLD\" Value=\"opw\"/>\n"
	    "\t<Value Name=\"OMCI_OLT_MODE\" Value=\"1\"/>\n"
	    "\t<Value Name=\"OMCI_SW_VER1\" Value=\"S1\"/>\n"
	    "\t<Value Name=\"OMCI_SW_VER2\" Value=\"S2\"/>\n"
	    "\t<Value Name=\"OMCC_VER\" Value=\"160\"/>\n"
	    "\t<Value Name=\"OMCI_LOGFILE\" Value=\"3\"/>\n"
	    "\t<Value Name=\"OMCI_DBGLVL\" Value=\"2\"/>\n"
	    "\t<Value Name=\"VLAN_CFG_TYPE\" Value=\"1\"/>\n"
	    "\t<Value Name=\"VLAN_MANU_MODE\" Value=\"1\"/>\n"
	    "\t<Value Name=\"VLAN_MANU_TAG_VID\" Value=\"100\"/>\n"
	    "\t<Value Name=\"VLAN_MANU_TAG_PRI\" Value=\"3\"/>\n"
	    "\t<Value Name=\"LAN_IP_ADDR\" Value=\"10.9.8.7\"/>\n"
	    "\t<Value Name=\"LAN_SUBNET\" Value=\"255.255.0.0\"/>\n"
	    "\t<Dir Name=\"WAN_CHAIN\">\n"
	    "\t\t<Value Name=\"GPON_SN\" Value=\"CHAIN0000000\"/>\n"
	    "\t</Dir>\n"
	    "\t<Value Name=\"OMCI_VEIP_SLOT_ID\" Value=\"255\"/>\n"
	    "</Dir>\n"
	    "<Value Name=\"GPON_SN\" Value=\"OUTSIDE00000\"/>\n"
	    "</Config_Information_File_8671>\n";
	struct xmlvals x;
	char err[200], buf[64];
	const char *w;
	int n;

	CHECK(xml_feed(&x, hs, err, sizeof(err)) == 0);
	/* chain and outside values are not table values */
	CHECK_STR(x.v[X_GPON_SN], "ABCD12345678");
	CHECK_STR(x.v[X_MAC_KEY], "a1b2c3");
	CHECK_STR(x.v[X_HWVER], "R <1>");
	CHECK(x.found[X_VEIP]);

	cfg_init(&c1);
	w = import_warn(&x, &c1, &n);
	CHECK_STR(w, "");
	CHECK(n == 18);
	CHECK_STR(cfg_str(&c1, K("identity.gpon_sn")), "ABCD12345678");
	/* hex whatever boa's format: odi's 20-digit form */
	CHECK_STR(cfg_str(&c1, K("identity.ploam_password")), "0a1b0000000000000000");
	/* runomci.sh: LOID_OLD wins when it differs */
	CHECK_STR(cfg_str(&c1, K("identity.loid")), "old");
	CHECK_STR(cfg_str(&c1, K("identity.loid_password")), "opw");
	CHECK_STR(cfg_str(&c1, K("identity.mac")), "0a:0b:0c:0d:0e:0f");
	CHECK_STR(cfg_str(&c1, K("identity.mac_key")), "a1b2c3");
	CHECK_STR(cfg_str(&c1, K("identity.hw_version")), "R <1>");
	/* stock boa searches from any LAN_SDS_MODE: imported as auto */
	CHECK_STR(cfg_str(&c1, K("host.sds_mode")), "auto");
	CHECK_STR(cfg_str(&c1, K("omci.olt_mode")), "huawei");
	CHECK_STR(cfg_list_item(&c1, K("omci.sw_version"), 0), "S1");
	CHECK_STR(cfg_list_item(&c1, K("omci.sw_version"), 1), "S2");
	CHECK(cfg_int(&c1, K("omci.omcc_version")) == 160);
	CHECK_STR(cfg_str(&c1, K("omci.log")), "both");
	CHECK_STR(cfg_str(&c1, K("omci.debug")), "warn");
	CHECK_STR(cfg_str(&c1, K("vlan.mode")), "pvid");
	CHECK(cfg_int(&c1, K("vlan.vid")) == 100 && cfg_int(&c1, K("vlan.priority")) == 3);
	CHECK_STR(cfg_str(&c1, K("management.address")), "10.9.8.7/16");
	CHECK(cfg_int(&c1, K("omci.veip_slot")) == 255);
	CHECK(cfg_validate(&c1, err, sizeof(err)) == 0);

	/* same LOID: its own password */
	strcpy(x.v[X_LOID_OLD], "new");
	cfg_init(&c1);
	import_warn(&x, &c1, &n);
	CHECK_STR(cfg_str(&c1, K("identity.loid")), "new");
	CHECK_STR(cfg_str(&c1, K("identity.loid_password")), "npw");

	/* generic mode: versions and OMCC stay with the table */
	strcpy(x.v[X_OLT_MODE], "0");
	cfg_init(&c1);
	import_warn(&x, &c1, &n);
	CHECK_STR(cfg_list_item(&c1, K("omci.sw_version"), 0), "");
	CHECK(cfg_int(&c1, K("omci.omcc_version")) == 0);

	/* what does not map warns and keeps the default; secrets masked */
	strcpy(x.v[X_SDS_MODE], "9");
	strcpy(x.v[X_VLAN_MODE], "2");
	strcpy(x.v[X_LAN_MASK], "255.0.255.0");
	strcpy(x.v[X_LOGFILE], "5");
	strcpy(x.v[X_MAC], "0a0b0c0d0e0"); /* 11 digits */
	cfg_init(&c1);
	w = import_warn(&x, &c1, &n);
	CHECK(strstr(w, "unknown LAN_SDS_MODE 9") != NULL);
	CHECK(strstr(w, "VLAN_MANU_MODE 2") != NULL);
	CHECK(strstr(w, "LAN_IP_ADDR/LAN_SUBNET unusable") != NULL);
	CHECK(strstr(w, "unknown OMCI_LOGFILE 5") != NULL);
	CHECK(strstr(w, "ELAN_MAC_ADDR is not 12 hex digits") != NULL);
	CHECK(strstr(w, "a1b2c3") == NULL);
	CHECK_STR(cfg_str(&c1, K("host.sds_mode")), "auto"); /* the default */
	/* 0, what the 2IY3 holds: stock writes it and boa searches */
	strcpy(x.v[X_SDS_MODE], "0");
	cfg_init(&c1);
	w = import_warn(&x, &c1, &n);
	CHECK(strstr(w, "LAN_SDS_MODE") == NULL);
	CHECK_STR(cfg_str(&c1, K("host.sds_mode")), "auto");
	CHECK_STR(cfg_str(&c1, K("vlan.mode")), cfg_str(cfg_defaults(), K("vlan.mode")));
	CHECK_STR(cfg_str(&c1, K("identity.mac")), "auto");
	CHECK_STR(cfg_str(&c1, K("identity.mac_key")), "auto");

	/* a MAC without its key is not imported */
	strcpy(x.v[X_MAC], "0a0b0c0d0e0f");
	x.found[X_MAC_KEY] = 0;
	cfg_init(&c1);
	w = import_warn(&x, &c1, &n);
	CHECK(strstr(w, "must both be present") != NULL);
	CHECK_STR(cfg_str(&c1, K("identity.mac")), "auto");
	/* a secret the validator refuses is reported masked */
	snprintf(x.v[X_PLOAM], sizeof(x.v[X_PLOAM]), "%s", "bad pass\twith tab");
	cfg_init(&c1);
	w = import_warn(&x, &c1, &n);
	CHECK(strstr(w, "identity.ploam_password not imported (stock GPON_PLOAM_PASSWD=***)") != NULL);
	CHECK(strstr(w, "bad pass") == NULL);
	/* not hex: omci_app would decode garbage, so not imported */
	snprintf(x.v[X_PLOAM], sizeof(x.v[X_PLOAM]), "%s", "plm");
	cfg_init(&c1);
	w = import_warn(&x, &c1, &n);
	CHECK(strstr(w, "identity.ploam_password not imported (stock GPON_PLOAM_PASSWD=***)") != NULL);
	CHECK(strstr(w, "plm") == NULL);
	CHECK_STR(cfg_str(&c1, K("identity.ploam_password")), "");

	/* manual transparent: not offered, stays auto; LOID chains */
	CHECK(xml_feed(&x,
		       "<Dir Name=\"MIB_TABLE\">\n<Value Name=\"VLAN_CFG_TYPE\" Value=\"1\"/>\n"
		       "<Value Name=\"VLAN_MANU_MODE\" Value=\"0\"/>\n</Dir>\n",
		       err, sizeof(err)) == 0);
	cfg_init(&c1);
	import_warn(&x, &c1, &n);
	CHECK(n == 0);
	CHECK_STR(cfg_str(&c1, K("vlan.mode")), "auto");
	/* VLAN_CFG_TYPE 0: odi's own default stays */
	CHECK(xml_feed(&x,
		       "<Dir Name=\"MIB_TABLE\">\n<Value Name=\"VLAN_CFG_TYPE\" Value=\"0\"/>\n"
		       "<Value Name=\"VLAN_MANU_MODE\" Value=\"0\"/>\n</Dir>\n",
		       err, sizeof(err)) == 0);
	cfg_init(&c1);
	import_warn(&x, &c1, &n);
	CHECK(n == 0);

	/* not this format */
	CHECK(xml_feed(&x, "\x8a\x13garbage\n", err, sizeof(err)) == -1);
	CHECK(strstr(err, "encrypted?") != NULL);
	CHECK(xml_feed(&x, "<Dir Name=\"MIB_TABLE\">\n<Value Name=\"GPON_SN\" Value=\"a&bogus;\"/>\n",
		       err, sizeof(err)) == -1);
	CHECK(strstr(err, "bad XML entity in GPON_SN") != NULL);
	CHECK(xml_feed(&x, "<Dir Name=\"MIB_TABLE\">\n<Value Name=\"GPON_SN\" Value=\"&#;\"/>\n",
		       err, sizeof(err)) == -1);
	CHECK(xml_feed(&x, "<Dir Name=\"MIB_TABLE\">\n<Value Name=\"GPON_SN\" Value=\"open\n", err,
		       sizeof(err)) == -1);
	CHECK(strstr(err, "line 2") != NULL);

	CHECK(mac_from_hex12("001122AABBCC", buf, sizeof(buf)) == 0);
	CHECK_STR(buf, "00:11:22:aa:bb:cc");
	CHECK(mac_from_hex12("00112233445", buf, sizeof(buf)) == -1);
	CHECK(mac_from_hex12("0011223344556", buf, sizeof(buf)) == -1);
	CHECK(mac_from_hex12("00112233445g", buf, sizeof(buf)) == -1);
}

/* ---- firmware banks ---- */

static const char *rf_mtd, *rf_cmd;

static long rf_read(void *ctx, const char *path, char *buf, unsigned long cap)
{
	const char *s = !strcmp(path, "/proc/mtd")       ? rf_mtd
			: !strcmp(path, "/proc/cmdline") ? rf_cmd
							 : NULL;
	size_t n;

	(void)ctx;
	if (!s)
		return -1;
	n = strlen(s) < cap ? strlen(s) : cap;
	memcpy(buf, s, n);
	return (long)n;
}

static void test_fw_banks(void)
{
	static const char mtd[] = "dev:    size   erasesize  name\n"
				  "mtd0: 00040000 00001000 \"boot\"\n"
				  "mtd1: 00002000 00001000 \"env\"\n"
				  "mtd2: 00002000 00001000 \"env2\"\n"
				  "mtd3: 00100000 00001000 \"config\"\n"
				  "mtd4: 00300000 00001000 \"k0\"\n"
				  "mtd5: 00c00000 00001000 \"r0\"\n"
				  "mtd6: 00300000 00001000 \"k1\"\n"
				  "mtd7: 00c00000 00001000 \"r1\"\n";
	struct hw_ro h = { 0 };
	struct banks b;
	char err[200];

	h.read_file = rf_read;
	rf_mtd = mtd;
	rf_cmd = "console=ttyS0,57600 root=31:5 rootfstype=squashfs\n";
	CHECK(fw_banks(&h, &b, err, sizeof(err)) == 0);
	CHECK(b.running == 0 && b.kmtd[0] == 4 && b.rmtd[0] == 5 && b.kmtd[1] == 6 && b.rmtd[1] == 7);
	rf_cmd = "root=31:7";
	CHECK(fw_banks(&h, &b, err, sizeof(err)) == 0 && b.running == 1);
	rf_cmd = "root=/dev/mtdblock3";
	CHECK(fw_banks(&h, &b, err, sizeof(err)) == -1);
	CHECK(strstr(err, "running bank") != NULL);
	rf_cmd = NULL;
	CHECK(fw_banks(&h, &b, err, sizeof(err)) == -1);
	/* "k0" must match the whole name, not "k0x" */
	rf_mtd = "mtd4: 1 1 \"k0x\"\nmtd5: 1 1 \"r0\"\nmtd6: 1 1 \"k1\"\nmtd7: 1 1 \"r1\"\n";
	rf_cmd = "root=31:5";
	CHECK(fw_banks(&h, &b, err, sizeof(err)) == -1);
	CHECK(strstr(err, "no k0") != NULL);
}

/* ---- storm drift (the daemon's re-assert check) ---- */

/* ---- trial guard ---- */

static const char *net_tcp, *net_tcp6;
static int omci_pid;

static long net_read(void *ctx, const char *path, char *buf, unsigned long cap)
{
	const char *s = !strcmp(path, "/proc/net/tcp")    ? net_tcp
			: !strcmp(path, "/proc/net/tcp6") ? net_tcp6
							  : NULL;
	size_t n;

	(void)ctx;
	if (!s)
		return -2;
	n = strlen(s) < cap ? strlen(s) : cap;
	memcpy(buf, s, n);
	return (long)n;
}

static int net_pid(void *ctx, const char *comm)
{
	(void)ctx;
	return strcmp(comm, "omci_app") ? 0 : omci_pid;
}

/* The host link for the guard: port 0's link (link_port: 1 up, 0 down,
 * -1 the call fails) and the SerDes status register (link_reg, or
 * link_reg_fail); counts the register reads. */
static int link_port = 1, link_reg_fail, link_reg_reads;
static uint32_t link_reg = RT_SDS_LINK_UP;

static int link_get(void *ctx, int opt, void *vbuf, unsigned len)
{
	uint8_t *b = vbuf;

	(void)ctx;
	(void)len;
	if (opt == rt_calls[RT_PORT_LINK_GET].opt) {
		if (link_port < 0)
			return -5;
		rt_put32(b + 4, (uint32_t)link_port);
		return 0;
	}
	if (opt == rt_calls[RT_REG_GET].opt) {
		link_reg_reads++;
		if (rt_be32(b) != RT_SDS_LINK_REG || link_reg_fail)
			return -5;
		rt_put32(b + 4, link_reg);
		return 0;
	}
	return -22;
}

static void test_guard(void)
{
	static const char hdr[] =
	    "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when "
	    "retrnsmt   uid  timeout inode\n";
	static char tcp[512];
	struct hw_ro h = { 0 };
	struct gstate g;
	struct ghealth x;
	char why[256];

	h.read_file = net_read;
	h.find_pid = net_pid;
	h.rt.get = link_get;
	memset(&g, 0, sizeof(g));
	g.st = G_ARMED;
	g.armed = 1000;
	g.timeout = 180;
	g.omci = 1;
	g.port = 22;

	/* dropbear: LISTEN (0A) on 0x16 */
	snprintf(
	    tcp, sizeof(tcp),
	    "%s"
	    "   0: 00000000:0016 00000000:0000 0A 00000000:00000000 00:00000000 00000000     0\n",
	    hdr);
	net_tcp = tcp;
	net_tcp6 = NULL;
	omci_pid = 77;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.ssh == 1 && x.omci == 1);
	/* an established connection to 22 is not a listener; another port's listener isn't either */
	snprintf(
	    tcp, sizeof(tcp),
	    "%s"
	    "   0: 0101A8C0:0016 0201A8C0:C350 01 00000000:00000000 00:00000000 00000000     0\n"
	    "   1: 00000000:0017 00000000:0000 0A 00000000:00000000 00:00000000 00000000     0\n",
	    hdr);
	omci_pid = 0;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.ssh == 0 && x.omci == 0);
	/* tcp6 only */
	net_tcp6 =
	    "  sl  local_address                         remote_address                        st\n"
	    "   0: 00000000000000000000000000000000:0016 00000000000000000000000000000000:0000 "
	    "0A\n";
	guard_health(&h, &g, NULL, &x);
	CHECK(x.ssh == 1);
	g.port = 2222;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.ssh == 0);

	/* the host link: port 0 up AND the second register read 0x111, as
	 * the daemon's SerDes search reads it */
	link_reg_reads = 0;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.link == 1 && link_reg_reads == 2);
	CHECK_STR(x.link_why, "port up, SerDes status 0x00000111");
	link_port = 0;
	link_reg_reads = 0;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.link == 0 && link_reg_reads == 0);
	CHECK_STR(x.link_why, "port down");
	link_port = -1;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.link == 0);
	CHECK_STR(x.link_why, "port unreadable");
	link_port = 1;
	link_reg = 0x101;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.link == 0);
	CHECK_STR(x.link_why, "port up, SerDes status 0x00000101");
	link_reg_fail = 1;
	guard_health(&h, &g, NULL, &x);
	CHECK(x.link == 0);
	CHECK_STR(x.link_why, "port up, SerDes status unreadable");
	link_reg_fail = 0;
	link_reg = RT_SDS_LINK_UP;

	/* decisions */
	memset(&x, 0, sizeof(x));
	CHECK(guard_decide(&g, &x, 0, 1010, why, sizeof(why)) == GA_WAIT);
	CHECK(guard_decide(&g, &x, 1, 1010, why, sizeof(why)) == GA_REBOOT);
	CHECK_STR(why, "odi init died before finishing");
	x.init_done = 1;
	x.init_rc = 1;
	CHECK(guard_decide(&g, &x, 1, 1010, why, sizeof(why)) == GA_REBOOT);
	CHECK_STR(why, "odi init exited with status 1");
	x.init_rc = 0;
	x.ssh = x.daemon = x.omci = x.unicast = 1;
	/* no host link: not healthy; rebooted at the deadline, saying why */
	snprintf(x.link_why, sizeof(x.link_why), "port down");
	CHECK(guard_decide(&g, &x, 1, 1010, why, sizeof(why)) == GA_WAIT);
	CHECK(guard_decide(&g, &x, 1, 1179, why, sizeof(why)) == GA_WAIT);
	CHECK(guard_decide(&g, &x, 1, 1180, why, sizeof(why)) == GA_REBOOT);
	CHECK_STR(why, "not healthy after 180 s: no host link (port down)");
	/* the link comes up late, but in the window */
	x.link = 1;
	CHECK(guard_decide(&g, &x, 1, 1179, why, sizeof(why)) == GA_OK);
	CHECK(guard_decide(&g, &x, 1, 1010, why, sizeof(why)) == GA_OK);
	CHECK(guard_decide(&g, &x, 1, 5000, why, sizeof(why)) == GA_OK); /* healthy wins over late */
	x.omci = 0;
	CHECK(guard_decide(&g, &x, 1, 1179, why, sizeof(why)) == GA_WAIT);
	CHECK(guard_decide(&g, &x, 1, 1180, why, sizeof(why)) == GA_REBOOT);
	CHECK_STR(why, "not healthy after 180 s: omci_app not running");
	g.omci = 0;
	CHECK(guard_decide(&g, &x, 1, 1180, why, sizeof(why)) == GA_OK);
	/* the link is up but nothing to br0's MAC has arrived: not healthy;
	 * unicast after the window is too late */
	x.unicast = 0;
	snprintf(x.uni_why, sizeof(x.uni_why), "link up, 3 other frames");
	CHECK(guard_decide(&g, &x, 1, 1179, why, sizeof(why)) == GA_WAIT);
	CHECK(guard_decide(&g, &x, 1, 1180, why, sizeof(why)) == GA_REBOOT);
	CHECK_STR(why, "not healthy after 180 s: no unicast to br0 (link up, 3 other frames)");
	x.unicast = 1;
	CHECK(guard_decide(&g, &x, 1, 1179, why, sizeof(why)) == GA_OK);
	x.ssh = x.daemon = 0;
	x.init_done = 0;
	x.link = 0;
	CHECK(guard_decide(&g, &x, 0, 1180, why, sizeof(why)) == GA_REBOOT);
	CHECK_STR(why,
		  "not healthy after 180 s: odi init not finished, nothing listening on the SSH "
		  "port, odi daemon not running, no host link (port down)");
	/* the longest reason: every check missing, both whys at their longest,
	 * the longest timeout; it fits the state file's why */
	{
		char big[sizeof(g.why) + 8];

		g.omci = 1;
		g.timeout = 3600;
		x.omci = x.unicast = 0;
		memset(x.link_why, 'l', sizeof(x.link_why) - 1);
		x.link_why[sizeof(x.link_why) - 1] = 0;
		memset(x.uni_why, 'u', sizeof(x.uni_why) - 1);
		x.uni_why[sizeof(x.uni_why) - 1] = 0;
		CHECK(guard_decide(&g, &x, 0, 1000 + 3600, big, sizeof(big)) == GA_REBOOT);
		CHECK(strlen(big) < sizeof(g.why));
		CHECK(strstr(big, ", no unicast to br0 (uuu") != NULL);
		CHECK(big[strlen(big) - 1] == ')');
		g.timeout = 180;
	}
}

/* Frames on br0 for guard_frames: a queue of (host, destination MAC),
 * or frame_fail as the read's error. */
static struct {
	int host;
	unsigned char dst[6];
} frq[8];
static int frq_n, frq_i, frame_fail, frame_closed;
static const char *br0_addr = "02:00:00:00:00:01\n";

static long frame_read(void *ctx, const char *path, char *buf, unsigned long cap)
{
	size_t n;

	(void)ctx;
	if (strcmp(path, "/sys/class/net/br0/address") || !br0_addr)
		return -ENOENT;
	n = strlen(br0_addr) < cap ? strlen(br0_addr) : cap;
	memcpy(buf, br0_addr, n);
	return (long)n;
}

static long frame_recv(void *ctx, const char *ifname, unsigned char *buf, unsigned long cap, int *host)
{
	(void)ctx;
	if (!ifname) {
		frame_closed++;
		return 0;
	}
	CHECK_STR(ifname, "br0");
	if (frame_fail)
		return frame_fail;
	if (frq_i >= frq_n)
		return 0;
	CHECK(cap >= 6);
	memset(buf, 0, cap);
	memcpy(buf, frq[frq_i].dst, 6);
	*host = frq[frq_i].host;
	frq_i++;
	return (long)cap;
}

static void frame_push(int host, const char *mac)
{
	frq[frq_n].host = host;
	CHECK(parse_mac(mac, frq[frq_n].dst) == 0);
	frq_n++;
}

/* The guard's unicast check: only a frame the kernel delivered to this
 * host (PACKET_HOST) whose destination is br0's own MAC counts. */
static void test_guard_frames(void)
{
	struct hw h;
	struct hw_ro ro;
	struct gframes fr;
	struct gstate g;
	struct ghealth x;

	memset(&h, 0, sizeof(h));
	h.read_file = frame_read;
	h.frame_recv = frame_recv;
	h.find_pid = net_pid;
	h.rt.ro.get = link_get;
	ro = hw_readonly(&h);
	memset(&g, 0, sizeof(g));
	memset(&fr, 0, sizeof(fr));
	frq_n = frq_i = frame_fail = frame_closed = 0;

	/* nothing yet */
	guard_frames(&h, &fr);
	CHECK(!fr.seen && fr.other == 0 && fr.err == 0);
	/* a broadcast and a multicast: not to this host's MAC */
	frame_push(0, "ff:ff:ff:ff:ff:ff");
	frame_push(0, "01:00:5e:00:00:01");
	guard_frames(&h, &fr);
	CHECK(!fr.seen && fr.other == 2);
	/* unicast to another MAC (a bridge port's): PACKET_HOST, but not br0's */
	frame_push(1, "02:00:00:00:00:99");
	/* br0's MAC but not delivered here (outgoing, or another host's) */
	frame_push(0, "02:00:00:00:00:01");
	guard_frames(&h, &fr);
	CHECK(!fr.seen && fr.other == 4 && frame_closed == 0);
	guard_health(&ro, &g, &fr, &x);
	CHECK(!x.unicast);
	CHECK_STR(x.uni_why, "link up, 4 other frames");
	/* br0 isn't there yet; then the socket fails */
	br0_addr = NULL;
	guard_frames(&h, &fr);
	CHECK(fr.err == -ENOENT);
	br0_addr = "02:00:00:00:00:0\n";
	guard_frames(&h, &fr);
	CHECK(fr.err == -EINVAL);
	br0_addr = "02:00:00:00:00:01\n";
	frame_fail = -ENODEV;
	guard_frames(&h, &fr);
	CHECK(fr.err == -ENODEV && !fr.seen);
	link_port = 0;
	guard_health(&ro, &g, &fr, &x);
	CHECK(!x.unicast);
	CHECK_STR(x.uni_why, "link down, br0 unreadable: No such device");
	link_port = 1;
	frame_fail = 0;
	/* unicast to br0's MAC: seen, and the socket is closed */
	frame_push(1, "02:00:00:00:00:01");
	frame_push(1, "02:00:00:00:00:01");
	guard_frames(&h, &fr);
	CHECK(fr.seen && fr.err == 0 && fr.other == 4 && frame_closed == 1);
	CHECK(frq_i == frq_n - 1); /* nothing read after it */
	guard_health(&ro, &g, &fr, &x);
	CHECK(x.unicast);
	/* seen stays seen; nothing more is read */
	guard_frames(&h, &fr);
	CHECK(fr.seen && frq_i == frq_n - 1);
	/* the state's flag alone (`odi system firmware status`) */
	g.unicast = 1;
	guard_health(&ro, &g, NULL, &x);
	CHECK(x.unicast);
	g.unicast = 0;
	guard_health(&ro, &g, NULL, &x);
	CHECK(!x.unicast);
}

/* The guard's state file round-trips. armed is monotonic seconds and may
 * be negative (tests/guard.sh moves it back to fake elapsed time, and a
 * young clock has small values); a corrupt one is clamped to +-2^62, so
 * armed + timeout and now - armed cannot overflow. */
static void test_guard_state(void)
{
	const char *t = getenv("TMPDIR");
	struct gstate g, b;
	char dir[256];

	snprintf(dir, sizeof(dir), "%s/odi-guard-XXXXXX", t ? t : ".");
	CHECK(mkdtemp(dir) != NULL);
	setenv("ODI_RUN_DIR", dir, 1); /* P_GUARD is not cached yet */
	memset(&g, 0, sizeof(g));
	g.st = G_ARMED;
	g.bank = 1;
	g.timeout = 180;
	g.port = 22;
	g.armed = -1000;
	CHECK(guard_save(&g) == 0);
	CHECK(guard_load(&b) == 0);
	CHECK(b.st == G_ARMED && b.bank == 1 && b.timeout == 180 && b.port == 22 && b.armed == -1000);
	CHECK(b.unicast == 0);
	g.unicast = 1;
	memset(g.why, 'w', sizeof(g.why) - 1);
	CHECK(guard_save(&g) == 0);
	CHECK(guard_load(&b) == 0 && b.unicast == 1 && strlen(b.why) == sizeof(g.why) - 1);
	g.why[0] = 0;
	g.armed = LLONG_MAX;
	CHECK(guard_save(&g) == 0);
	CHECK(guard_load(&b) == 0 && b.armed == LLONG_MAX / 2);
	g.armed = LLONG_MIN;
	CHECK(guard_save(&g) == 0);
	CHECK(guard_load(&b) == 0 && b.armed == LLONG_MIN / 2);
	unlink(odi_path(P_GUARD));
	rmdir(dir);
}

/* The run lock must not leak into programs odi starts: omci_app (started
 * under the lock by `config apply` and `odi init`) would hold it for its
 * lifetime and every later odi command would block. */
static void test_lock_cloexec(void)
{
	char dir[256], link[64], target[512];
	const char *t = getenv("TMPDIR");
	int fd, found = 0;

	snprintf(dir, sizeof(dir), "%s/odi-lock-XXXXXX", t ? t : ".");
	CHECK(mkdtemp(dir) != NULL);
	setenv("ODI_RUN_DIR", dir, 1); /* P_RUNDIR and P_LOCK are not cached yet */
	CHECK(lock_run() == 0);
	for (fd = 3; fd < 256; fd++) {
		ssize_t n;

		snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
		if ((n = readlink(link, target, sizeof(target) - 1)) <= 0)
			continue;
		target[n] = 0;
		if (strstr(target, "/lock") && strstr(target, strrchr(dir, '/') + 1)) {
			found = 1;
			CHECK(fcntl(fd, F_GETFD) & FD_CLOEXEC);
		}
	}
	CHECK(found);
	unlock_run();
	CHECK(lock_try_run() == 0);
	for (fd = 3; fd < 256; fd++) {
		ssize_t n;

		snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
		if ((n = readlink(link, target, sizeof(target) - 1)) > 0) {
			target[n] = 0;
			if (strstr(target, "/lock") && strstr(target, strrchr(dir, '/') + 1))
				CHECK(fcntl(fd, F_GETFD) & FD_CLOEXEC);
		}
	}
	unlock_run();
	snprintf(target, sizeof(target), "%s/lock", dir);
	unlink(target);
	rmdir(dir);
}

/* MAC table keys: the chip's own values recorded at boot, defaults left
 * alone, and a key back at its default restored. */
static void test_apply_l2(void)
{
	struct hw *h = fake_hw();
	const char *t = getenv("TMPDIR");
	char err[200], dir[256], rec[32];
	FILE *null = fopen("/dev/null", "w"), *f;

	if (!null) {
		perror("/dev/null");
		abort();
	}
	snprintf(dir, sizeof(dir), "%s/odi-l2-XXXXXX", t ? t : ".");
	CHECK(mkdtemp(dir) != NULL);
	setenv("ODI_RUN_DIR", dir, 1); /* P_L2CHIP is not cached yet */

	/* boot, defaults: the chip's values recorded, nothing set */
	fake_reset();
	cfg_init(&c1);
	CHECK(apply_l2(NULL, &c1, &h->rt, null) == 0);
	CHECK(fake.nsets == 0);
	rec[0] = 0;
	if ((f = fopen(odi_path(P_L2CHIP), "r"))) {
		CHECK(fgets(rec, sizeof(rec), f) != NULL);
		fclose(f);
	}
	CHECK_STR(rec, "3000 1\n");

	/* boot with all four set: seconds to 0.1 s, the LAN port */
	fake_reset();
	cfg_init(&c2);
	set1(&c2, "switch.aging", "600", err, sizeof(err));
	set1(&c2, "switch.learning_limit", "64", err, sizeof(err));
	set1(&c2, "switch.flush_on_link_down", "off", err, sizeof(err));
	CHECK(apply_l2(NULL, &c2, &h->rt, null) == 0);
	CHECK(fake.nsets == 4);
	CHECK(set_is(0, RT_L2_AGING_SET, 0x38, 6000, 0, 0, 0, 0));
	CHECK(set_is(1, RT_L2_LIMIT_SET, 0x34, RT_PORT_LAN, 0x2c, 64, 0, 0));
	CHECK(set_is(2, RT_L2_LIMACT_SET, 0x34, RT_PORT_LAN, 0x30, RT_LIMACT_DROP, 0, 0));
	CHECK(set_is(3, RT_L2_FLUSH_SET, 0, 0, 4, 0, 4, 0));

	/* live, back to the defaults: recorded values, limit at the chip
	 * maximum with forward (as OMCI clears it) */
	fake_reset();
	CHECK(apply_l2(&c2, &c1, &h->rt, null) == 0);
	CHECK(fake.nsets == 4);
	CHECK(set_is(0, RT_L2_AGING_SET, 0x38, 3000, 0, 0, 0, 0));
	CHECK(set_is(1, RT_L2_LIMIT_SET, 0x34, RT_PORT_LAN, 0x2c, 2048, 0, 0));
	CHECK(set_is(2, RT_L2_LIMACT_SET, 0x34, RT_PORT_LAN, 0x30, RT_LIMACT_FORWARD, 0, 0));
	CHECK(set_is(3, RT_L2_FLUSH_SET, 0, 1, 4, 0, 4, 0));

	/* live, one key: only it is set; the action alone without a limit
	 * sets nothing */
	fake_reset();
	cfg_init(&c2);
	set1(&c2, "switch.learning_limit_action", "trap", err, sizeof(err));
	CHECK(apply_l2(&c1, &c2, &h->rt, null) == 0 && fake.nsets == 0);
	set1(&c1, "switch.learning_limit", "10", err, sizeof(err));
	set1(&c2, "switch.learning_limit", "10", err, sizeof(err));
	CHECK(apply_l2(&c1, &c2, &h->rt, null) == 0);
	CHECK(fake.nsets == 2);
	CHECK(set_is(1, RT_L2_LIMACT_SET, 0x34, RT_PORT_LAN, 0x30, RT_LIMACT_TRAP, 0, 0));

	/* drift: only keys off their defaults are compared (the fake reads
	 * 300 s, no limit at 2048, flush on) */
	cfg_init(&c1);
	CHECK(l2_drift(&c1, &h->rt.ro) == 0);
	set1(&c1, "switch.aging", "300", err, sizeof(err));
	set1(&c1, "switch.flush_on_link_down", "on", err, sizeof(err));
	CHECK(l2_drift(&c1, &h->rt.ro) == 0);
	set1(&c1, "switch.aging", "600", err, sizeof(err));
	set1(&c1, "switch.learning_limit", "64", err, sizeof(err));
	CHECK(l2_drift(&c1, &h->rt.ro) == 3); /* ageing, count, action */
	fake_reset();
	CHECK(apply_l2(cfg_defaults(), &c1, &h->rt, null) == 0);
	CHECK(fake.nsets == 4); /* ageing, limit, action, flush: no record read */
	CHECK(fake.ngets == 0);

	/* an unreadable chip maximum is not written */
	fake_reset();
	fake.learn_max = 0x10000;
	cfg_init(&c1);
	CHECK(apply_l2(&c2, &c1, &h->rt, null) != 0);
	CHECK(fake.nsets == 0);

	/* nothing recorded at boot: the default cannot be restored */
	fake_reset();
	unlink(odi_path(P_L2CHIP));
	cfg_init(&c1);
	cfg_init(&c2);
	set1(&c2, "switch.aging", "600", err, sizeof(err));
	CHECK(apply_l2(&c2, &c1, &h->rt, null) != 0);
	CHECK(fake.nsets == 0);
	rmdir(dir);
	fclose(null);
}

static void test_storm_drift(void)
{
	struct hw *h = fake_hw();
	char err[200];

	cfg_init(&c1);
	fake_reset();
	/* the fake reads every port/type enabled; the defaults leave
	 * multicast off on lan and pon */
	CHECK(storm_drift(&c1, &h->rt.ro) == 2);
	fake.storm_off = 1;
	CHECK(storm_drift(&c1, &h->rt.ro) == 6);
	set1(&c1, "switch.storm_control.ports", "[]", err, sizeof(err));
	CHECK(storm_drift(&c1, &h->rt.ro) == 0);
	fake.storm_off = 0;
	CHECK(storm_drift(&c1, &h->rt.ro) == 8);
	/* the meter index of each enabled port/type (3 types on 2 ports),
	 * and the one meter's rate */
	cfg_init(&c1);
	fake.storm_idx = 3;
	CHECK(storm_drift(&c1, &h->rt.ro) == 2 + 6);
	fake.storm_idx = 0;
	fake.meter_rate = 5;
	CHECK(storm_drift(&c1, &h->rt.ro) == 2 + 1);
	fake.meter_rate = 0;
	/* the multicast limit on: its enables now match, and it shares the
	 * 1000 meter; no global per-type enable is read */
	set1(&c1, "switch.storm_control.multicast", "1000", err, sizeof(err));
	CHECK(storm_drift(&c1, &h->rt.ro) == 0);
	/* a second rate takes the next meter down (index 12): every port/type
	 * on it reads 13, and its meter reads 1000 */
	set1(&c1, "switch.storm_control.multicast", "64", err, sizeof(err));
	CHECK(storm_drift(&c1, &h->rt.ro) == 2 + 1);
	/* kbps: the switch holds a bit-mode rate in steps of 8 (rate >> 3)
	 * and reads back 1000 for 1001; that is no drift. 999 reads back 992,
	 * so a switch reading 1000 drifted. */
	cfg_init(&c1);
	set1(&c1, "switch.storm_control.unit", "kbps", err, sizeof(err));
	set1(&c1, "switch.storm_control.broadcast", "1001", err, sizeof(err));
	set1(&c1, "switch.storm_control.unknown_unicast", "1001", err, sizeof(err));
	set1(&c1, "switch.storm_control.unknown_multicast", "1001", err, sizeof(err));
	fake.meter_bits = 1;
	CHECK(storm_drift(&c1, &h->rt.ro) == 2);
	set1(&c1, "switch.storm_control.broadcast", "999", err, sizeof(err));
	set1(&c1, "switch.storm_control.unknown_unicast", "999", err, sizeof(err));
	set1(&c1, "switch.storm_control.unknown_multicast", "999", err, sizeof(err));
	CHECK(storm_drift(&c1, &h->rt.ro) == 2 + 1);
	fake.meter_bits = 0;
}

/* The ARP copy: an RG ACL (LAN port, ethertype 0x0806, weight 500,
 * action 4), looked for in RG's table and added when gone; a failed add
 * is counted. And the fake: with pf_rg.ko loaded, as on every 2IY3, a
 * raw switch ACL entry add answers EPERM, as the stick did. */
static void test_pin_arp(void)
{
	struct hw *h = fake_hw();
	struct rt_rg_acl a;
	uint8_t b[RT_BUF_MAX];

	unlink(odi_path(P_ARPFAIL));
	pin_arp_rule(&a);
	CHECK(a.fields_hi == 0 && a.fields_lo == (RT_ACL_F_INGRESS_PORT | RT_ACL_F_ETHERTYPE) &&
	      a.weight == 500 && a.port_mask == 1 && a.ethertype == 0x0806 &&
	      a.ethertype_mask == 0xffff && a.action == RT_ACL_TRAP_TO_PS && a.qos_actions == 0);
	/* there (the fake's index 1): nothing added */
	fake_reset();
	CHECK(pin_rg_find(&h->rt.ro, &a) == 1);
	CHECK(pin_arp(h, 0, "", NULL) == 0 && fake.nsets == 0);
	/* odi init adds it without looking */
	CHECK(pin_arp(h, 1, "", NULL) == 1 && fake.nsets == 1 && fake.sets[0].call == RT_RG_ACL_ADD);
	{
		struct rt_rg_acl d;

		rt_dec_rg_acl(fake.sets[0].buf, &d);
		CHECK(d.fields_lo == a.fields_lo && d.weight == 500 && d.port_mask == 1 &&
		      d.ethertype == 0x0806 && d.action == RT_ACL_TRAP_TO_PS);
	}
	/* gone: added again, then found (index 2) */
	fake_reset();
	setenv("FAKE_ARP_GONE", "1", 1);
	CHECK(pin_rg_find(&h->rt.ro, &a) == -1);
	CHECK(pin_arp(h, 0, "", NULL) == 1 && fake.nsets == 1);
	CHECK(pin_rg_find(&h->rt.ro, &a) == 2 && pin_arp(h, 0, "", NULL) == 0);
	/* the add fails: -1, counted */
	fake_reset();
	setenv("FAKE_RG_FAIL", "rtk_rg_aclFilterAndQos_add", 1);
	CHECK(pin_arp_fails() == 0);
	CHECK(pin_arp(h, 0, "", NULL) == -1 && pin_arp(h, 1, "", NULL) == -1);
	CHECK(pin_arp_fails() == 2);
	unsetenv("FAKE_RG_FAIL");
	unsetenv("FAKE_ARP_GONE");
	unlink(odi_path(P_ARPFAIL));
	/* a raw switch ACL add: taken without pf_rg, EPERM with it */
	fake_reset();
	memset(b, 0, sizeof(b));
	rt_enc(b, RT_ACL_ENTRY_ADD);
	rt_put32(b + RT_ACL_ENTRY, 10u << 16);
	rt_put32(b + RT_ACL_ENTRY + 0xfc, 1);
	CHECK(rt_do_set(&h->rt, RT_ACL_ENTRY_ADD, b) == 0);
	fake.pf_rg = 1;
	CHECK(rt_do_set(&h->rt, RT_ACL_ENTRY_ADD, b) == -EPERM);
	fake_reset();
}

/* The management trap: its action (only the debug build reads a file),
 * and the daemon's check against RG's ACL table. */
static void test_mgmt_trap(void)
{
	static const uint8_t kmac[6] = { 0x00, 0xe0, 0x4c, 0x86, 0x70, 0x01 };
	const char *t = getenv("TMPDIR");
	struct hw *h = fake_hw();
	struct rt_rg_acl a;
	char dir[256], p[300];
	FILE *f, *o = fopen("/dev/null", "w");
	int i;
	static const struct {
		const char *text;
		int want;
	} files[] = {
		{ "2\n", RT_ACL_TRAP },
		{ "4", RT_ACL_TRAP_TO_PS },
		{ "off\n", -1 },
		{ "", RT_ACL_TRAP_TO_PS },
		{ "3", RT_ACL_TRAP_TO_PS },
		{ "offf", RT_ACL_TRAP_TO_PS },
	};

	CHECK(o != NULL);
	if (!o)
		return;
	CHECK(mgmt_trap_action(NULL) == RT_ACL_TRAP_TO_PS);
	snprintf(dir, sizeof(dir), "%s/odi-trap-XXXXXX", t ? t : ".");
	CHECK(mkdtemp(dir) != NULL);
	snprintf(p, sizeof(p), "%s/trap-action", dir);
	CHECK(mgmt_trap_action(p) == RT_ACL_TRAP_TO_PS); /* no file */
	for (i = 0; i < (int)(sizeof(files) / sizeof(files[0])); i++) {
		CHECK((f = fopen(p, "w")) != NULL);
		if (!f)
			continue;
		fputs(files[i].text, f);
		fclose(f);
		CHECK(mgmt_trap_action(p) == files[i].want);
	}
	unlink(p);
	rmdir(dir);

	/* rtk_rg_aclFilterAndQos_del(idx): set 13227, the index in 4 bytes */
	{
		uint8_t b[RT_BUF_MAX];

		CHECK(rt_calls[RT_RG_ACL_DEL].opt == 13227 && rt_calls[RT_RG_ACL_DEL].len == 4 &&
		      rt_calls[RT_RG_ACL_DEL].dir == 's' && !rt_calls[RT_RG_ACL_DEL].verified);
		memset(b, 0xee, sizeof(b));
		rt_enc(b, RT_RG_ACL_DEL);
		CHECK(b[0] == 0 && b[3] == 0);
	}
	/* in the table (the fake's index 0): nothing added */
	fake_reset();
	CHECK(mgmt_trap_check(h, o) == 0);
	CHECK(fake.nsets == 0);
	/* gone (index 0 empty, the ARP copy at 1, a QoS rule at 2): the walk
	 * passes the rules that are not it, then the trap is added again, LAN
	 * port to the kernel's br0 MAC, action 4, and the next check finds it
	 * (index 3) */
	fake.acl_gone = 1;
	{
		uint8_t b[RT_BUF_MAX];

		memset(&a, 0, sizeof(a));
		a.fields_lo = RT_ACL_F_INGRESS_PORT;
		a.port_mask = 1;
		a.action = RT_ACL_QOS;
		rt_enc_rg_acl(b, &a);
		CHECK(rt_do_rg(&h->rt, RT_RG_ACL_ADD, b) == 0 && rt_dec_rg_acl_idx(b) == 2);
	}
	CHECK(mgmt_trap_check(h, o) == 1);
	CHECK(fake.nsets == 2 && fake.sets[1].call == RT_RG_ACL_ADD);
	rt_dec_rg_acl(fake.sets[1].buf, &a);
	CHECK(a.fields_hi == 0 && a.fields_lo == (RT_ACL_F_INGRESS_PORT | RT_ACL_F_DMAC) &&
	      a.weight == 500 && a.port_mask == 1 && !memcmp(a.dmac, kmac, 6) &&
	      !memcmp(a.dmac_mask, "\xff\xff\xff\xff\xff\xff", 6) &&
	      a.action == RT_ACL_TRAP_TO_PS && a.qos_actions == 0);
	CHECK(mgmt_trap_check(h, o) == 0);
	CHECK(fake.nsets == 2);
	/* an empty table: added every time */
	fake_reset();
	fake.acl_gone = 2;
	CHECK(mgmt_trap_check(h, o) == 1 && mgmt_trap_check(h, o) == 1 && fake.nsets == 2);
	/* a find that answers the last possible index: the walks stop there
	 * (no index + 1 overflow), the trap walk and `odi probe bridge`'s */
	fake_reset();
	fake.acl_gone = 3;
	CHECK(mgmt_trap_check(h, o) == 1 && fake.nsets == 1);
	{
		struct hw_ro ro = hw_readonly(h);
		char *pb = NULL;
		size_t pn = 0;
		FILE *po = open_memstream(&pb, &pn);

		CHECK(po != NULL);
		if (po) {
			probe_bridge(&ro, po);
			fclose(po);
			CHECK(pb && strstr(pb, "rg-acl 2147483647 ") != NULL);
			CHECK(pb && !strstr(pb, "rg-acl -2147483648 "));
			CHECK(pb && !strstr(pb, "rg-acl none"));
			free(pb);
		}
	}
	/* the add fails: -1 */
	setenv("FAKE_RG_FAIL", "rtk_rg_aclFilterAndQos_add", 1);
	CHECK(mgmt_trap_check(h, o) == -1);
	unsetenv("FAKE_RG_FAIL");
	fake_reset();
	/* RG storm and interface finds that answer the last possible index:
	 * `odi probe bridge`'s walks and `odi probe`'s interface walk print
	 * that entry once and stop (no index + 1 overflow or wrap) */
	fake_reset();
	fake.find_last = 1;
	{
		struct hw_ro ro = hw_readonly(h);
		char *pb = NULL;
		size_t pn = 0;
		FILE *po = open_memstream(&pb, &pn);
		const char *p1;

		CHECK(po != NULL);
		if (po) {
			probe_bridge(&ro, po);
			fclose(po);
			p1 = pb ? strstr(pb, "\nrg-storm 2147483647 ") : NULL;
			CHECK(p1 != NULL && !strstr(p1 + 1, "\nrg-storm "));
			p1 = pb ? strstr(pb, "\nrg-intf 2147483647 ") : NULL;
			CHECK(p1 != NULL && !strstr(p1 + 1, "\nrg-intf "));
			CHECK(pb && !strstr(pb, "-2147483648"));
			free(pb);
		}
		pb = NULL;
		pn = 0;
		po = open_memstream(&pb, &pn);
		CHECK(po != NULL);
		if (po) {
			(void)probe_run(&ro, 0, po);
			fclose(po);
			p1 = pb ? strstr(pb, "value index=2147483647 as a LAN interface") : NULL;
			CHECK(p1 != NULL && !strstr(p1 + 1, "value index="));
			free(pb);
		}
	}
	/* a WAN interface (is_wan @0x20) is named as one, not decoded as
	 * a LAN interface */
	fake_reset();
	fake.wan_intf = 1;
	{
		struct hw_ro ro = hw_readonly(h);
		char *pb = NULL;
		size_t pn = 0;
		FILE *po = open_memstream(&pb, &pn);

		CHECK(po != NULL);
		if (po) {
			probe_bridge(&ro, po);
			fclose(po);
			CHECK(pb && strstr(pb, "\nrg-intf 0 vlan=4009 ") != NULL);
			CHECK(pb &&
			      strstr(pb, "\nrg-intf 1 wan type=bridge mac=00:e0:4c:86:70:02\n"));
			CHECK(pb && !strstr(pb, "\nrg-intf 1 vlan="));
			free(pb);
		}
		pb = NULL;
		pn = 0;
		po = open_memstream(&pb, &pn);
		CHECK(po != NULL);
		if (po) {
			(void)probe_run(&ro, 0, po);
			fclose(po);
			CHECK(pb && strstr(pb, "value index=1 is a WAN interface (is_wan @0x20): "
					       "wan_type=3 (bridge) mac=00:e0:4c:86:70:02"));
			CHECK(pb && !strstr(pb, "value index=1 as a LAN interface"));
			free(pb);
		}
	}
	fake_reset();
	fclose(o);
}

/* The SNMP and health tests share CHECK and the counters: one
 * translation unit. */
#include "unit_snmp.c" /* NOLINT(bugprone-suspicious-include) */
#include "unit_health.c" /* NOLINT(bugprone-suspicious-include) */

int main(void)
{
	test_toml();
	test_registry();
	test_validators();
	test_omci_files();
	test_cfg();
	test_plan();
	test_argv();
	test_confirm();
	test_rtdrv();
	test_apply_port();
	test_apply_storm();
	test_env();
	test_util();
	test_atomic();
	test_md5();
	test_versions();
	test_flash();
	test_import();
	test_fw_banks();
	test_storm_drift();
	test_mgmt_trap();
	test_apply_l2();
	test_guard();
	test_guard_frames();
	test_lock_cloexec();
	test_log();
	test_dns();
	test_sntp();
	test_clock();
	test_safe();
	test_backup();
	test_guard_state();
	test_snmp();
	test_health();
	test_pin_arp(); /* after the tests that set ODI_RUN_DIR: it caches the paths */
	printf("unit: %d checks, %d failed\n", checks, fails);
	return fails != 0;
}
