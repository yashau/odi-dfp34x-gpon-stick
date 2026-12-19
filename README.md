# yMod

**yMod** is custom firmware for ODI DFP-34X GPON SFP sticks, for running a
stick in place of an ISP's ONT. Per stick it keeps the stock kernel and the
Realtek OMCI stack (the **stock base**) and replaces the rest of the
userland with one static C program, [`odi`](docs/odi-cli.md), configured by
one file, [`/var/config/odi.toml`](docs/odi-toml.md). The stick is always a
bridge: no web server, router, DHCP or PPP.

ODI is the sticks' manufacturer; the command, config keys and paths keep the
name `odi`.

## Supported hardware

| Stick | yMod | Stock base | Notes |
|---|---|---|---|
| DFP-34X-2IY3 | supported; in trial on a live Calix AXOS OLT | `V1.1.4-250620` | PPPoE confirmed with the router tagging VLAN 10 (`vlan.mode = "auto"`); untagged router (`vlan.mode = "pvid"`) built, pending a stick trial. Stock: [dfp-34x-2iy3.md](docs/dfp-34x-2iy3.md) |
| DFP-34X-2C3 | planned | | until then: stock firmware with the boot hook ([stock-firmware.md](docs/stock-firmware.md)) |

The sticks differ in hardware and firmware; each gets its own build, and
facts about one don't carry over to the other. Values marked
`[unverified]` in `odi show` have not been proven on a stick yet.

## Features

GPON, OMCI and VLAN

