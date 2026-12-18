/* Fuzz the config life cycle: `odi init` boots on an arbitrary odi.toml,
 * then `odi config apply` applies an arbitrary pending.toml, against the
 * fake backend in fresh config and run directories.
 *
 * The input is a flags byte, then up to three NUL-separated files:
 * odi.toml, pending.toml, applied.toml. A file is written only if its
 * flag is set (an empty segment is then an empty file). applied.toml is
 * written after init (which rewrites it from odi.toml), as if earlier
 * applies had moved the running config away from the startup one; the
 * fake hardware is moved with it (apply_run from what init applied), as
 * those applies would have left it.
 *
 * Properties, beyond no crash or UB:
 *   - a pending.toml that does not load or validate changes nothing:
 *     apply fails, applied.toml and the fake hardware are untouched;
 *   - a successful apply leaves applied.toml equal to pending.toml;
 *   - apply is idempotent: the same pending.toml applied again succeeds
 *     with no hardware writes and leaves applied.toml as it was;
 *   - a --confirm apply that fails rolls back: every hardware target it
 *     wrote holds the value it held before (the fake tracks them). The
 *     rollback restores applied.toml, so this holds only where the
 *     hardware matched applied.toml before the apply: not when moving the
 *     fake to a written applied.toml failed part-way. */
#include "fuzz.h"

#include <unistd.h>

#include "../tests/fake_hw.h"

int odi_main(int argc, char **argv);
#define main odi_main
#include "../src/main.c" /* NOLINT(bugprone-suspicious-include): main.c's static commands */
#undef main

enum {
	F_STARTUP = 1,   /* write odi.toml */
	F_PENDING = 2,   /* write pending.toml */
	F_APPLIED = 4,   /* write applied.toml after init */
	F_YES = 8,       /* config apply --yes */
	F_CONFIRM = 16,  /* config apply --confirm 5m */
};

static const char *dir;

/* atomic_write() syncs every file and its directory: on a disk that is
 * most of an input's time, and durability is not what this tests. */
int fsync(int fd)
{
	(void)fd;
	return 0;
}

/* What the hardware has been told: every write, restart and reboot. */
struct hwseen {
	int writes, restarts, reboots;
};

static struct hwseen hw_seen(void)
{
	struct hwseen s = { fake.nwrites, fake.restarts, fake.reboots };

	return s;
}

static int hw_same(struct hwseen a, struct hwseen b)
{
	return a.writes == b.writes && a.restarts == b.restarts && a.reboots == b.reboots;
}

static void put(const char *path, const char *text, size_t len)
{
	FILE *f = fopen(path, "w");

	if (!f || (len && fwrite(text, 1, len, f) != len) || fclose(f))
		abort();
}

/* The file's bytes into buf; the length, or -1 if there is no file. */
static long slurp(const char *path, char *buf, size_t cap)
{
	FILE *f = fopen(path, "r");
	size_t n;

	if (!f)
		return -1;
	n = fread(buf, 1, cap, f);
	fclose(f);
	if (n == cap)
		abort(); /* larger than any config odi writes */
	return (long)n;
}

/* Empty the sandbox, and give init a root with a config partition. */
static void reset(void)
{
	static const char *const sub[] = { "cfg", "run", "root", "root/proc", NULL };
	static const char mtd[] = "dev:    size   erasesize  name\n"
				  "mtd1: 00000400 00001000 \"env\"\n"
				  "mtd3: 00100000 00001000 \"config\"\n";
	static const char cmdline[] = "console=ttyS0,57600 root=31:5 rootfstype=squashfs\n";
	char p[512];
	int k;

	fuzz_rm_dir();
	if (mkdir(dir, 0700) && errno != EEXIST)
		abort();
	for (k = 0; sub[k]; k++) {
		snprintf(p, sizeof(p), "%s/%s", dir, sub[k]);
		if (mkdir(p, 0700))
			abort();
	}
	snprintf(p, sizeof(p), "%s/root/proc/mtd", dir);
	put(p, mtd, sizeof(mtd) - 1);
	snprintf(p, sizeof(p), "%s/root/proc/cmdline", dir);
	put(p, cmdline, sizeof(cmdline) - 1);
	unlock_run();
	fake_reset();
}

static int run(int argc, char **argv)
{
	int rc = odi_main(argc, argv);

	unlock_run();
	return rc;
}

static int apply(unsigned flags)
{
	static char a0[] = "odi", a1[] = "config", a2[] = "apply", yes[] = "--yes",
		    conf[] = "--confirm", t[] = "5m";
	char *argv[8] = { a0, a1, a2 };
	int n = 3;

	if (flags & F_YES)
		argv[n++] = yes;
	if (flags & F_CONFIRM) {
		argv[n++] = conf;
		argv[n++] = t;
	}
	argv[n] = NULL;
	return run(n, argv);
}

