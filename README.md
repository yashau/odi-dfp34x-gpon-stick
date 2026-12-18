# yMod for the ODI DFP-34X-2IY3

**yMod** is a replacement firmware for the ODI **DFP-34X-2IY3** GPON SFP
stick (the variant sold now), for running it in place of an ISP's ONT. It
keeps the stock kernel and the Realtek OMCI stack (the **stock base**,
`V1.1.4-250620`) and replaces everything else with one static C program,
[`odi`](docs/odi-cli.md), configured by one file,
[`/var/config/odi.toml`](docs/odi-toml.md). The stick is always a bridge.

ODI is the stick's manufacturer; the command, config keys and paths keep the
name `odi`.

## Status

| | |
|---|---|
| Stage | in trial on a live Calix AXOS OLT |
| Service | PPPoE confirmed, router tagging VLAN 10 (`vlan.mode = "auto"`) |
| Untagged router (`vlan.mode = "pvid"`) | built, pending a stick trial |
| Other sticks | the DFP-34X-2C3 runs the stock firmware with the boot hook ([stock-firmware.md](docs/stock-firmware.md)); the two differ in hardware and firmware, and yMod targets the 2IY3 only |

Anything marked unverified in the docs (`[unverified]` in `odi show`) has not
been proven on a stick yet.

## Features

| Area | yMod | Stock base |
|---|---|---|
| Config | one TOML file; `set` → `diff` → `apply [--confirm]` → `save`, with rollback | `lastgood*.xml` via `configd`, web UI |
| Access | SSH as root, key-only (ed25519; at most 2 interactive sessions, unlimited without a PTY), serial console | telnet (one session), web UI |
| Lockout safety | `--confirm <time>` on every change that can cut off management; rolls back unless confirmed, across a reboot too | none |
| Firmware upgrade | `odi system firmware install`: streamed to the inactive bank, MD5-checked against the build's manifest, trial boot, health guard, explicit commit | web UI upload |
| Boot safety | trial guard (reboots to the committed bank unless healthy), boot-loop safe mode | none |
| OLT image control | the OLT can't activate or commit images; software download always fails | OLT may replace the firmware |
| VLAN | `auto` (OLT rules) or `pvid` (untagged router) | auto, manual (manual PVID has no effect on the 2IY3) |
| Host SerDes | stock's auto search, or a fixed mode under `--confirm` | auto search |
| Switch | storm control (and re-asserting it against OMCI), max frame, MAC table, host port speed/duplex/pause | fixed storm-control defaults |
| Monitoring | `odi show`, SNMPv2c agent and traps, Prometheus `/metrics`, events | web UI |
| Logging and time | log ring in RAM, remote syslog (RFC 5424/3164), SNTP, saved clock | `syslogd` in RAM |
| PON watchdogs | CDR reset, optional host link drop while PON is down, optional stall recovery | `pondetect` |
| Backup | `odi system backup` / `restore` of identity, config and host key | none |
| Size | 1.45 MB rootfs, 1.1 MB free; no web server, router, DHCP or PPP code | 2.5 MB, 33 KB free |

## Quick start

Full runbook, with what each step should print and how to go back:
[docs/first-flash.md](docs/first-flash.md). In short:

1. **Back up** both banks and the config partition, MD5-checked
   (`tools/stick-nc.py dump` on the stock base). yMod is built from your own
   rootfs dump; no firmware image is in this repository.
2. **Build** (Docker; the first build compiles a toolchain, 15 to 25 minutes):

   ```sh
   fw/build-image.sh rN.bin ~/.ssh/id_ed25519.pub rootfs.bin
   ```

   Writes `rootfs.bin` and `rootfs.bin.manifest`; the key file's
   ssh-ed25519 keys are baked in as the only way in.
3. **Write the inactive bank** and arm a one-time trial boot: from the stock
   base with `tools/flash-inactive-bank.sh <padded-md5>` on the stick, from
   yMod with `odi system firmware install --manifest`. The running bank is
   never written.
4. **Trial boot**: `reboot`. The first boot imports the stock settings into
   `odi.toml`. The **trial guard** reboots back to the committed bank unless,
   within 180 s, `odi init` succeeded, SSH listens, `odi daemon` and
   `omci_app` run, the host link is up and the stick has received unicast
   traffic. Send it some (`ping`).