- GPON identity (serial, PLOAM password, LOID, vendor strings, MAC and
  `MAC_KEY`) and the stock `omci_app` options, from `odi.toml`
  ([`[identity]`](docs/odi-toml.md#identity), [`[omci]`](docs/odi-toml.md#omci)).
- VLAN modes: `auto` (the OLT's rules, router tags) or `pvid` (untagged
  router, single-VLAN service); `odi show status` names the values to use
  ([`[vlan]`](docs/odi-toml.md#vlan)).
- The OLT can't replace the firmware: OMCI software download always fails
  and its bank activate/commit are refused
  ([OMCI hazards](docs/custom-firmware.md#omci-hazards)).
- PON watchdogs: CDR reset, optional host link drop while the PON is down,
  optional stall recovery ([`[pon]`](docs/odi-toml.md#pon)).

Switch and host port

- Host SerDes: stock's auto search, or a fixed mode
  ([`[host]`](docs/odi-toml.md#host)); host port speed, duplex and pause.
- Storm control per type and port, in pps or kbps, optionally re-asserted
  against OMCI; max frame length; LAN MAC learning limit
  ([`[switch]`](docs/odi-toml.md#switch)).
- Port counters: `odi show counters` ([odi-cli.md](docs/odi-cli.md#odi-show-counters-lanpon---all---clear)).

Management

- Management address, VLAN, up to 4 extra addresses, gateway, DNS
  ([`[management]`](docs/odi-toml.md#management)).
- SSH (dropbear) as root, key-only, ssh-ed25519; keys baked into the image
  plus up to 16 in config ([`[ssh]`](docs/odi-toml.md#ssh)). Root shell
  on the `ttyS0` serial console.

Monitoring ([monitoring.md](docs/monitoring.md))

- SNMPv2c agent, read-only, with ODI-MIB (GPON state and alarms, optics,
  firmware banks, `omci_app`, config state) and traps
  ([SNMP](docs/monitoring.md#snmp)).
- Prometheus `/metrics` on TCP 9100 ([metrics](docs/monitoring.md#prometheus-metrics)).
- Log ring in RAM (`odi log`), remote syslog over UDP, RFC 5424 or 3164,
  with structured data ([syslog](docs/monitoring.md#syslog)).
- Events for every failure and recovery: GPON down/up, PON alarms, RX
  power low, `omci_app` down, config rollback, host link drop, PON
  recovery, safe mode ([events](docs/monitoring.md#events)).
- SNTP client and a saved clock (no RTC); DNS resolver for odi's host names
  ([time](docs/monitoring.md#time)).
- `odi show`: status, PON, optics, OMCI, identity, time, DNS
  ([odi-cli.md](docs/odi-cli.md#show)).

Configuration ([odi-cli.md, Config](docs/odi-cli.md#config))

- Three copies: pending, applied, startup. `odi set` → `odi config diff`
  → `odi config apply` → `odi config save`.
- Apply classes: `live` (at once) or `reboot` (written to `odi.toml`, used
  from the next boot; `odi show status` lists what waits).
- `apply --confirm <time>` for anything that can cut off management: rolled
  back unless confirmed, across a reboot too. `odi config rollback`.
- First boot imports the stock XML settings; `odi import` again on demand
  ([import](docs/odi-cli.md#import)).
- Backup and restore of config, identity and host key
  ([backup](docs/odi-cli.md#system-backup-and-restore)).

Safety and upgrades

- Firmware install to the inactive bank, streamed and MD5-checked against
  the build's manifest, then a one-time trial boot and an explicit commit;
  the running bank is never written
  ([system firmware](docs/odi-cli.md#system-firmware)).
- Trial guard: a trial boot that isn't healthy within
  `system.trial_timeout` (180 s) reboots to the committed bank
  ([design](docs/custom-firmware.md#the-trial-guard)).
- Boot-loop safe mode: after 3 unhealthy boots in a row the stick runs on
  built-in defaults, still sending syslog and traps
  ([safe mode](docs/odi-cli.md#system-safe-mode)).
- Hardware watchdog ([`[system]`](docs/odi-toml.md#system)).
- Debug image (`ODI_DEBUG=1`): a boot log on the config partition that the
  stock bank can read after a fallback; for trial boots only, never
  committed ([first-flash.md](docs/first-flash.md#debug-image)).

## Quick start (2IY3)

Runbook with expected output and the way back:
[docs/first-flash.md](docs/first-flash.md).

1. Back up both banks and the config partition, MD5-checked
   (`tools/stick-nc.py dump` on the stock base). The image is built from
   your own rootfs dump; no firmware is in this repository.
2. Build (Docker; the first build compiles a toolchain, 15 to 25 minutes;
   [fw/README.md](fw/README.md)):

   ```sh
   fw/build-image.sh rN.bin ~/.ssh/id_ed25519.pub rootfs.bin
   ```

   Writes `rootfs.bin` and `rootfs.bin.manifest`; the key file's
   ssh-ed25519 keys are the only way in.
3. Write the inactive bank and arm a trial boot: from the stock base
   `tools/flash-inactive-bank.sh <padded-md5>`, from yMod
   `odi system firmware install --manifest`.
4. `reboot`. The first boot imports the stock settings. Send the stick some
   unicast (`ping`): the trial guard wants it.
5. Check: `odi system firmware status`, `odi show status`, `odi show pon`.
6. Commit: `odi system firmware install --commit`. Until then a reboot
   returns to the committed bank.

```sh
odi set vlan.mode pvid
odi set vlan.vid 66                    # the PON-side VID from `odi show status`
odi config diff
odi config apply                       # reboot-class: used from the next boot
```

Keep the stock bank committed as the fallback until yMod has run for a
while. It's the ISP's live OLT: reboot at quiet times, never in a loop.
Never share an identity (serials, PLOAM passwords, MACs, `MAC_KEY`s);
backups hold them.

## Docs

| Doc | Content |
|---|---|
| [docs/odi-cli.md](docs/odi-cli.md) | every `odi` command: synopsis, behaviour, output, exit codes |
| [docs/odi-toml.md](docs/odi-toml.md) | `odi.toml`: files, format, apply classes, every table, full example |
| [docs/odi-reference.md](docs/odi-reference.md) | every command and key, generated from the source |
| [docs/monitoring.md](docs/monitoring.md) | SNMP agent, ODI-MIB OIDs and traps, Prometheus metrics, syslog, events, time |
| [docs/first-flash.md](docs/first-flash.md) | runbook: first flash, trial boot, commit, going back, debug image |
| [docs/custom-firmware.md](docs/custom-firmware.md) | design: stock boot, hardware access, boot sequence, daemon, SNMP, upgrades, decisions |
| [docs/odi-coverage.md](docs/odi-coverage.md) | which stock settings and functions `odi.toml` covers, per stick |
| [fw/README.md](fw/README.md) | building, versioning, checks, image assembly |
| [docs/dfp-34x-2iy3.md](docs/dfp-34x-2iy3.md) | the 2IY3 on its stock base: defaults, telnet, setup |
| [docs/stock-firmware.md](docs/stock-firmware.md) | a 2C3 or 2IY3 on stock firmware: identity, VLAN, boot hook, SerDes, router |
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
fw/odi/                        the odi program, its tests, fuzzers and ODI-MIB (fw/odi/mib)
fw/image/                      files laid into the image (inittab, rcS, patches, keep list, debug overlay)
tools/                         host and stick scripts (SSH/telnet helpers, flashing, MD5, checks)
stick/, examples/              the stock-firmware boot hook and rc.local scripts
docs/                          the docs above
```

## Disclaimer

Only use an identity that belongs to your own service, keep the original
firmware bank until the new one is proven, and keep backups of every
partition you overwrite. No firmware images are included here.

## License

MIT, see [LICENSE](LICENSE).
