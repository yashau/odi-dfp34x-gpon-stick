# Custom firmware: build

Sources of the DFP-34X-2IY3's custom firmware. The stock kernel and Realtek
blobs are kept; the programs here are built from source.

## Build

Needs Docker and a POSIX shell.

```sh
fw/build.sh
```

This:

1. builds the builder image if it's missing (`fw/build/Dockerfile`: Debian,
   the cross toolchain, qemu-user). The toolchain takes 15-25 minutes; the image
   is tagged `dfp34x-builder:<hash of fw/build/>` and reused until a file in
   `fw/build/` changes;
2. builds static BusyBox (`fw/busybox/config`) and dropbear
   (`fw/dropbear/localoptions.h`) into `fw/out/`; runs odi's host tests
   (`make -C fw/odi test`, under ASan and UBSan) and builds `fw/out/odi`;
3. audits every binary in `fw/out/` (`fw/build/audit.sh`);
4. checks the toolchain and audit themselves (`fw/scripts/test-audit.sh`);
5. runs the binaries under qemu-user (`fw/scripts/smoke.sh`);
6. tests the image assembler on a synthetic stock rootfs
   (`fw/scripts/test-image.sh`).

`ODI_DEBUG=1 fw/build.sh` (and `ODI_DEBUG=1 fw/build-image.sh ...`) builds
the debug flavour instead: odi built with `make DEBUG=1`, versioned
`<VERSION>-debug+g<commit>`, and an image with `fw/image/debug` laid over
`fw/image/root` (a persistent boot log for trial boots; see
[first-flash.md, Debug image](../docs/first-flash.md#debug-image)). Without
it the build is the normal one, byte for byte. Step 2 also runs
`fw/scripts/test-debug.sh`, the debug image's script against odi's debug
host build, in either flavour.

`fw/build.sh image` only makes the image; `fw/build.sh tag` prints its tag;
`fw/build.sh vars` prints the version, commit and timestamp a build embeds.
Downloads are cached in `fw/dl/`. CI (`.github/workflows/ci.yml`) runs the same
script, with the image cached between runs.

### Versioning

The firmware's version is `fw/VERSION` (semver, `0.1.0`) plus the commit it
was built from: `fw/build.sh` stamps `ODI_VERSION=<VERSION>+g<12 hex digits
of the commit>`, with `.dirty` appended when the tree has uncommitted changes,
for example `0.1.0+g411080a1b2c3`. Outside a git checkout it is
`<VERSION>+unknown`; an `ODI_VERSION` already in the environment is used as
it is (letters, digits and `._+-`, at most 64). That one value is what `odi
--version`, `odi version`, `/etc/odi/manifest`, SNMP (sysDescr and odi's
version object), the `/metrics` odi version label and backups show. Bump
`fw/VERSION` by hand, following semver; there are no git tags or releases.
`smoke.sh` and `test-image.sh` check that the binary and the manifest carry
the stamped form.

Host-side tools (Python, shellcheck, actionlint, clang-format) are pinned in
`mise.toml`; `tools/check-shell.sh` runs `sh -n` and shellcheck on every shell
script. It also enforces one rule for scripts: a script the docs run by path
(`fw/build-image.sh ...`) has a `#!` line and is mode 755 in git
(`git update-index --chmod=+x`); one that is not executable is written
`sh <script>` in the docs.

## Checking odi

`fw/odi` (the `odi` program) is built with a strict warning set under
`-Werror`, for the MIPS cross build and for every host build, with both GCC
and clang. The Makefile has one target per check, and each one fails on any
finding. The checks run in the lint image, `fw/lint/Dockerfile`. It holds
GCC 15, clang/LLVM 21 (clang-tidy, scan-build, the sanitizer runtimes,
libFuzzer, llvm-cov), cppcheck, Valgrind and AFL++, each pinned to a version
from a dated Ubuntu snapshot. `fw/lint.sh` builds the image if it is missing
and runs make targets in it:

```sh
fw/lint.sh                    # everything CI runs (make check)
fw/lint.sh lint               # analyze, tidy, scan, cppcheck
fw/lint.sh sanitize           # clang ASan+UBSan, MSan, Valgrind
fw/lint.sh -j4 fuzz-ci        # every fuzzer for FUZZ_TIME seconds (60), 4 at once
fw/lint.sh cov                # coverage report
fw/lint.sh fuzz FUZZER=xml FUZZ_TIME=3600   # one long fuzzing run
```

| Target | What it does |
| --- | --- |
| `test` | unit and the shell suites (`SUITES`: `tests/cli.sh`, `boot.sh`, `guard.sh`, `lognet.sh`, `debug.sh`) with GCC ASan+UBSan (no recovery), `_FORTIFY_SOURCE=3`, `-fstack-protector-strong`; replays every fuzz seed; checks `coverage.tsv` (`tests/coverage.sh`). `fw/build.sh` runs it too. |
| `analyze` | GCC `-fanalyzer` on every file, built both with fake and with real hardware. |
| `tidy` | clang-tidy with `fw/odi/.clang-tidy`. Each disabled check has a comment saying why. |
| `scan` | clang's scan-build with the security, unix and nullability checkers. |
| `cppcheck` | `--enable=all --inconclusive`; `fw/odi/cppcheck.supp` gives the reason for each suppression. |
| `format-check` / `format` | clang-format with `fw/odi/.clang-format`. These run on the host with mise's clang-format, not in the lint image: `mise exec -- make -C fw/odi format`. |
| `test-clang`, `test-msan`, `test-valgrind` | the suites under clang ASan+UBSan (with implicit-conversion, local-bounds, nullability), MSan, and Valgrind memcheck (leaks, fds, origins). `sanitize` runs all three. |
| `fuzz-ci`, `fuzz`, `afl` | libFuzzer harnesses `fuzz/fuzz_*.c`, one per untrusted-input parser: TOML config, vendor XML import, U-Boot env, the RTDRV and procfs decoders, CLI argv, SNMP request datagrams, image manifests, `/metrics` HTTP requests. `fuzz_apply` runs the config life cycle: `odi init` on an arbitrary `odi.toml`, then `config apply` of an arbitrary `pending.toml` (and `applied.toml`); it checks that an invalid config changes nothing, that `applied.toml` ends equal to what was applied, and that a second apply writes no hardware. `fuzz` runs one for as long as you like, `afl` runs it under AFL++. |
| `cov` | llvm-cov over the host suites: `build/cov/report.txt`, `build/cov/html/`. Fails when the lines of `src/` covered fall below `COV_MIN` (80 %). |
| `DEBUG=1 <target>` | any of the above on the debug build (`-DODI_DEBUG`, `src/dbg.c`). `test` also runs every suite on a debug `odi-host` (`test-debug`), and `lint` runs the analysers on the debug build too (`lint-debug`). |

Results land in `fw/odi/build/` (git-ignored). Fuzzers keep the inputs they
find in `build/fuzz/corpus/<name>/` and write crashes to
`build/fuzz/crash-*`. A crash is a bug: fix it, and add the input to
`fw/odi/fuzz/corpus/<name>/` (synthetic data only), so that `make test`
replays it from then on. The checked-in seeds are small, made-up inputs.

`fw/lint.sh` runs the container with `seccomp=unconfined`. MSan needs
`personality(ADDR_NO_RANDOMIZE)`, and Docker's default seccomp profile
refuses that call. With GCC and the clang-format from mise on the host,
`make -C fw/odi test format-check` runs without Docker.

CI runs each group as its own job: static, sanitize, fuzz and coverage,
plus static-debug (`lint-debug`) and sanitize-debug (`DEBUG=1 sanitize
fuzz-replay`). A
weekly workflow (`.github/workflows/fuzz-weekly.yml`, also run by hand) fuzzes
every harness for 30 minutes (`fuzz-ci FUZZ_TIME=1800`). The
format check runs in the lint job, with mise. The
lint image is cached the same way as the builder image. The coverage HTML and
the fuzz logs are uploaded as artifacts. A change that touches only docs
(`*.md`, `LICENSE`, `.gitignore`) runs just the lint job: CI's first job,
`changes`, skips the image, odi, firmware and SNMP jobs. A change to
`docs/odi-reference.md` still runs the reference job, and
`fw/odi/coverage.md` counts as code (tests/coverage.sh checks it).

## Image

```sh
fw/build-image.sh <stock-rootfs-dump.bin> <authorized_keys> <rootfs.bin>
```

builds `fw/out/` and then the rootfs (docs/custom-firmware.md): it takes
exactly the files listed in `fw/image/keep` (the vendor OMCI stack, its
libraries and modules) from your own stock rootfs dump (the `r0` or `r1`
partition, from `tools/stick-nc.py dump`), adds BusyBox, dropbear, odi (also
installed as the `nv` and `flash` shims; the stock `nv` becomes `nv.real`) and
`fw/image/root/` (inittab, `rcS`, `/etc` files), bakes `<authorized_keys>` in as
`/etc/odi/authorized_keys`, and packs it as squashfs (LZMA, 128 KiB blocks).
It fails if the image doesn't fit the 2512 KiB rootfs partition with 64 KiB
to spare (`MIN_FREE`), and prints a size breakdown and the padded MD5 for
`tools/flash-inactive-bank.sh`.

Builds are reproducible: the binaries, and the image for a given dump and
keys file, are byte-identical for the same commit. Embedded timestamps
(BusyBox's banner, the squashfs) are `SOURCE_DATE_EPOCH`, which `fw/build.sh`
and `fw/build-image.sh` set to the last commit's time unless it is set already;
odi's version is `fw/VERSION` plus the commit ([Versioning](#versioning)).

`fw/scripts/check-image.sh` then checks the image: no web UI, telnetd, diag,
configd, mib tools and the like; our three binaries pass the audit; every
other ELF is from the keep list and finds its interpreter and NEEDED
libraries; and the manifest. The tree is written to `<rootfs.bin>.tree`.

Every image carries `/etc/odi/manifest` (device `dfp-34x-2iy3`, version,
commit, build time, and the sha256 of everything else in it,
`fw/scripts/payload-sha256.py`), and the build writes `<rootfs.bin>.manifest`
next to the image: the same, plus the image's size, sha256 and padded MD5.
`odi system firmware install --manifest <rootfs.bin.manifest>` refuses an
image without one or for another device; `odi version` shows the running
image's.

**The image contains the vendor's binaries: never commit or publish it, nor the
dump, nor anything taken out of it.**

## The CPU

The stick's Realtek RLX core is MIPS-I, big-endian, soft-float, and has two
gaps an ordinary MIPS toolchain trips over:

- **No `lwl`/`lwr`/`swl`/`swr`.** A stock GCC uses them for every unaligned
  access, e.g. a packed struct field, whatever the optimization flags. The
  toolchain is patched never to emit them
  (`fw/build/gcc-rlx-no-lwl-lwr.patch`); GCC then uses byte loads, as it does
  for MIPS R6.
- **No `rdhwr` emulation in the kernel.** musl reads its thread pointer with
  `rdhwr $29`; it's patched to keep it in a global
  (`fw/build/musl-rlx-tp.patch`). That is only valid for **single-threaded
  static programs**: don't build anything that uses threads or `__thread`.

qemu emulates all five instructions, so a binary that runs under qemu can still
crash on the stick: `fw/build/audit.sh` is the guard. It fails on any of them
(matched by encoding, so a raw `.word` is caught too), and on an executable that
isn't 32-bit big-endian MIPS-I, static and soft-float.

## Pinned sources

Every download is pinned by sha256 and checked by `fw/build/fetch.sh`:
the toolchain's in `fw/build/toolchain.sources`, the programs' in
`fw/sources`. The base image is pinned by tag and digest in the Dockerfile.

To update a program, change its line in `fw/sources` (file name, sha256 from a
download you've verified, URLs). For BusyBox, the build fails if
`fw/busybox/config` isn't complete for the new version and shows the
difference: regenerate the config with `make oldconfig` in the new BusyBox
tree, review the new options, and copy `.config` back.
