/* Fuzz everything that decodes what the kernel hands back: the RTDRV
 * struct decoders (rtdrv.c) through their users (`odi show`, `odi probe`,
 * show.c), /proc/mtd, the host-facing EEPROM (/proc/lan_sds/eeprom,
 * sfp_a0_parse(), also on the whole input) and the U-Boot environment
 * partitions behind the bank lines (show.c env_load(), fw.c
 * fw_banks()). The input is the kernel's side of the conversation,
 * consumed in call order: per RTDRV get one byte choosing the result
 * (0 ok, 1 -errno, 2 RT_ERR) and on success the struct's bytes; per
 * file read a 16-bit length and the bytes. */
#include "fuzz.h"

#include <errno.h>

#include "../src/cfg.h"
#include "../src/fw.h"
#include "../src/hw.h"
#include "../src/show.h"

static struct fuzz_stream in;

static int get(void *ctx, int opt, void *buf, unsigned len)
{
	(void)ctx;
	(void)opt;
	switch (fuzz_u8(&in) % 3) {
	case 1: return -EIO;
	case 2: return 0x1003;
	default: break;
	}
	fuzz_take(&in, buf, len);
	return 0;
}

static long read_file(void *ctx, const char *path, char *buf, unsigned long cap)
{
	unsigned long n;

	(void)ctx;
	(void)path;
	n = (unsigned long)fuzz_u8(&in) << 8;
	n |= fuzz_u8(&in);
	if (n == 0xffff)
		return -ENOENT;
	if (n > cap)
		n = cap;
	return (long)fuzz_take(&in, buf, n);
}

static int find_pid(void *ctx, const char *comm)
{
	(void)ctx;
	(void)comm;
	return fuzz_u8(&in) & 1 ? 1234 : 0;
}

/* The signature is libFuzzer's. */
int LLVMFuzzerInitialize(int *argc, char ***argv) /* NOLINT(readability-non-const-parameter) */
{
	const char *dir = fuzz_tmpdir("rtdrv");

	(void)argc;
	(void)argv;
	/* show_status() reads the confirm state from the run directory: an
	 * empty one of our own. */
	setenv("ODI_RUN_DIR", dir, 1);
	setenv("ODI_CONFIG_DIR", dir, 1);
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct hw_ro h;
	struct banks b;
	FILE *out = fuzz_devnull();
	char err[160];

	{
		uint8_t a0[96];

		FUZZ_ASSERT(sfp_a0_parse((const char *)data, size, a0, sizeof(a0)) <= sizeof(a0));
	}
	in.p = data;
	in.n = size;
	memset(&h, 0, sizeof(h));
	h.rt.get = get;
	h.read_file = read_file;
	h.find_pid = find_pid;
	probe_run(&h, 1, out);
	show_status(&h, cfg_defaults(), out);
	show_identity(&h, cfg_defaults(), out);
	show_optics(&h, out);
	show_counters(&h, 3, 1, out);
	show_omci(&h, cfg_defaults(), out);
	if (fw_banks(&h, &b, err, sizeof(err)) == 0) {
		FUZZ_ASSERT(b.running == 0 || b.running == 1);
	}
	fw_status(&h, out);
	return 0;
}
