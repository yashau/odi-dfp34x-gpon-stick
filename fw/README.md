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
5. runs the binaries under qemu-user (`fw/scripts/smoke.sh`).

`fw/build.sh image` only makes the image; `fw/build.sh tag` prints its tag.
Downloads are cached in `fw/dl/`. CI (`.github/workflows/ci.yml`) runs the same
script, with the image cached between runs.

Host-side tools (Python, shellcheck, actionlint) are pinned in `mise.toml`;
`tools/check-shell.sh` runs `sh -n` and shellcheck on every shell script.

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
