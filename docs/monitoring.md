# Monitoring

Everything here runs inside `odi daemon`: one process, one thread, one
`poll()` loop with a 1-second pass. No extra programs. The daemon reads the
stick into a snapshot every pass (PON state, alarms, signal and sync every
pass; optics every 5th pass) and every interface below answers from that
snapshot. The two PON octet counters are the only values read from the
hardware when asked.

| Interface | Transport | Default | Keys |
|---|---|---|---|
| [SNMP agent and traps](#snmp) | SNMPv2c, UDP 161; traps to UDP 162 | off | [`[snmp]`](odi-toml.md#snmp) |
| [Prometheus `/metrics`](#prometheus-metrics) | HTTP/1.x, TCP 9100 | off | [`[metrics]`](odi-toml.md#metrics) |
| [Syslog](#syslog) | RFC 5424 or RFC 3164 over UDP 514 | log ring only | [`[log]`](odi-toml.md#log) |
| [Events](#events) | log lines, and SNMP traps when `[snmp]` is on | on | `snmp.trap_repeat`, `snmp.rx_power_low` |
| [Time](#time) | SNTP, UDP 123 | off | [`[ntp]`](odi-toml.md#ntp) |
| On the stick | `odi show`, `odi log` | | [odi-cli.md](odi-cli.md#show) |

All keys are `live`: `odi config apply` takes effect on the daemon's next
pass. Host names (trap receivers, syslog targets, NTP servers) go through
the daemon's own non-blocking DNS client, A records only, resolvers
`management.dns`, else `management.gateway` ([custom-firmware.md,
DNS](custom-firmware.md#dns)); `odi show dns <name>` tests one.

In [safe mode](odi-cli.md#system-safe-mode) only `[log]` and `[snmp]` are
taken from `odi.toml`, so syslog and traps still report it; `/metrics` and
NTP are off.

A value the daemon could not read is left out: SNMP has no instance for it
(GetNext skips it), `/metrics` omits the sample, and a failed read never
counts as a recovery.

## SNMP

Read-only SNMPv2c agent. Off until `snmp.enable = true` and
`snmp.community` is set (`apply` refuses `enable` without a community).

| Request | Answer |
|---|---|
| GetRequest, GetNextRequest, GetBulkRequest | answered |
| SetRequest | `noAccess`, varbinds echoed |
| SNMPv1, SNMPv3, wrong community, source not in `snmp.allowed_sources` | none (dropped silently) |

| Setting | Behaviour |
|---|---|
| `snmp.listen`, `snmp.port` | bind address (empty = all) and UDP port (161). A change reopens the socket; a failed bind is logged and retried when either changes |
| `snmp.allowed_sources` | up to 8 `a.b.c.d` or `a.b.c.d/n`; empty = any |
| `snmp.community` | secret; checked on requests, sent in traps |
| `snmp.sys_name`, `sys_location`, `sys_contact` | `sysName`, `sysLocation`, `sysContact`. `sysName` is never filled from the GPON serial |
| `snmp.trap_receivers` | up to 4 `host[:port]` (162), see [Traps](#traps) |

Limits: datagrams up to 1472 bytes each way; at most 16 varbinds per
request; OIDs of at most 32 arcs; GetBulk `max-repetitions` capped at 64,
the response cut at the last varbind that fits. A Get or GetNext whose
answer does not fit gets `tooBig`. At most 16 requests are served per
wake-up.

```sh
snmpwalk -v2c -c <community> -m +ODI-MIB -M +fw/odi/mib 10.0.2.1 .1.3.6.1.4.1.1187710599
```

### MIB

[`fw/odi/mib/ODI-MIB.txt`](../fw/odi/mib/ODI-MIB.txt) (module `ODI-MIB`).
The enterprise arc `1.3.6.1.4.1.1187710599` is an unregistered private
number, not an IANA PEN: a random value below 2^31, which net-snmp's MIB
parser needs ([custom-firmware.md, The
agent](custom-firmware.md#the-agent)). Below, `ODI` = `1.3.6.1.4.1.1187710599`.
Every object is a scalar (`.0`).

SNMPv2-MIB system group:

| OID | Object | Value |
|---|---|---|
| `1.3.6.1.2.1.1.1.0` | `sysDescr` | `DFP-34X-2IY3 GPON ONU stick, odi <version>, stock base <base>` |
| `1.3.6.1.2.1.1.2.0` | `sysObjectID` | `ODI` |
| `1.3.6.1.2.1.1.3.0` | `sysUpTime` | the daemon's uptime, not the kernel's |
| `1.3.6.1.2.1.1.4.0` | `sysContact` | `snmp.sys_contact` |
| `1.3.6.1.2.1.1.5.0` | `sysName` | `snmp.sys_name` |
| `1.3.6.1.2.1.1.6.0` | `sysLocation` | `snmp.sys_location` |

`odiGpon` (`ODI.1.1`):

| OID | Object | Syntax | Value |
|---|---|---|---|
| `ODI.1.1.1.0` | `odiGponState` | INTEGER | ONU state: 1..7 = O1 initial, O2 standby, O3 serial number, O4 ranging, O5 operation, O6 popup, O7 emergency stop |
| `ODI.1.1.2.0` | `odiGponStateDuration` | Gauge32, s | seconds in the current state |
| `ODI.1.1.3.0` | `odiGponLastChange` | TimeTicks | `sysUpTime` at the last state change |
| `ODI.1.1.4.0` .. `ODI.1.1.10.0` | `odiGponAlarmLos`, `Lof`, `Lom`, `Sf`, `Sd`, `TxTooLong`, `TxMismatch` | TruthValue | the 7 PON alarms (`rtk_gpon_alarmStatus_get` types 1..7) |
| `ODI.1.1.11.0` | `odiGponOltMode` | INTEGER | `omci.olt_mode`: generic(0), huawei(1), zte(2), custom(3) |
| `ODI.1.1.12.0` | `odiGponSerial` | DisplayString | `identity.gpon_sn` (anyone with the community reads it) |
| `ODI.1.1.13.0` | `odiGponSignalDetect` | TruthValue | PON receiver sees light |
| `ODI.1.1.14.0` | `odiGponSync` | TruthValue | PON receiver synchronised |
| `ODI.1.1.15.0` | `odiGponInOctets` | Counter64 | octets received on the PON port (downstream), read when asked |
| `ODI.1.1.16.0` | `odiGponOutOctets` | Counter64 | octets sent on the PON port (upstream), read when asked |
| `ODI.1.1.17.0` | `odiGponRecoveryState` | INTEGER | [PON stall recovery](custom-firmware.md#pon-stall-recovery): idle(1), stalled(2), recovering(3), blocked(4), disabled(5) |
| `ODI.1.1.18.0` | `odiGponRecoveryActions` | Counter32 | recovery actions since the daemon started |

`odiOptics` (`ODI.1.2`), the SFF-8472 words of `rtk_ponmac_transceiver_get`,
read every 5 s:

| OID | Object | Syntax | Unit |
|---|---|---|---|
| `ODI.1.2.1.0` | `odiOpticsTemperature` | Integer32 | 0.1 °C (the module's word; stock `diag` invents its own) |
| `ODI.1.2.2.0` | `odiOpticsVoltage` | Integer32 | mV |
| `ODI.1.2.3.0` | `odiOpticsBias` | Integer32 | µA |
| `ODI.1.2.4.0` | `odiOpticsTxPower` | Integer32 | 0.01 dBm; -4000 when the word is 0 |
| `ODI.1.2.5.0` | `odiOpticsRxPower` | Integer32 | 0.01 dBm; -4000 when the word is 0 |

`odiSystem` (`ODI.1.3`):

| OID | Object | Syntax | Value |
|---|---|---|---|
| `ODI.1.3.1.0` | `odiVersion` | DisplayString | yMod (odi) version |
| `ODI.1.3.2.0` | `odiStockBase` | DisplayString | first word of the stock `/etc/version` |
| `ODI.1.3.3.0` | `odiRunningBank` | Integer32 | running bank, from `/proc/cmdline`; -1 unknown |
| `ODI.1.3.4.0` | `odiCommittedBank` | Integer32 | U-Boot `sw_commit`, read at start and every 5 min; -1 unknown |
| `ODI.1.3.5.0` | `odiFirmwareTrial` | TruthValue | running bank is not the committed one |
| `ODI.1.3.6.0` | `odiDaemonUptime` | TimeTicks | same as `sysUpTime` |
| `ODI.1.3.7.0` | `odiOmciAppRunning` | TruthValue | `omci_app` at the last check (every 5 s, while `identity.gpon_sn` is set) |
| `ODI.1.3.8.0` | `odiOmciAppRestarts` | Counter32 | `omci_app` restarts by the daemon |
| `ODI.1.3.9.0` | `odiConfigState` | INTEGER | `config apply --confirm`: idle(0), armed(1), trial(2) |
| `ODI.1.3.10.0` | `odiConfigLastEvent` | INTEGER | none(0), applied(1), confirmed(2), rolledBack(3) |
| `ODI.1.3.11.0` | `odiConfigLastEventTime` | TimeTicks | `sysUpTime` of that event; 0 if none |
| `ODI.1.3.12.0` | `odiHostLinkDropped` | TruthValue | [host link drop](custom-firmware.md#host-link-drop) has the link down |
| `ODI.1.3.13.0` | `odiSafeModeActive` | TruthValue | this boot runs in safe mode |

`odiEvent` (`ODI.1.4`), accessible-for-notify (in traps only):

| OID | Object | Value |
|---|---|---|
| `ODI.1.4.1.0` | `odiEventAlarm` | los(1), lof(2), lom(3), sf(4), sd(5), txTooLong(6), txMismatch(7) |
| `ODI.1.4.2.0` | `odiEventRepeat` | Unsigned32: 0 first report, n the n-th repeat; always 0 in `odiPonRecovery` |
| `ODI.1.4.3.0` | `odiEventAction` | omciRestart(1), ponReset(2) |
| `ODI.1.4.4.0` | `odiEventAttempt` | Unsigned32: the action's number in this stall, from 1 |

### Traps

SNMPv2-Trap PDUs from the agent's socket (so they leave from
`snmp.port`) to every `snmp.trap_receivers` entry, with the community.
Varbinds: `sysUpTime.0`, `snmpTrapOID.0`, then the objects listed in
[Events](#events), then `odiEventRepeat`. An object that can't be read at
that moment is sent as NULL.

- `coldStart` (`1.3.6.1.6.3.1.1.5.1`) is sent when the daemon starts: the
  reboot (or daemon restart) signal. It waits for a receiver name still
  being resolved and is dropped if the name does not resolve.
- Any other trap to a receiver whose name has not resolved is dropped;
  the log gets a `trapReceiver` warning once per reason, and a notice when
  it resolves again. A failed send makes the name be looked up again.
- No traps without `snmp.enable` and a community; the events are still
  logged.

## Prometheus metrics

`GET /metrics` on plain HTTP, Prometheus text format 0.0.4
(`Content-Type: text/plain; version=0.0.4; charset=utf-8`). Off until
`metrics.enable = true`. `metrics.listen` (empty = all) and `metrics.port`
(9100); `metrics.allowed_sources` (up to 8 `a.b.c.d[/n]`, empty = any): any
other source's connection is closed at once. No TLS, no authentication.

| Request | Status |
|---|---|
| `GET /metrics`, HTTP/1.0 or 1.1, no body | 200 |
| other path (no query strings) | 404 |
| other method | 405, `Allow: GET` |
| other HTTP version | 505 |
| head larger than 1024 bytes | 431 |
| bare LF, NUL, more than 32 headers, `Transfer-Encoding`, `Content-Length` other than 0, bytes after the head | 400 |

One connection at a time, 3 s for request and answer, then closed
(`Connection: close`); others wait in the listen backlog (4).

```yaml
scrape_configs:
  - job_name: odi
    static_configs:
      - targets: ["10.0.2.1:9100"]
```

Every metric, in output order:

| Metric | Type | Labels | Meaning | Present |
|---|---|---|---|---|
| `odi_info` | gauge, always 1 | `version`, `stock_base` | yMod version, stock base | always |
| `odi_daemon_uptime_seconds` | gauge | | seconds since `odi daemon` started | always |
| `odi_gpon_state` | gauge | | ONU state 1..7 (O1..O7; 5 = operation) | state read |
| `odi_gpon_state_seconds` | gauge | | seconds in the current state | state read |
| `odi_gpon_alarm` | gauge | `alarm`: `los`, `lof`, `lom`, `sf`, `sd`, `tx_too_long`, `tx_mismatch` | 1 raised, 0 not | alarms read |
| `odi_gpon_signal_detect` | gauge | | 1 light detected | link read |
| `odi_gpon_sync` | gauge | | 1 downstream sync | link read |
| `odi_gpon_receive_bytes_total` | counter | | octets received on the PON port | counter read |
| `odi_gpon_transmit_bytes_total` | counter | | octets sent on the PON port | counter read |
| `odi_gpon_recovery_state` | gauge (state set) | `state`: `idle`, `stalled`, `recovering`, `blocked`, `disabled` | 1 for the current state, 0 for the others | recovery state known |
| `odi_gpon_recovery_actions_total` | counter | | PON stall recovery actions | always |
| `odi_optics_temperature_celsius` | gauge | | transceiver temperature, °C | optics read |
| `odi_optics_voltage_volts` | gauge | | supply voltage, V | optics read |
| `odi_optics_bias_amperes` | gauge | | laser bias, A | optics read |
| `odi_optics_tx_power_dbm` | gauge | | TX power, dBm (-40 when the word is 0) | optics read |
| `odi_optics_rx_power_dbm` | gauge | | RX power, dBm (-40 when the word is 0) | optics read |
| `odi_omci_app_up` | gauge | | 1 `omci_app` running at the last check | after the first check |
| `odi_omci_app_restarts_total` | counter | | `omci_app` restarts by the daemon | always |
| `odi_config_rollbacks_total` | counter | | `config apply --confirm` rollbacks the daemon saw | always |
| `odi_host_link_dropped` | gauge | | 1 while odi holds the host link down | always |
| `odi_firmware_bank` | gauge | `bank`: `running`, `committed` | bank number, 0 or 1 | per label, when known |

The daemon's own counters restart at 0 with it; the PON byte counters are
the switch's and do not. Label values are printable ASCII
with `\` and `"` escaped. Useful expressions:

```
odi_gpon_state != 5                                  # not in operation
max by (instance) (odi_gpon_alarm) == 1              # any PON alarm
odi_optics_rx_power_dbm < -27                        # weak signal
odi_firmware_bank{bank="running"} != ignoring(bank) odi_firmware_bank{bank="committed"}   # trial boot
```

## Syslog

`odi daemon` collects every log line on the stick into one ring in RAM and
forwards it over UDP. Nothing is written to flash.

| Source | Facility | Severity | APP-NAME |
|---|---|---|---|
| kernel (`/proc/kmsg`) | `kern` | the printk level (4 if none) | `kernel` |
| lines odi wrote to `/dev/kmsg` (`odi init`, trial guard, `nv` shim) | `daemon` | as written | `odi` |
| `omci_app` stdout and stderr (FIFO) | `daemon` | info | `omci_app` |
| `/dev/log` (`syslog(3)`: dropbear, BusyBox, odi commands) | as sent | as sent | the tag |
| `odi daemon`'s own lines and [events](#events) | `daemon` | per event | `odi` |

Ring: `/var/run/odi/log`, `log.ring_kb` KiB (4, 8, 16, 32 or 64; default
16); resizing keeps the newest lines. It survives a daemon restart, not a
reboot. Read it with [`odi log [-f] [-n N]`](odi-cli.md#log).

Forwarding:

| Setting | Behaviour |
|---|---|
| `log.targets` | up to 4 `host[:port]` (514), UDP only (no TCP, no TLS) |
| `log.format` | `rfc5424` (default) or `rfc3164` |
| `log.level` | least severe level sent (default `info`); the ring keeps every level |
| `log.hostname` | HOSTNAME field; empty = `odi`. Never the GPON serial |

- Each target has its own position in the ring and gets at most 64 lines
  per pass. At boot a target gets the ring from the start (kernel boot and
  `odi init` included); one added later by `config apply`, or after a
  daemon restart, gets new lines only. A target that is unreachable or not
  yet resolved loses only what the ring overwrites meanwhile.
- A datagram is at most 1023 bytes (message 480, structured data 256).
- RFC 5424: before the first NTP sync TIMESTAMP is `-` and the SD carries
  `[timeQuality tzKnown="1" isSynced="0"][meta sysUpTime="<1/100 s>"]`,
  also when the clock was only restored from flash. After sync, UTC with
  microseconds.
- RFC 3164: always a BSD timestamp; before sync the message starts with
  `[<uptime s>.<ms>]`. Structured data, if any, is appended to the message.

```
<26>1 2026-12-16T10:00:00.004211Z odi odi 412 gponDown [gponDown@1187710599 state="1" since="0"] GPON down: the ONU is in O1, not O5
<3>1 - odi kernel - - [timeQuality tzKnown="1" isSynced="0"][meta sysUpTime="150"] eth0: link down
<29>Dec 16 10:00:00 odi odi[412]: PON state O5 operation -> O2 standby [gpon@1187710599 state="O2" prev="O5"]
```

odi's structured data uses SD-IDs `<name>@1187710599` (the same private
number as the MIB). The MSGID equals the SD-ID's name. Besides the
[events](#events):

| MSGID | Severity | SD params | When |
|---|---|---|---|
| `gpon` | notice when O5 is entered or left, else info | `state`, `prev` (`O1`..`O7`) | every ONU state change (checked every 2 s) |
| `ntp` | notice for the first sync and a step, info for a slew | `server`, `addr`, `offset`, `delay`, `stratum`, `action` (`step`, `slew`) | each sync |
| `ntp` | warning | `error` | a round in which no server answered |
| `trapReceiver` | warning, notice | | a trap receiver name stops or starts resolving |
| `log`, `clock`, `boot`, `sfpapp` | notice, info, info, warning | | ring resized; clock saved; boot healthy (safe-mode count cleared); stock SFP app redirect |

## Events

`odi daemon` turns failures and recoveries into events. Each event is one
log line (facility `daemon`, MSGID and SD-ID = the event's name) and, with
`[snmp]` on, one trap. A condition still active is repeated every
`snmp.trap_repeat` s (default 300; 0 = never) with `odiEventRepeat`
counting up and ` (still active, report N)` in the log message, so a lost
datagram doesn't hide an outage.

| Trap (`ODI.2.0.n`) | Log MSGID, severity | Raised when | Trap objects | Repeats |
|---|---|---|---|---|
| `odiGponDown` (1) | `gponDown`, crit | ONU leaves O5, or has not reached O5 180 s after the daemon started | `odiGponState`, `odiGponLastChange` | yes |
| `odiGponUp` (2) | `gponUp`, notice | back in O5 | `odiGponState`, `odiGponLastChange` | |
| `odiAlarmRaised` (3) | `alarmRaised`, err | a PON alarm is raised; SD `alarm` = `LOS`, `LOF`, `LOM`, `SF`, `SD`, `TxTooLong`, `TxMismatch` | `odiEventAlarm` | yes |
| `odiAlarmCleared` (4) | `alarmCleared`, notice | that alarm cleared | `odiEventAlarm` | |
| `odiOmciAppDown` (5) | `omciAppDown`, crit | `omci_app` gone at a check (every 5 s, while `identity.gpon_sn` is set) | `odiOmciAppRestarts` | yes |
| `odiOmciAppUp` (6) | `omciAppUp`, notice | running again, or a new pid between two checks (not after a recovery restart, which has its own trap) | `odiOmciAppRestarts` | |
| `odiConfigRollback` (7) | `configRollback`, warning | a `config apply --confirm` was rolled back (deadline or `odi config rollback`) | `odiConfigState` | |
| `odiRxPowerLow` (8) | `rxPowerLow`, err | RX power below `snmp.rx_power_low` (empty = off) | `odiOpticsRxPower` | yes |
| `odiRxPowerNormal` (9) | `rxPowerNormal`, notice | RX power 1 dB or more above the threshold | `odiOpticsRxPower` | |
| `odiHostLinkDown` (10) | `hostLinkDropped`, crit | [`pon.link_drop`](odi-toml.md#pon) takes the host link down; sent just before | `odiGponState` | no |
| `odiHostLinkRestored` (11) | `hostLinkRestored`, notice | 5 s after the link is back, so the host can receive it | `odiGponState` | |
| `odiPonRecovery` (12) | `ponRecovery`, err | a [`pon.recovery`](odi-toml.md#pon) action, just after it; SD `action`, `attempt`, `state`, `next` | `odiEventAction`, `odiEventAttempt` | no |
| `odiSafeMode` (13) | `safeMode`, alert | the stick booted in safe mode; SD `boots` | `odiSafeModeActive` | yes; never cleared (ends with a reboot) |
| `coldStart` | `coldStart`, info | the daemon started | | no |

Notes:

- The 180 s grace on `odiGponDown` covers a normal power-up to O5 (about
  3 minutes); once O5 was seen, leaving it is reported at once.
- A rolled-back trial boot (the [trial
  guard](custom-firmware.md#the-trial-guard)) is not reported: the stick is
  back on the committed bank before anything can be sent.
- Dying gasp, rogue ONU and PLOAM disable have no RTDRV status call among
  the ones decoded; TX too long is the rogue symptom. Alarm semantics:
  [custom-firmware.md, Events](custom-firmware.md#events).

## Time

The stick has no RTC. `odi init` restores the clock saved in
`/var/config/odi.clock` (written at orderly reboots and at most once a
day); log lines carry `~` (`odi log`) or the nil timestamp (RFC 5424) until
the first NTP sync.

SNTP client (RFC 4330) in the daemon: `ntp.servers` up to 4 `host[:port]`
(123), tried in turn; empty = off. `ntp.interval` minutes between syncs
(30); `ntp.step_ms` (128): the first sync of a boot always steps, later an
offset above it steps and a smaller one is slewed with `adjtime()`. One
query in flight, 2 s timeout; a failed round backs off from 16 s up to the
interval (5 minutes at most before the first sync). Replies are checked
(source address and port, echoed transmit timestamp, stratum 1..15, root
distance under 16 s). `odi show time` prints the state. Details:
[custom-firmware.md, NTP](custom-firmware.md#ntp).
