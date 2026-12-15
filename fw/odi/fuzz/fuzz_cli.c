/* Fuzz odi's command line (main.c and the `flash` shim): the input is
 * argv[1..], NUL-separated; a ";" argument starts another command (up to
 * four, so set-then-apply sequences are reachable). The shim's arguments come from omci_app
 * (`flash set <KEY> <value>`, values from the OLT), the rest from a user
 * over SSH. Each input runs the whole command in-process against the fake
 * backend, in fresh config and run directories.
 *
 * Commands that only make sense as a process of their own are skipped:
 * `daemon` (loops) and `sshd` (execs dropbear). So are arguments naming
 * an absolute path or "..": `system firmware install <file>` opens what
 * it is given, and the fuzzer must not reach /dev or /proc. (Relative
 * paths only read the fuzzer's working directory.) */
#include "fuzz.h"

#include <unistd.h>

#include "../tests/fake_hw.h"

int odi_main(int argc, char **argv);
#define main odi_main
#include "../src/main.c" /* NOLINT(bugprone-suspicious-include): main.c's static commands */
#undef main

#define ARGV_MAX 24
#define CMDS_MAX 4

static const char *dir;

/* Empty the sandbox: no config, no run state left from the last input. */
static void reset(void)
{
	static const char *const sub[] = { "cfg", "run", "root", NULL };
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
	unlock_run();
	fake_reset();
}

/* The signature is libFuzzer's. */
int LLVMFuzzerInitialize(int *argc, char ***argv) /* NOLINT(readability-non-const-parameter) */
{
	char p[512];

	(void)argc;
	(void)argv;
	dir = fuzz_tmpdir("cli");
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
	/* No terminal, nothing to read on stdin, output discarded. */
	if (!freopen("/dev/null", "r", stdin) || !freopen("/dev/null", "w", stdout))
		abort();
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static char buf[4096], odi[] = "odi";
	char *argv[ARGV_MAX + 2];
	int argc, k;
	size_t o = 0;

	if (size >= sizeof(buf))
		return 0;
	memcpy(buf, data, size);
	buf[size] = 0;
	reset();
	/* Up to CMDS_MAX commands, one after another on the same sandbox. */
	for (k = 0; k < CMDS_MAX && o < size; k++) {
		int a;

		argc = 1;
		while (o < size && argc <= ARGV_MAX) {
			char *t = buf + o;

			o += strlen(t) + 1;
			if (!strcmp(t, ";"))
				break;
			argv[argc++] = t;
		}
		argv[0] = odi;
		argv[argc] = NULL;
		for (a = 1; argv[a]; a++)
			if (argv[a][0] == '/' || strstr(argv[a], ".."))
				return 0;
		if (argc > 1 && (!strcmp(argv[1], "daemon") || !strcmp(argv[1], "sshd")))
			return 0;
		odi_main(argc, argv);
		unlock_run();
	}
	return 0;
}