/* The signature is libFuzzer's. */
int LLVMFuzzerInitialize(int *argc, char ***argv) /* NOLINT(readability-non-const-parameter) */
{
	char p[512];

	(void)argc;
	(void)argv;
	dir = fuzz_tmpdir("apply");
	snprintf(p, sizeof(p), "%s/cfg", dir);
	setenv("ODI_CONFIG_DIR", p, 1);
	snprintf(p, sizeof(p), "%s/run", dir);
	setenv("ODI_RUN_DIR", p, 1);
	snprintf(p, sizeof(p), "%s/root", dir);
	setenv("ODI_FAKE_ROOT", p, 1);
	snprintf(p, sizeof(p), "%s/baked_keys", dir);
	setenv("ODI_BAKED_KEYS", p, 1);
	setenv("ODI_NO_TIMER", "1", 1);
	setenv("ODI_SSHD_DRYRUN", "1", 1);
	unsetenv("ODI_FAKE_LOG");
	/* No terminal (so no "Continue?" prompt), output discarded. */
	if (!freopen("/dev/null", "r", stdin) || !freopen("/dev/null", "w", stdout))
		abort();
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static char buf[3 * CFG_FILE_MAX], before[3 * CFG_FILE_MAX], after[3 * CFG_FILE_MAX];
	static char a0[] = "odi", a1[] = "init";
	static struct cfg want, got, ran, moved;
	static struct fake start;
	struct plan mp;
	int in_step = 1;
	char *argv[] = { a0, a1, NULL }, e[256];
	const char *seg[3] = { "", "", "" };
	size_t len[3] = { 0, 0, 0 }, o;
	unsigned flags;
	int k, rc, valid;
	long nb, na;
	struct hwseen hw;

	if (size < 1 || size > sizeof(buf))
		return 0;
	flags = data[0];
	memcpy(buf, data + 1, size - 1);
	buf[size - 1] = 0;
	for (k = 0, o = 0; k < 3 && o < size - 1; k++) {
		seg[k] = buf + o;
		len[k] = strlen(seg[k]);
		o += len[k] + 1;
	}
	reset();
	if (flags & F_STARTUP)
		put(odi_path(P_STARTUP), seg[0], len[0]);
	run(2, argv);
	/* init removes pending.toml and rewrites applied.toml. A written
	 * applied.toml stands for earlier applies: the hardware is moved
	 * there from what init ran, or marked out of step with it. */
	if (flags & F_APPLIED) {
		cfg_init(&ran);
		cfg_init(&moved);
		in_step = 0;
		if (load_applied(&ran) == 0) {
			put(odi_path(P_APPLIED), seg[2], len[2]);
			if (load_applied(&moved) == 0 && cfg_validate(&moved, e, sizeof(e)) == 0) {
				plan_build(&ran, &moved, &mp);
				in_step = apply_run(&mp, &ran, &moved, odi_hw(), stdout) == 0;
			}
		}
		put(odi_path(P_APPLIED), seg[2], len[2]);
	}
	if (flags & F_PENDING)
		put(odi_path(P_PENDING), seg[1], len[1]);

	/* What apply should make of pending.toml, by the same loader. */
	cfg_init(&want);
	valid = (flags & F_PENDING) &&
		cfg_load_file(&want, odi_path(P_PENDING), NULL, e, sizeof(e)) == 0 &&
		cfg_validate(&want, e, sizeof(e)) == 0;

	nb = slurp(odi_path(P_APPLIED), before, sizeof(before));
	hw = hw_seen();
	start = fake;
	rc = apply(flags);
	na = slurp(odi_path(P_APPLIED), after, sizeof(after));

	if ((flags & F_PENDING) && !valid) {
		FUZZ_ASSERT(rc != 0);
		FUZZ_ASSERT(na == nb && (na < 0 || !memcmp(before, after, (size_t)na)));
		FUZZ_ASSERT(hw_same(hw, hw_seen()));
		return 0;
	}
	/* a failed --confirm apply has rolled back what it wrote */
	if (valid && rc != 0 && (flags & F_CONFIRM) && in_step) {
		char key[48];

		if (fake_state_diff(&start, &fake, key, sizeof(key)))
			fprintf(stderr, "rollback left %s changed\n", key);
		FUZZ_ASSERT(!fake_state_diff(&start, &fake, key, sizeof(key)));
	}
	if (!valid || rc != 0)
		return 0;

	/* applied.toml now holds what was applied. */
	cfg_init(&got);
	FUZZ_ASSERT(na >= 0 &&
		    cfg_load_text(&got, after, (size_t)na, "applied.toml", NULL, e, sizeof(e)) == 0);
	for (k = 0; k < reg_nkeys; k++)
		FUZZ_ASSERT(cfg_key_equal(&want, &got, k));
	FUZZ_ASSERT(cfg_unknown_equal(&want, &got));

	/* The same again is a no-op. */
	put(odi_path(P_PENDING), seg[1], len[1]);
	hw = hw_seen();
	rc = apply(flags);
	FUZZ_ASSERT(rc == 0);
	FUZZ_ASSERT(hw_same(hw, hw_seen()));
	nb = slurp(odi_path(P_APPLIED), before, sizeof(before));
	FUZZ_ASSERT(nb == na && !memcmp(before, after, (size_t)na));
	return 0;
}
