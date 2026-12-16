# Key-only SSH for the 2IY3

The 2IY3's firmware has telnet only. This adds a current dropbear (server and
`dropbearkey`, key login only, ed25519 host and user keys only, key exchange
by curve25519 or the post-quantum hybrids mlkem768x25519 and sntrup761x25519,
AES-CTR and ChaCha20-Poly1305) to the stick's own rootfs, plus the repo's [rc40](../stick/rc40)
boot hook. The result is the stock firmware with three additions:

| File | Purpose |
|------|---------|
| `/bin/dropbearmulti` (+ `dropbear`, `dropbearkey` links) | static, about 340 KB, fits the rootfs partition with room to spare after LZMA |
| `/etc/dropbear/authorized_keys` | your public keys, baked in (rebuild to change them); ssh-ed25519 only, the build refuses any other type |
| `/etc/init.d/rc40`, `/etc/init.d/rc41` | boot hook for `/var/config/rc.local`; [rc41](../stick/rc41) starts dropbear |

The host key is generated on first boot and kept in the config partition
(`/var/config/dropbear_ed25519_host_key`), so it survives reflashing.

## Why a custom toolchain

The CPU is a Realtek RLX core: MIPS-I, big-endian, soft-float. Two things stop an
off-the-shelf static MIPS binary from running:

- **No `lwl`/`lwr`/`swl`/`swr`.** GCC uses these for unaligned accesses
  (packed structs, merged byte loads), and the core faults on them. The
  toolchain's GCC is patched never to emit them.
- **No `rdhwr` emulation.** musl reads its thread pointer with `rdhwr $29`,
  which the stick's kernel doesn't emulate, so a binary dies on its first
  thread-pointer access. The build patches musl to keep the thread pointer in a
  global variable. That's only valid for single-threaded static programs, which
  dropbear is.

The build audits the final binary for all five instructions and fails if any
remain. `objdump` prints `rdhwr $29` as the raw word `7c03e83b`. The toolchain
is shared with the custom firmware; see [fw/README.md](../fw/README.md).

## Build

Needs Docker. The first run builds the firmware's builder image, with a
musl-cross-make GCC for `mips-linux-muslsf` and `--with-arch=mips1` (15–25
minutes); later runs reuse it.

1. Dump the running rootfs from the stick (bank 1, `mtd7`), with the telnet
   bridge running:

   ```sh
   python tools/stick-nc.py dump backup config:3:3c000 k0:4:14c000 r0:5:274000 \
       k1:6:14c000 r1:7:274000
   ```

   Keep the whole `backup/` directory: it's the way back.

2. Build:

   ```sh
   tools/build-ssh-firmware.sh backup/r1.bin ~/.ssh/id_ed25519.pub rootfs-ssh.bin
   ```

   It prints the image size and the expected padded MD5.

Sources: [fw/build/](../fw/build/) (toolchain and its patches, audit),
[fw/dropbear/localoptions.h](../fw/dropbear/localoptions.h) (dropbear options),
[tools/dropbear/build-rootfs.sh](../tools/dropbear/build-rootfs.sh) (rootfs
assembly).

## Flash

Same procedure as [firmware-mod.md](firmware-mod.md), over the telnet bridge
instead of SSH:

```sh
python tools/stick-nc.py push rootfs-ssh.bin flash-inactive-bank.sh   # rename the image to rootfs-mod.bin first
python tools/stick-telnet-bridge.py run '(sh /var/tmp/flash-inactive-bank.sh <padded-md5> > /var/tmp/flash.log 2>&1; echo EXIT=$? >> /var/tmp/flash.log) &'
python tools/stick-telnet-bridge.py run 'cat /var/tmp/flash.log'      # until EXIT= appears
python tools/stick-telnet-bridge.py run reboot
```

The script writes bank 0 (kernel copied from the running bank), verifies both
against their MD5s and arms a one-time trial boot. After the reboot:

```sh
ssh admin@<stick-ip> 'grep -o "root=31:[57]" /proc/cmdline; nv setenv sw_commit 0'
```

`root=31:5` confirms bank 0 is running; `sw_commit 0` makes it permanent. If
SSH doesn't come up, a power cycle returns to the untouched stock bank.

Every 2IY3 seen so far has byte-identical firmware partitions, so one image can
be reused across sticks; compare `md5sum /dev/mtdblock7` with your dump before
flashing someone else's image.