5. **Check** as root over SSH: `odi system firmware status`, `odi show
   status`, `odi show pon`.
6. **Commit**: `odi system firmware install --commit`. Until then any reboot
   returns to the committed (stock) bank.

Then configure: [docs/odi-cli.md](docs/odi-cli.md#config).

```sh
odi set vlan.mode pvid
odi set vlan.vid 66                    # the PON-side VID from `odi show status`
odi config diff
odi config apply                       # reboot-class: written to odi.toml, used from the next boot
```

## Safety

- **Keep stock as the committed fallback** until yMod has run for a while.
  The other bank stays untouched; going back is one trial boot
  ([first-flash.md](docs/first-flash.md#8-keep-it-or-go-back)).
- **The trial guard** only covers the first boot of a new bank. After
  `--commit` the safety nets are `--confirm` and safe mode.
- **Use `--confirm`** for anything that touches management, the host link,
  SSH or the MAC; `odi` refuses those changes without it.
- **It's the ISP's live OLT.** Reboot at quiet times and not in a loop: each
  reboot drops the WAN for about 3 minutes, and a flapping ONU may be flagged.
- **Debug image** (`ODI_DEBUG=1 fw/build-image.sh ...`) for a trial on a
  stick that may become unreachable: it keeps a boot log on the config
  partition, readable from the stock bank after the fallback
  ([first-flash.md](docs/first-flash.md#debug-image)). Never commit it.
- Never share an identity: GPON serials, PLOAM passwords, MACs, `MAC_KEY`s.
  Backups hold them.

## Docs

| Doc | Content |
|---|---|
| [docs/odi-cli.md](docs/odi-cli.md) | every `odi` command: synopsis, behaviour, output, exit codes |
| [docs/odi-toml.md](docs/odi-toml.md) | `odi.toml`: files, format, apply classes, every table, full example |
| [docs/odi-reference.md](docs/odi-reference.md) | every command and key (generated from the source) |
| [docs/first-flash.md](docs/first-flash.md) | runbook: first flash, trial boot, commit, going back, debug image |
| [docs/custom-firmware.md](docs/custom-firmware.md) | design: stock boot, hardware access, boot sequence, daemon, SNMP, upgrades, decisions |
| [docs/odi-coverage.md](docs/odi-coverage.md) | which stock settings and functions `odi.toml` covers, per stick |
| [fw/README.md](fw/README.md) | building, versioning, checks, image assembly |
| [docs/dfp-34x-2iy3.md](docs/dfp-34x-2iy3.md) | the 2IY3 on its stock base: defaults, telnet, setup |
| [docs/stock-firmware.md](docs/stock-firmware.md) | running a 2C3 or 2IY3 on stock firmware: identity, VLAN, boot hook, SerDes, router |
| [docs/ssh-firmware.md](docs/ssh-firmware.md) | stock 2IY3 with key-only SSH added |
| [docs/firmware-mod.md](docs/firmware-mod.md) | stock flash layout, boot hook build, try-boot, commit, revert |
| [docs/calix-axos.md](docs/calix-axos.md) | Calix AXOS OLT: identity, storm control, VLAN translation, management |
| [docs/huawei.md](docs/huawei.md) | Huawei OLT: identity, OMCI mode, VLAN |
| [docs/mikrotik.md](docs/mikrotik.md) | RouterOS configuration |
| [docs/diagnostics.md](docs/diagnostics.md) | stock `diag`, `omcicli`, `mib` commands |
| [AGENTS.md](AGENTS.md) | notes for AI agents working on the stick or this repo |

## Repository

```
fw/                            yMod: toolchain, BusyBox, dropbear, odi, image assembly (fw/README.md)
fw/odi/                        the odi program, its tests and fuzzers
fw/image/                      files laid into the image (inittab, rcS, patches, keep list)
tools/                         host and stick scripts (SSH/telnet helpers, flashing, MD5, checks)
stick/, examples/              the stock-firmware boot hook and rc.local scripts
docs/                          the docs above
```

## Disclaimer

Only use an identity that belongs to your own service, keep the original
firmware bank until the new one is proven, and keep backups of every partition
you overwrite. No firmware images are included here.

## License

MIT, see [LICENSE](LICENSE).
