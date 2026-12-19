# The `odi` command

`odi` is yMod's management command: one static binary on the stick, run as
root over SSH or on the serial console. It reads the hardware directly
(RTDRV sockopts, `/proc`) and never execs `diag`.

| Topic | Where |
|---|---|
| Every config key: type, range, default, apply class | [odi-reference.md](odi-reference.md) (generated) |
| `odi.toml`: format, files, one section per table | [odi-toml.md](odi-toml.md) |
| Why it works the way it does | [custom-firmware.md](custom-firmware.md) |

## Conventions

| Exit status | Meaning |
|---|---|
| 0 | done (also "nothing to apply", "no changes", "already up to date") |
| 1 | failed; the reason is on stderr, prefixed `odi: ` |
| 2 | bad usage; the usage text is printed on stderr |

Exceptions are noted per command. Commands that change state take
`/var/run/odi/lock` (`flock`): they run one at a time, and `odi daemon` skips
its pass while one holds it. Read-only commands (`show`, `probe`, `log`,
`version`, `config show|diff|keys`) take no lock.

Values `[unverified]` in `show` output come from an RTDRV call whose layout is
not yet proven on a stick ([custom-firmware.md, Verify on a
stick](custom-firmware.md#verify-on-a-stick)).

## Summary

| Group | Command | Changes the stick |
|---|---|---|
| [show](#show) | `odi show [status\|system\|identity\|pon\|optics\|omci\|time]` | no |
| | `odi show counters [lan\|pon] [--all] [--clear]` | `--clear` resets counters |
| | `odi show dns [<name>]` | no |
| [log](#log) | `odi log [-f] [-n <lines>]` | no |
| [set](#set-and-unset) | `odi set <key> <value>...`, `odi unset <key>` | pending config only |
| [config](#config) | `odi config diff [applied\|startup]` | no |
| | `odi config apply [--confirm <time>]` | yes |
| | `odi config confirm`, `odi config rollback` | yes |
| | `odi config save` | `odi.toml` |
| | `odi config show [pending\|applied\|startup] [--all] [--reveal]` | no |
| | `odi config keys [--markdown]` | no |
| | `odi config boot`, `odi config tick` | internal |
| [import](#import) | `odi import` | pending config only |
| [system firmware](#system-firmware) | `odi system firmware install --manifest <file> [<image>]` | inactive bank |
| | `odi system firmware install --commit` | `sw_commit` |
| | `odi system firmware status` | no |
| [system safe-mode](#system-safe-mode) | `odi system safe-mode [off]` | `off` clears the boot count |
| [system backup](#system-backup-and-restore) | `odi system backup [<file>]` | no |
| | `odi system restore [<file>] [--force] [--confirm <time>]` | yes |
| [probe](#probe) | `odi probe [-v]` | no |
| [version](#version) | `odi version`, `odi --version` | no |
| [daemon and init](#init-daemon-sshd-clock) | `odi init`, `odi daemon`, `odi sshd`, `odi clock save` | run by the image's init |
| [shims](#shims-nv-and-flash) | `nv ...`, `flash ...`, `odi flash ...` | called by `omci_app` |
| [debug image](#debug-image-only) | `odi debug-log ...`, `odi debug-probe ...` | debug image only |

## show

All `show` commands are read-only, except `counters --clear`.

### odi show [status]

`odi show` with no area is `odi show status`. One line per item, label in a
12-column field:

| Line | Content |
|---|---|
| `SAFE MODE` | first line, only in [safe mode](#system-safe-mode) |
| `pon`, `alarms`, `pon link`, `serial` | ONU state, active PON alarms, signal and sync, the serial the PON MAC sends |
| `rx power`, `tx power` | optics, dBm |
| `host serdes` | `/proc/lan_sds/lan_sds_cfg` and the configured `host.sds_mode` |
| `host port` | whether the host port's MAC is forced, and to what |
| `management` | `management.address` on `br0` or `br0.<vlan>` |
| `mac table` | RG's learning limit on the LAN port |
| `br0 port` | whether `eth0.2` is in `br0`, and how often `odi daemon` put it back ([br0's port](custom-firmware.md#br0s-port)) |
| `vlan` | `vlan.mode`, and the upstream VLAN rule the OLT set for the LAN port |
| `ext-vlan` | whether the ME 171 attach patch is mounted (pvid mode) |
| `sfp app` | odi daemon's hold on the kernel's SFP user app |
| `omci_app` | `running (pid N)` or `not running` |
| `banks` | U-Boot bank variables |
| `confirm` | only while an `apply --confirm` waits: `armed` or `trial boot`, seconds left |
| `reboot` | only when a reboot changes something: `needed for: <keys>`, the reboot keys whose `odi.toml` value differs from what this boot runs (none in safe mode) |

Abridged example:

```
pon         O5 operation
alarms      none
rx power    -21.90 dBm  (raw ....)
host serdes ... (configured auto)
host port   not forced  [unverified]
management  10.0.2.1/24 on br0
mac table   RG learning limit on lan none
vlan        auto: OLT expects C-VID 10 on LAN (rule 128 -> PON 66); untagged router possible: vlan.mode pvid, vlan.vid 66
omci_app    running (pid 412)
confirm     armed, 271 s left: odi config confirm, or it rolls back
reboot      needed for: vlan.mode vlan.vid
```

The `vlan` line suggests `pvid` only when the OLT set a single translation.

### odi show system

yMod version, the stock base it is built on, normal or safe mode, the count of
boots in a row that were not healthy, then the same lines as
[`odi system firmware status`](#system-firmware).

```
odi         0.1.0+g411080a1b2c3
stock base  V1.1.4-250620
mode        normal
boots       0 in a row not healthy yet (safe mode after 3)
running     bank 0 (mtd4 kernel, mtd5 rootfs)
...
```

### odi show identity

The `[identity]` keys as this boot runs them (secrets masked; an applied change
waits for the reboot), then the serial the PON MAC actually sends:

```
gpon_sn                       "ABCDxxxxxxxx"
vendor_id                     ""
ploam_password                (set, hidden)
...
mac_key                       "auto"
serial in the PON MAC         ABCDxxxxxxxx
```

### odi show pon

The `pon`, `alarms`, `pon link`, `serial` lines of `status`, plus `recovery`:
the [PON stall recovery](custom-firmware.md#pon-stall-recovery) state, or
`(odi daemon not running)`.

### odi show optics

`vendor` and `part` as the host reads them (`/proc/lan_sds/eeprom`, the A0h
page), `optics-vendor` and `optics-part` from the optics' own EEPROM, then
temperature, voltage, bias, TX and RX power (SFF-8472 words, scaled; raw
bytes in brackets).

### odi show omci

`omci_app`'s state and the command line odi builds for it from the config this
boot runs (as a restart by `odi daemon` would start it), secrets as `***`; the `omci_custom_opt.conf` features; the number of
`omci.mib_cfg` lines; the `flash` answers for queues, port remapping and fake
ok.

```
omci_app    running (pid 412)
command     /bin/omci_app ... -p *** ...
features    bdp:00000080=3 me:00100000=c
mib cfg     0 lines added to omci_mib.cfg
flash       queues 1, port remapping 00,01,00,00, fake ok 1
```

### odi show time

The clock, NTP state and last sync ([custom-firmware.md,
NTP](custom-firmware.md#ntp)):

```
clock       2026-12-16 10:04:11 UTC
state       synced
server      ntp.example:123 (192.0.2.1)
offset      +0.003125 s, stepped
last sync   2026-12-16 10:00:00 UTC, 4 min ago
next        in 25 min
```

Other states: `restored, not synced (saved time ...)`, `not synced: no RTC and
no saved time, it started at 1970`; `ntp         off (ntp.servers is empty)`.

### odi show counters [lan|pon] [--all] [--clear]

Port MIB counters of the LAN (host) and PON ports, one column per port (both
by default). Without `--all`: octets, unicast/multicast/broadcast packets,
discards, FCS, oversize and undersize. `--all`: every counter the chip keeps.
`--clear` then resets the named ports' counters (`lan counters cleared`).
Switch port counters are not clear-on-read.

```
counter                                            lan                 pon
ifInOctets                                     1234567             7654321
...
```

### odi show dns [<name>]

The resolvers odi uses (`management.dns`, else `management.gateway`). With a
name, resolves it once (A record, at most 3 s); exit 1 if it does not resolve.

```
resolvers   192.0.2.53:53
time.test   192.0.2.123
```

## log

```
odi log [-f] [-n <lines>]
```

Prints the log ring (`/var/run/odi/log`, kept by `odi daemon` in RAM,
`log.ring_kb` KiB), oldest first, as it is when the command starts. `-n N`:
the last N lines of that. `-f`: then keep following (polls every 250 ms;
follows a resized ring). Exit 1 if the ring
does not exist (no daemon since boot).

The time column says how far to trust the clock:

```
[    1.500] kern.err kernel: eth0: link down
~2026-12-15 09:58:02 [   21.034] daemon.info odi[412]: odi daemon: started
2026-12-16 10:00:00 daemon.notice odi[412]: [gpon@1187710599 state="O5" prev="O2"] ...
```

`[uptime]` only: clock not set. `~`: restored from the saved clock, an
estimate. A plain date: NTP-synced, UTC. Lines lost to the ring wrapping
while being read are reported on stderr. Remote syslog and its format:
[odi-toml.md, \[log\]](odi-toml.md#log).

## Config

The config has three copies ([odi-toml.md, Files](odi-toml.md#files)):
**pending** (your edits), **applied** (what was applied) and **startup**
(`/var/config/odi.toml`, read at boot). What runs is the applied config, except
that reboot keys keep the values this boot started with until the next boot.

### Workflow

```sh
odi set vlan.mode pvid                 # edit pending
odi set vlan.vid 66
odi config diff                        # applied -> pending
odi config apply                       # pending -> applied (+ startup for reboot keys)
odi config apply --confirm 5m          # the same, rolled back unless confirmed
odi config confirm                     # keep it
odi config rollback                    # or undo it now
odi config save                        # applied -> startup
```

Each key has an apply class ([odi-reference.md](odi-reference.md) lists
it per key):

| Class | `config apply` does | Keys |
|---|---|---|
| `live` | applies it to the running stick at once; daemon keys on the daemon's next pass (1 s) | `[management]`, `[switch]`, `[pon]`, `[snmp]`, `[log]`, `[ntp]`, `[metrics]`, `host.speed`, `host.duplex`, `host.flow_control`, `ssh.authorized_keys` |
<<<<<<< HEAD
| `reboot` | writes it to the startup config at once (and `omci_app`'s files for OMCI keys), adds it to `/var/run/odi/reboot-required`; used from the next boot | `[identity]`, `[omci]` (including `omci.debug`), `[vlan]`, `host.sds_mode`, `ssh.port`, `[system]` |
| `+ confirm` | refused without `--confirm <time>`: the change can cut off management | `identity.mac`, `identity.mac_key`, `host.*`, `management.address`, `management.vlan`, `management.extra_addresses`, `ssh.*`, `switch.learning_limit` |
=======
| `reboot` | writes that key into the startup config at once (no other key); used from the next boot. Until then everything runs on the boot's value: `omci_app` (also when `odi daemon` restarts it), the `flash` shim, `odi sshd`, `show` | `[identity]`, `[omci]` (including `omci.debug`), `[vlan]`, `host.sds_mode`, `ssh.port`, `[system]` |
| `+ confirm` | refused without `--confirm <time>`: the change can cut off management | `identity.mac`, `identity.mac_key`, `host.*`, `management.address`, `management.vlan`, `management.extra_addresses`, `ssh.*`, `switch.learning_limit` |
>>>>>>> origin/main

`odi config apply` never restarts `omci_app`: as on the stock base,
`omci_app` reads its settings at boot. Keys waiting for a reboot show in
`odi show status` (`reboot` line) and at the end of `odi config diff`: the
reboot keys whose `odi.toml` value differs from what this boot runs, so a key
set back to its running value drops off the list.

Values are shown as TOML values, as in `odi.toml`.

### set and unset

```
odi set <key> <value>...
odi unset <key>
```

`set` writes `pending.toml` (created from the applied config on the first
edit) after checking the value against the key's type, range and syntax.
`unset` puts the key back to its default. There are no options: every word
after the key is a value, including a leading `-`. A `--` before or after
the key is dropped.

| Type | Example |
|---|---|
| string, enum | `odi set management.address 10.0.2.1/24` |
| integer | `odi set vlan.vid 66` (also `0x42`) |
| bool | `odi set snmp.enable true` (`true` or `false` only) |
| negative value | `odi set -- snmp.rx_power_low -15` (the `--` is optional) |
| list, one word per item | `odi set ntp.servers 192.0.2.1 pool.example:123` |
| list, as TOML | `odi set ntp.servers '["192.0.2.1"]'`; empty: `odi set ntp.servers '[]'` |
| a value with spaces | quote it: `odi set ssh.authorized_keys 'ssh-ed25519 AAAA... me@host'` |

```
$ odi set vlan.mode pvid
vlan.mode = "pvid"  (pending; reboot)
$ odi unset vlan.mode
vlan.mode = "auto" (default)  (pending; reboot)
$ odi set no.such.key 1
odi: unknown key no.such.key (odi config keys lists them)
```

Exit 1 on an unknown key or a bad value. Cross-key rules (below) are
checked at `apply`.

### config diff

```
odi config diff [applied|startup]
```

Pending (or applied, when there are no edits) against the applied config, or
against `odi.toml` with `startup`. One line per key with its class; then the
`reboot` line if keys wait for a reboot.

```
applied -> pending:
  vlan.mode                              "auto" -> "pvid"  [reboot]
  vlan.vid                               0 -> 66  [reboot]
  management.address                     "192.168.1.1/24" -> "10.0.2.1/24"  [live, confirm]
```

`(unknown keys differ)` when only keys odi doesn't know differ; `no
differences` when nothing does.

### config apply

```
odi config apply [--confirm <time>]
```

Takes the pending config to applied: validates it, runs each changed key's
backend, writes `applied.toml`, and writes the changed reboot keys into
`odi.toml` (only those: live changes stay unsaved until `config save`). Then
deletes `pending.toml`.

```
$ odi config apply
applying 2 changes:
  vlan.mode                              "auto" -> "pvid"  [reboot]
  vlan.vid                               0 -> 66  [reboot]
  omci_app: takes effect at the next boot
startup config written; reboot to use it
```

Refused (exit 1, nothing applied) when:

| Condition | Message |
|---|---|
| a confirm key changes without `--confirm` | `these changes can cut off management; apply them with --confirm <time>:` and the keys |
| a cross-key rule fails | e.g. `vlan.mode = "pvid" needs vlan.vid (1..4094)` |
| only one of `identity.mac`, `identity.mac_key` changes | `identity.mac and identity.mac_key change together` |
| a confirm is already waiting | `an apply is waiting for confirmation: odi config confirm, or odi config rollback` |
| reboot keys change and the config partition is not mounted | `the config partition is not mounted: ...` |
| safe mode | `SAFE MODE (...)`: use `set` and `config save` instead |

Cross-key rules: `vlan.mode = "pvid"` needs `vlan.vid` 1..4094, and `vlan.vid`
must be 0 otherwise; `identity.mac` and `identity.mac_key` are both `auto` or
both set; `snmp.enable` needs `snmp.community`; `management.gateway` must be on
`management.address`'s subnet; `log.ring_kb` is 4, 8, 16, 32 or 64.

If a backend fails, the apply is undone: the steps that worked go back
through the same backends (`rolling back N keys`), `applied.toml` and
`odi.toml` stay as they were, and exit 1. Without `--confirm` the pending
config is kept (fix it and apply again); with `--confirm` this is the
confirm's rollback. A step that fails again on the way back is reported
(`rolling back: N steps failed too`).

`odi config apply` with no pending file prints `nothing to apply (no pending
changes)`; with a pending file equal to applied, `no changes`.

### config apply --confirm, confirm, rollback

`<time>` is 30 s to 24 h: `90`, `90s`, `5m`, `1h`.

```
$ odi config apply --confirm 5m
applying 1 change:
  management.address                     "192.168.1.1/24" -> "10.0.2.1/24"  [live, confirm]
  ...
  management 10.0.2.1/24 on br0
run `odi config confirm` within 300 s, or this is rolled back
$ odi config confirm
confirmed
```

| Step | Live keys | Reboot keys |
|---|---|---|
| `apply --confirm` | saves applied as the rollback point, applies, starts the timer | also saves `odi.toml` (as `odi.toml.prev`; none if there was no `odi.toml`), writes the new `odi.toml`, and `/var/config/odi.confirm` |
| `confirm` in time | rollback point dropped | the same |
| `rollback`, or the time runs out | the old applied config goes back through the same backends | also the old `odi.toml` (or none, as before) |
| reboot before confirming | nothing to undo (the reboot did) | the next boot is the **trial**: the timer restarts from boot; `odi config confirm` keeps it, otherwise the old `odi.toml` comes back and the stick reboots. A second boot without a confirm also restores it |

During a trial after an `identity.mac` change, `omci_app` missing at three
checks in a row (5 s apart; it exits on `mac_check fail`) rolls back at once.
The timer is `odi daemon` (every 5 s), or a detached `odi config tick` child
when no daemon runs. `odi config save` and a second `apply` are refused
while a confirm waits. `confirm` and `rollback` with nothing waiting exit 1
(`nothing is waiting for confirmation`).

```
$ odi config rollback
rolling back 1 key
  ...
  management 192.168.1.1/24 on br0
```

### config save

Writes the applied config to `/var/config/odi.toml` (atomically; skipped when
unchanged: `startup config already up to date`). Pending edits are not saved
(a note says so). Refused while a confirm waits or when the config partition
is not mounted. In safe mode it writes the pending edits to `odi.toml` instead
([safe mode](#system-safe-mode)).

An apply writes only its reboot keys to `odi.toml`; live changes stick across
a reboot only once saved.

### config show

```
odi config show [pending|applied|startup] [--all] [--reveal]
```

The keys set in a config (default: pending, else applied), as TOML. `--all`
adds every default, marked `# default`. Secrets show as `(set, hidden)`
unless `--reveal`. Unknown keys are listed as comments.

```
$ odi config show --all
[identity]
gpon_sn = "ABCDxxxxxxxx"
ploam_password = (set, hidden)
...
[vlan]
mode = "auto"  # default
```

### config keys

`odi config keys`: every key with its class, `confirm` flag, default, help and
allowed values. `odi config keys --markdown` prints
[odi-reference.md](odi-reference.md).

```
vlan.vid                                 reboot        default 0
    vlan.mode = pvid: the PON-side VID, never the LAN-side one the OLT translates
    0..4094
management.address                       live          confirm default "192.168.1.1/24"
    management address on br0, a.b.c.d/n
```

### config boot, config tick

Internal. `odi init` runs the boot step (a pending confirm across the reboot:
start the trial, or restore the old `odi.toml` and boot on with it); `tick`
checks a pending confirm's deadline once (the timer, `odi daemon`). Exit 0 when
done, 1 when a step failed (a restore, or the reboot a rollback asks for).

## import

```
odi import
```

Reads the stock base's `/var/config/lastgood_hs.xml` and `lastgood.xml` into
the pending config, for review with `odi config diff`. `odi init` does the
same into `odi.toml` on the first boot (no `odi.toml` yet).

It carries over the essentials: the management address, the GPON identity
(serial, PLOAM password, LOID, vendor ID, hardware serial and versions), the
MAC with its `MAC_KEY` (only as a pair), the OMCI options the stock XML holds,
and the VLAN when stock had manual PVID. Everything else starts at the
default. Values it can't map are named (`import: ...`) and left at the
default.

```
$ odi import
import: vlan.mode: VLAN_MANU_MODE 0 has no odi equivalent; kept auto
12 stock settings imported into the pending config; review with odi config diff
```

Exit 1 when neither file exists or the result doesn't validate.

## system firmware

```
odi system firmware install --manifest <rootfs.bin.manifest> [<image>]
odi system firmware install --commit
odi system firmware status
```

**install** writes an image built by `fw/build-image.sh` to the inactive bank
and arms a one-time trial boot. The image comes from the file, or stdin
(refused from a terminal). The sidecar manifest must name this device and
partition size; the image is streamed one erase block at a time (no copy in
RAM), the partition's padded MD5 and the image size must match the manifest,
and the running kernel is copied to the inactive kernel partition and
checked. Only then is `sw_tryactive` set. Refused when a trial is already
armed. Any failure leaves the boot settings alone (`bank N is not usable now;
boot settings untouched`).

```sh
ssh root@10.0.2.1 'cat > /var/tmp/rootfs.manifest' < rootfs.bin.manifest
ssh root@10.0.2.1 'odi system firmware install --manifest /var/tmp/rootfs.manifest' < rootfs.bin
```

```
image 0.1.0+g411080a1b2c3 (commit 411080a1b2c3), built ..., for dfp-34x-2iy3
running bank 1; writing bank 0 (mtd4 kernel, mtd5 rootfs)
rootfs: 1449984 bytes written, md5 <padded md5> (want <padded md5>)
kernel: copied from mtd6, md5 <md5>
armed: the next boot tries bank 0 once; a power cycle after it returns to bank 1.
Once it works: odi system firmware install --commit
```

Then `reboot`. The [trial guard](custom-firmware.md#the-trial-guard) reboots
back to the committed bank unless the trial is healthy within
`system.trial_timeout`.

**--commit**: `sw_commit` = the running bank, and stops an armed guard.

```
committed: bank 0 boots from now on
trial guard stopped
```

`bank N is already committed` when it is.

**status**: running bank, the U-Boot variables, trial and guard state.

```
running     bank 0 (mtd4 kernel, mtd5 rootfs)
sw_commit   1
sw_tryactive-
sw_active   ...
sw_version0 ...
sw_version1 ...
trial       yes: bank 0 runs once; a reboot returns to bank 1
guard       armed: reboots in 141 s unless healthy (timeout 180 s)
  health    init ok, ssh ok, daemon ok, omci_app ok, host link ok, host unicast none yet
  keep it:  odi system firmware install --commit
```

Guard states: `armed`, `stood down: the boot was healthy`, `stopped:
committed`, `rebooting: <reason>`; `trial       no (bank N is committed)` on a
committed boot. Only odi changes bank variables: `nv` refuses them
([shims](#shims-nv-and-flash)), so the OLT can't activate or commit an image.

## system safe-mode

```
odi system safe-mode [off]
```

Without `off`: the same as `odi show system`. `off`: sets the count of
unhealthy boots to 0, so the next boot uses `odi.toml` again (reboot to leave
safe mode).

Safe mode starts after `system.safe_mode.boots` boots in a row that were not
healthy (default 3; healthy = `odi daemon` up 120 s with something listening
on `ssh.port`). It runs on the built-in defaults: management on
`192.168.1.1/24` untagged, only the SSH keys baked into the image, no
`omci_app`. Only `[log]` and `[snmp]` are taken from `odi.toml`. In safe
mode `odi set` edits a pending copy of `odi.toml`, `odi config save` writes
it, and `odi config apply` is refused. Details: [custom-firmware.md, Safe
mode](custom-firmware.md#safe-mode).

```
boot-loop count cleared: the next boot uses odi.toml (reboot to leave safe mode)
```

## system backup and restore

```
odi system backup [<file>]
odi system restore [<file>] [--force] [--confirm <time>]
```

**backup** writes one archive with `odi.toml`, the SSH host key and the stock
`lastgood_hs.xml` and `lastgood.xml`, to the file (mode 600) or stdout
(refused to a terminal). It holds the identity and secrets: keep it like a
password.

```sh
ssh root@10.0.2.1 odi system backup > stick.odibk
```

**restore** checks the whole archive (format, names, sizes, every MD5, and
that its `odi.toml` validates) before writing anything, lists each file
(`replaced`, `the same`, `not in the backup: left as it is`) and the
settings that change, and asks. `--force` skips the question; a backup on
stdin needs it. It then writes the host key and XML and applies the config
through `config apply`: confirm keys need `--confirm <time>`. With nothing
left to confirm the result is saved to `odi.toml`; otherwise `odi config
confirm`, then `odi config save`.

```sh
ssh root@10.0.2.1 odi system restore --force --confirm 5m < stick.odibk
```

In safe mode restore writes `odi.toml` for the next normal boot and refuses
a MAC change.

## probe

```
odi probe [-v]
```

Read-only RTDRV layout check: each `get` call with its sockopt number, raw
reply and decoded value, plus the `diag` command that shows the same value for
comparison. `-v` adds more raw output. Used to verify the `[unverified]`
layouts ([custom-firmware.md, Testing on a
stick](custom-firmware.md#testing-on-a-stick)).

```
odi probe: read-only RTDRV gets; compare each decoded value with the diag command shown.

rtk_gpon_ponStatus_get()  get opt ... len ...: ok
    raw   ...
    diag  diag gpon get onu-state
    value state=5 (O5 operation)
```

## version

`odi version`: yMod's version and the running image's manifest
(`/etc/odi/manifest`). `odi --version`: the version only.

```
odi         0.1.0+g411080a1b2c3
image       0.1.0+g411080a1b2c3
commit      411080a1b2c3...
built       ...
device      dfp-34x-2iy3
payload     sha256 ...
```

## init, daemon, sshd, clock

Run by the image's `rcS` and `inittab`, not by hand.

| Command | Does |
|---|---|
| `odi init` | the boot sequence: config partition, first-boot import, a pending confirm, management, OMCI files, `omci_app`, SSH keys. One `odi init: <step>` line per step, ending `odi init: done, N failures`; kept in `/var/log/odi-init.log`. Exit 0 when nothing failed, else 1 |
| `odi daemon [--foreground] [--passes N]` | the resident daemon: log ring and remote syslog, NTP, DNS, SNMP, `/metrics`, the host SerDes search, `omci_app` supervision (a restart runs it with this boot's reboot keys), confirm deadlines, re-asserting enforced switch settings. Refuses to start while another runs. `--foreground` also prints its lines on stderr; `--passes N` runs N passes and exits (tests) |
| `odi sshd` | execs dropbear: key-only, port `ssh.port`, the host key in `/var/config` |
| `odi clock save` | saves the time to `/var/config/odi.clock` (the stick has no RTC); `inittab`'s shutdown action |

## Shims: nv and flash

`/bin/nv` and `/bin/flash` (also `/etc/scripts/flash`) are links to `odi`.

| Call | Behaviour |
|---|---|
| `nv setenv sw_active\|sw_commit\|sw_tryactive\|sw_commit_later ...` | refused (`nv: <var> is managed by odi; not changed`, exit 1), logged to the kernel log |
| any other `nv ...` | passed to the stock `/bin/nv.real` |
| `flash get <KEY>` | `KEY=value` from the config this boot runs (an applied reboot key waits for the reboot), for the keys `omci_app` reads; the vendor's failure line for any other key, exit 0 |
| `flash set <KEY> <value>` | kept in RAM until reboot and logged; never written to flash |
| `flash all` | every key the shim answers |
| `flash default ...` | refused, exit 1 |
| anything else, or `set` without a valid key and value | usage on stderr, exit 2 |

`odi flash ...` is the same as `flash ...`.

## Debug image only

A debug image (`ODI_DEBUG=1 fw/build-image.sh ...`) is for trial boots on a
stick that may become unreachable: it keeps a boot log on the config partition,
which the stock base can still read after a fallback. These commands exist only
there ([first-flash.md, Debug image](first-flash.md#debug-image)):

| Command | Does | Exit |
|---|---|---|
| `odi debug-log [--fresh] boot\|snap\|fast\|link\|pon [text...]` | appends the text, or stdin (16 KiB at most), to this boot's log; `--fresh` turns a ring over first | 0; 1 when there is no log this boot; 2 usage |
| `odi debug-probe state\|switch\|pon\|counters` | read-only RTDRV snapshots for `/etc/odi/debug.sh` | 0; 2 usage |
