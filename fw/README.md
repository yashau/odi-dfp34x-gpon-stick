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

`fw/build.sh image` only makes the image; `fw/build.sh tag` prints its tag;
`fw/build.sh vars` prints the version, commit and timestamp a build embeds.
Downloads are cached in `fw/dl/`. CI (`.github/workflows/ci.yml`) runs the same
script, with the image cached between runs.

Host-side tools (Python, shellcheck, actionlint) are pinned in `mise.toml`;
`tools/check-shell.sh` runs `sh -n` and shellcheck on every shell script.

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
odi's version is `git describe --always --dirty`.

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
