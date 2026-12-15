# odi.toml coverage

Every function the DFP-34X-2IY3 and DFP-34X-2C3 have, and how the custom
firmware ([custom-firmware.md](custom-firmware.md)) covers it: an `odi.toml`
key, a key still to add, read-only state for `odi show`, or out of scope with
the reason. The contract is that every function a bridging GPON ONU can use
gets a key; router functions (PPPoE/DHCP client, NAT, DHCP server, DNS relay,
IPv6 RA, firewall, ALG, UPnP, TR-069, VoIP, web UI) stay out.

The list itself is [fw/odi/coverage.tsv](../fw/odi/coverage.tsv), one row per
function and device. `make -C fw/odi test` runs
[fw/odi/tests/coverage.sh](../fw/odi/tests/coverage.sh), which fails when:

- a class-a row names a key the registry (`odi config keys`) doesn't have;
- a registry key has no class-a row (a new key needs its coverage row);
- a class-b row proposes a key the registry already has (implemented: flip
  the row to a);
- a row is malformed or duplicated, a c/d row has no reason, or the generated
  part of this page is stale (`sh fw/odi/tests/coverage.sh fw/odi/odi-host
  --write-doc` rewrites it).

## Columns and classes

| Column | Meaning |
|---|---|
| `device` | `2iy3`, `2c3` or `both` |
| `source` | where the function was found (below) |
| `id` | the function: option, key, path, call or plugin |
| `class` | **a** an `odi.toml` key covers it; **b** needs a key; **c** read-only state, for `odi show`, SNMP or metrics; **d** out of scope |
| `key` | the key (a, b); `base:value` is a new value of an existing key |
| `type` … `batch` | class b only: the proposed key's type, range, default (= stock behaviour), backend, apply class and implementation batch |
| `note` | what the function does; for class d the reason |

Class d reasons are specific: router-only, hardware the stick lacks (Wi-Fi,
DSL, VoIP, external PHYs, LEDs on the SFP body), EPON-only, TR-069, web UI,
factory test, debug-only, owned by `omci_app`/`pf_rg` (programmed from the
OLT's provisioning, where a static key would be overwritten or break the OMCI
flows), dangerous with no use, or fixed by design.

## Sources

Read from the stock 2IY3 rootfs (`V1.1.4-250620`) and the 2C3 rootfs
(`V1.0-220923`), with the extraction tools of the design work (strings, ELF
symbols, MIPS disassembly of `librtk.so`, `configd`, `boa`, `startup`):

| Source | What was enumerated |
|---|---|
| `omci_app-argv` | every option `omci_app` parses (identical on both sticks), and `runomci.sh` |
| `omci_app-flash`, `-env`, `-proc`, `-script` | every `flash get/set`, `nv`, `/proc` and script `omci_app` and its plugins use |
| `omci_custom_opt.conf`, `omci_mib.cfg` | their entries |
| `feature-plugin` | every `lib/features/internal/*.so` and `lib/modules/features/*.ko`, with the function it registers |
| `module-param` | `modinfo` parameters of every module (only `europa_drv.ko` and two feature modules have any) |
| `igmp_gpon.conf`, `igmpd-argv` | the 2C3's `igmpd` configuration |
| `mib-cs`, `mib-hs`, `mib-rs`, `mib-chain` | `configd`'s key table, walked entry by entry (2IY3: 269 keys, 2C3: 160), and its chain tables |
| `proc` | every `/proc` path in either rootfs, the `/proc/omci` entries `omcidrv.ko` creates, and the live listings |
| `uboot-env` | every U-Boot variable either rootfs reads or writes |
| `boot`, `daemon` | what the stock boot scripts, `startup`, `boa` and the daemons do to the hardware |
| `serdes` | the `LAN_SDS_MODE` values |
| `rtdrv` | every RTDRV sockopt wrapper in `librtk.so` (2IY3: 1,182; 2C3: 1,005) |
| `odi` | what the new firmware adds |

Not enumerable offline: the kernel image is not in the dumps, so the full
`/proc/rg` listing (about 150 entries, about 20 named in user space) and the
rest of the U-Boot environment are one row each, to re-audit from a stick.

## The two sticks

The 2C3's `librtk.so` is the 2IY3's minus the 177 `rtk_rg_*` calls (no RG
engine on the 2C3, `pf_rtk.ko` instead of `pf_rg.ko`); the 1,005 common calls
have the same option numbers and buffer lengths, so `odi`'s RTDRV layer works
on both. `omci_app`'s options and both `omci_*.conf` files are identical. The
2C3's `configd` lacks most router keys and the loop-detection keys, and adds
`SNOOPING_ENABLED` and `RTK_IGMP_*` for its `igmpd`.

What a 2C3 build needs beyond the 2IY3 one:

1. The laser driver: `rtkbosa -c` runs `insert_europa.sh`, which creates
   `/var/config/europa.data` and `rtl8290b.data` with `europacli init flash`
   if missing and loads `europa_drv.ko PON_MODE=1 I2C_PORT=1 INTR_PIN=29
   TXDIS_PIN=13 TXPWR_PIN=0`. The image must keep `europa_drv.ko` (and
   `europacli` for the first-boot generation, or refuse to boot the PON without
   the calibration files) and load it exactly so. The calibration files are
   per stick and must never be rewritten.
2. `pf_rtk.ko` instead of `pf_rg.ko`, no `/proc/rg` writes, no RG init
   replay, and storm control without the `Init_rg_api` defaults.
3. `igmpd` + `igmp_drv.ko` + `libigmpipc.so` and `igmp_gpon.conf` for IGMP
   snooping (`runigmp.sh`), with the `multicast.*` keys going to that file.
4. Its feature plugin set differs (`bdp_00000100.so`, `rdp_00000004.so` added,
   `me_00001000.so` absent); two OMCI ME plugins (`mib_FHOnu.so`,
   `mib_OMCI_ME_ONU_PRI_KEY_INFO.so`) exist only on the 2IY3.
5. `/proc/lan_sds` has only `lan_sds_cfg` and `lan_sds_debug`: no EEPROM or
   `sfp_app` entries, so `sfp.*` is 2IY3-only until the 2C3's EEPROM path is
   known.
6. `startup` clears a board GPIO (`diag debug gpio set pin <n> databit 0`) at
   boot; which pin and why must be read before shipping a 2C3 image.
7. About 4 MB more RAM (27.5 MB against 23.3 MB).

## SerDes modes (`LAN_SDS_MODE`)

The two sticks differ in hardware and firmware, so each table below comes from
that stick's own rootfs only. Both sticks' `boa` write 1, 3, 4 and 7 to
`/proc/lan_sds/lan_sds_cfg`; the kernel handler that would settle every value,
and any kernel message about the mode, is not in the dumps (no kernel image).
Neither `librtk.so` has an enum for these values. "Unconfirmed" means the
stick tester has to read it on a stick.

**2IY3** (`V1.1.4-250620`):

| Value | odi name now | Proposed | Evidence in the 2IY3 rootfs |
|---|---|---|---|
| 1 | `1000base-x` | keep | `boa`: "change to fiber mode", and it writes register `0x021808 = 0x70e0` with it; status page 1000 Mbps |
| 2 | none | `mode2` | none: unconfirmed |
| 3 | `sgmii-mac` | keep | `boa`: "change to sgmii mode"; status page 1000 Mbps; stock default |
| 4 | `mode4` | `2500-force` | `boa`'s status code prints **2500 Mbps** for it; web strings "2.5G(SFP interface force 2500Full)" and "Force SFP Interface to correspond speed and disable auto-negative": 2.5G, AN off |
| 5 | `mode5` | keep | none: unconfirmed |
| 6 | `mode6` | keep | none: unconfirmed |
| 7 | `sgmii-force` | keep | `boa`: "change to sgmii force mode"; status page "1000Mbps(10G->1G)": forced 1G, AN off, for SFP+ host ports |

Confidence: 2.5G at 4 is high (the vendor's own status code); whether it is
2500BASE-X or HSGMII on the wire is unconfirmed, hence the neutral name.
1, 3 and 7 are high. 2, 5 and 6 are unknown.

**2C3** (`V1.0-220923`):

| Value | odi name now | Proposed | Evidence in the 2C3 rootfs |
|---|---|---|---|
| 0 | none | `mode0` | `configd` default (the hs override normally replaces it); effect unconfirmed |
| 1 | `1000base-x` | keep | `boa`: "change to fiber mode", with the same register write |
| 2 | none | `mode2` | none: unconfirmed |
| 3 | `sgmii-mac` | keep | `boa`: "change to sgmii mode" |
| 4 | `mode4` | keep | `boa` cycles to it, printing "change to sgmii force mode" first; speed unconfirmed |
| 5 | `mode5` | keep | none: unconfirmed |
| 6 | `mode6` | keep | none: unconfirmed |
| 7 | `sgmii-force` | keep | `boa`: "change to sgmii force mode"; a 2C3 set to 1 was seen running 7 |

The 2C3 `boa` prints no speed, so nothing in its rootfs says which value, if
any, runs the host link at 2.5G; its `diag` does list a 2.5G MAC force
ability. Confidence for 2.5G on the 2C3: low until tested. The values 4 to 6
keep their neutral names until a stick shows what they do; a public table for
the DFP-34X family is at most a hint of what to try first on the 2C3, and no
evidence for either stick.

Stock `boa` also **auto-detects** the host interface on both sticks: while
the host link has been down for about 20 s it steps through 1, 3, 4 and 7
(writing the register again with 1), and flaps port 0 when the SFP reports no
link. That is why a 2C3 set to 1 was seen running 7, and why a stock stick
set to another value drifts away from it when the host doesn't link. The new
firmware drops `boa`, so this becomes the proposed `host.sds_mode = "auto"`.

A 2.5G host can send more than the ~1.24 Gbit/s GPON upstream, so limit
egress on the host. Neither rootfs changes port bandwidth or flow control
when it changes mode, and both keep `OMCI_TM_OPT` (already `omci.tm_option`),
so no mode-specific key is proposed for them. The test procedure is in
[custom-firmware.md](custom-firmware.md#25g-host-link-serdes-trial).

## Implementation batches

Sizes: S = under a day, M = a few days, L = a week or more (new daemon
logic or stick verification first). Each batch is independent.

1. **OMCI behaviour options** (S): `omci.wan_qos_queues`,
   `omci.port_remapping`, `omci.fake_ok`, `identity.manufacturer` (flash shim
   answers), `omci.feature_options` (renders `omci_custom_opt.conf`),
   `omci.mib_cfg` (renders `omci_mib.cfg`). All omci-restart.
2. **SerDes** (M): rename `mode4` to `2500-force` on the 2IY3, add `mode2`,
   the 2C3's `mode0` and `auto` (the `boa` cycle in `odi daemon`, live), and
   the register write that comes with 1000BASE-X (needs a register access
   without `diag`: find the sockopt `diag register set` uses). Rename 5 and 6,
   and 4 on the 2C3, only once the stick test names them; the value table
   becomes per device.
3. **Port settings** (S): `host.speed`, `host.duplex`, `host.flow_control`
   through `rtk_port_macForceAbility_set`; live + confirm.
4. **QoS / rate limits** (M): `switch.rate_limit.{ingress,egress,include_ifg,ports}`
   (default no limit, as stock), and `rg.rate_limit` once
   `ls /proc/rg` names the entries (2IY3).
5. **MAC table / learning** (S): `switch.aging`, `switch.learning_limit`,
   `switch.learning_limit_action`, `switch.flush_on_link_down`. OMCI's MAC
   bridge profiles also set ageing and limits: same enforce question as storm
   control.
6. **Multicast / IGMP** (M): 2IY3 `multicast.igmp_snooping`,
   `multicast.mld_snooping`, `multicast.igmp_priority` (`/proc/rg`), and
   `switch.mcast_lookup_miss` (both); 2C3 `igmp_gpon.conf`/`igmpd` keys
   `multicast.igmp_version`, `lookup_mode`, `unknown_action`,
   `query_by_profile`, `drop_igmpv1`, `vid_type`, `tag_decision`.
7. **Loop detection** (L): `loop_detect.{enable,interval,recovery,ether_type,vlans}`
   in `odi daemon` (send LBD frames, `/proc/loopback_detect`), optionally
   `loop_detect.hw_rldp`. Owner decision on the default first.
8. **PON / optics / SFP** (M, needs a stick): `pon.led_spec`, `sfp.ddm`,
   `sfp.eeprom.*` (vendor fields the host sees).
9. **System** (M): `management.extra_addresses`, `system.ntp_servers`,
   `system.timezone`, `system.syslog_server`, `system.reboot_schedule`; the
   NTP and syslog keys need BusyBox applets added. Owner decision first.
10. **VLAN** (S once verified): `vlan.mode` values `remote_access` and
    `special_case` (`-iot_vm 2`, `3`), after their effect is known.

## Unknowns that need a stick

| What | Read on a stick |
|---|---|
| `LAN_SDS_MODE` 2, 5, 6 on each stick, 4 on the 2C3, and whether 4 on the 2IY3 is 2500BASE-X or HSGMII | the 2.5G trial in custom-firmware.md, per value: link, speed and AN state on the host, and any kernel message after the write |
| What register `0x021808 = 0x70e0` does with 1000BASE-X | `diag register get 0x021808` in modes 1 and 3 on the stock bank |
| What the 2C3 does with `LAN_SDS_MODE` 0 | `cat /proc/lan_sds/lan_sds_cfg` on a 2C3 whose hs XML lacks the key |
| `-iot_vm 2` (remote access) and `3` (special case) | OMCI VLAN rules (`/proc/omci/*`, `diag vlan`) in each mode against the same OLT |
| `OMCI_FAKE_OK` semantics | OMCI log with 0 and 1 |
| The `/proc/rg` names (rate limits, the rest) | `ls /proc/rg; cat` the rate-limit entries |
| Stock IGMP/MLD snooping state on the 2IY3 | `cat /proc/rg/igmpSnooping /proc/rg/mcast_protocol` |
| Chip defaults for ageing, learning limit, flush-on-link-down, IFG, bandwidth | `odi probe`-style reads, or `diag l2-table get aging-time`, `diag bandwidth get ...` |
| Whether `/proc/lan_sds/eeprom` or `rtk_i2c_eepMirror_write` changes what the host reads | write a vendor-name byte, read it from the host |
| `/proc/lan_sds/sfp_app`, `/proc/power_flag`, `/proc/fastbridge` | the effect of 0 and 1 on DDM, management traffic |
| `pon.led_spec` range and what the LED pins drive on an SFP stick | `rtk_pon_led_SpecType_set` values against the SFP LOS pin |
| The 2C3 `startup` GPIO | disassemble `startup` on the 2C3 (offline), then check the pin |
| The rest of the U-Boot environment | `nv getenv` with no argument |

## Owner decisions

1. **Loop detection default.** Stock ships it on (`LBD_ENABLE=1`); on a
   one-port stick it can shut the only LAN port, which is a lockout.
   Recommended: implement it, default off (deviates from stock); or on as
   stock; or leave it out.
2. **NTP, remote syslog, scheduled reboot.** Recommended: add NTP and remote
   syslog (two BusyBox applets, useful log timestamps), skip the scheduled
   reboot; or add all three; or none.
3. **Raw `omci_mib.cfg` lines as a key.** Recommended: yes, as a list
   (power users already edit the file); or leave the image file fixed.
4. **IPv6 management.** The design turns IPv6 off. Recommended: keep it off;
   or add `management.address6`.
5. **SNMP.** No agent in the image; class c state is meant for `odi show`.
   Recommended: no SNMP; or add a minimal agent later.
6. **`/proc/rg` rate limits** (2IY3) overlap storm control. Recommended:
   leave them out unless a user needs them; or expose `rg.rate_limit`.
7. **SerDes `auto`.** Recommended: offer it but keep the default a fixed
   mode (the stick's own value), since a cycling mode confuses hosts that
   negotiate slowly; or make `auto` the default as stock `boa` does.

## Coverage

<!-- coverage:begin (generated from fw/odi/coverage.tsv by fw/odi/tests/coverage.sh --write-doc; do not edit) -->
### Totals

| Device | a: key exists | b: needs a key | c: read-only state | d: out of scope | functions |
|---|---|---|---|---|---|
| 2iy3 | 123 | 86 | 220 | 1259 | 1688 |
| 2c3 | 120 | 76 | 212 | 970 | 1378 |
| either (rows) | 133 | 99 | 220 | 1284 | 1736 |

| Source | a | b | c | d |
|---|---|---|---|---|
| omci_app-argv | 16 | 2 | 0 | 3 |
| omci_app-flash | 12 | 4 | 0 | 2 |
| omci_app-env | 0 | 0 | 0 | 1 |
| omci_app-proc | 0 | 0 | 0 | 1 |
| omci_app-script | 0 | 0 | 0 | 1 |
| omci_custom_opt.conf | 0 | 2 | 0 | 1 |
| omci_mib.cfg | 0 | 1 | 0 | 1 |
| feature-plugin | 26 | 0 | 0 | 2 |
| module-param | 0 | 2 | 0 | 19 |
| igmp_gpon.conf | 2 | 4 | 0 | 4 |
| igmpd-argv | 0 | 0 | 0 | 2 |
| mib-cs | 26 | 24 | 0 | 150 |
| mib-hs | 8 | 3 | 0 | 51 |
| mib-rs | 0 | 0 | 1 | 11 |
| mib-chain | 0 | 4 | 0 | 18 |
| proc | 3 | 9 | 18 | 49 |
| uboot-env | 0 | 0 | 7 | 10 |
| file | 0 | 0 | 0 | 2 |
| boot | 4 | 3 | 0 | 5 |
| daemon | 1 | 2 | 0 | 6 |
| odi | 6 | 0 | 0 | 0 |
| serdes | 12 | 5 | 0 | 0 |
| rtdrv | 17 | 34 | 194 | 945 |

### Class b: proposed keys, by batch

#### vlan

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `vlan.mode:remote_access` | enum value | adds remote_access | - | omci_app -iot_vt 1 -iot_vm 2 | omci | both | omci_app-argv -iot_vm 2 |
| `vlan.mode:special_case` | enum value | adds special_case | - | omci_app -iot_vt 1 -iot_vm 3 | omci | both | omci_app-argv -iot_vm 3 |

#### omci-options

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `omci.port_remapping` | str | 4 hex bytes "00,01,00,00" | "00,01,00,00" | flash shim: PORT_REMAPPING | omci | both | omci_app-flash get PORT_REMAPPING, mib-hs PORT_REMAPPING |
| `omci.wan_qos_queues` | int | 1..8 | 1 | flash shim: OMCI_WAN_QOS_QUEUE_NUM | omci | both | omci_app-flash get OMCI_WAN_QOS_QUEUE_NUM, mib-cs OMCI_WAN_QOS_QUEUE_NUM |
| `omci.fake_ok` | int | 0..65535 | 1 | flash shim: OMCI_FAKE_OK | omci | both | omci_app-flash get OMCI_FAKE_OK, mib-cs OMCI_FAKE_OK |
| `identity.manufacturer` | str | <=63 printable | "Realtek" | flash shim: HW_CWMP_MANUFACTURER | omci | both | omci_app-flash get HW_CWMP_MANUFACTURER, mib-hs HW_CWMP_MANUFACTURER |
| `omci.feature_options` | list | 0..16 of "<bdp\|rdp\|mc\|me>:<8 hex>=<hex>" | ["bdp:00000080=3", "me:00100000=c"] | /var/config/omci_custom_opt.conf | omci | both | omci_custom_opt.conf 0 00000080 3, omci_custom_opt.conf 3 00100000 c, module-param me_00020000.ko customOpt, module-param me_00100000.ko customOpt |
| `omci.mib_cfg` | list | 0..128 omci_mib.cfg lines | [] = the image file unchanged | /var/config/omci_mib.cfg | omci | both | omci_mib.cfg ME 277 lines (64, all "!"-prefixed) |

#### multicast

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `multicast.lookup_mode` | enum | dmac-vid\|dip-sip\|dip-vid\|dip | "dip" | igmp_gpon.conf l2LookupMode; igmpd restart | live | 2c3 | igmp_gpon.conf l2LookupMode |
| `multicast.igmp_version` | enum | v1\|v2\|v3-basic\|v3-full | "v3-basic" | igmp_gpon.conf igmpOperVer; igmpd restart | live | 2c3 | igmp_gpon.conf igmpOperVer |
| `multicast.unknown_action` | enum | forward\|drop\|trap\|router-port | "forward" | igmp_gpon.conf unknowIp4mcastAct; igmpd restart | live | 2c3 | igmp_gpon.conf unknowIp4mcastAct |
| `multicast.query_by_profile` | bool |  | igmpd built-in (verify) | igmp_gpon.conf treatQueryByMcastProf; igmpd restart | live | 2c3 | igmp_gpon.conf treatQueryByMcastProf |
| `multicast.drop_igmpv1` | bool |  | false | igmpd (RTK_IGMP_DROPV1) | live | 2c3 | mib-cs RTK_IGMP_DROPV1 |
| `multicast.tag_decision` | int | 0..255 | 0 | igmpd (RTK_IGMP_TAGDECISION); meaning to verify | live | 2c3 | mib-cs RTK_IGMP_TAGDECISION |
| `multicast.vid_type` | int | 0..255 | 0 | igmpd (RTK_IGMP_VIDTYPE); meaning to verify | live | 2c3 | mib-cs RTK_IGMP_VIDTYPE |
| `multicast.igmp_snooping` | bool |  | stock-derived (verify on a stick) | 2iy3: /proc/rg/igmpSnooping; 2c3: igmpd (SNOOPING_ENABLED) | live | both | mib-cs SNOOPING_ENABLED, proc /proc/br_igmpsnoop, proc /proc/rg/igmpSnooping, boot startup: rtk_trap_igmpCtrlPkt2CpuEnable_set, daemon igmpd |
| `multicast.mld_snooping` | bool |  | stock-derived (verify on a stick) | 2iy3: /proc/rg/mcast_protocol | live | 2iy3 | proc /proc/rg/mcast_protocol |
| `multicast.igmp_priority` | int | 0..7 | 7 | /proc/rg/assign_igmp_priority | live | 2iy3 | proc /proc/rg/assign_igmp_priority |
| `switch.mcast_lookup_miss` | enum | flood-in-vlan\|flood\|drop\|trap | "flood-in-vlan" | rtk_l2_portLookupMissAction_set (ports 0, 2, type ip-mcast) | live | both | boot startup: ip-mcast lookup-miss flood-in-vlan on ports 0, 2, rtdrv rtk_l2_portLookupMissAction_set |

#### system

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `system.timezone` | str | POSIX TZ | "" | /etc/TZ | live | both | mib-cs DST_ENABLED, mib-cs NTP_TIMEZONE_DB_INDEX, mib-cs POSIX_TZ_STRING |
| `management.extra_addresses` | list | 0..4 CIDR, optional @vid | [] | br0 secondary addresses (stock LAN_IP_ADDR2/LAN_VLAN_ID2) | live+confirm | both | mib-cs LAN_ENABLE_IP2, mib-cs LAN_IP_ADDR2, mib-cs LAN_SUBNET2, mib-cs LAN_VLAN_ID2 |
| `system.ntp_servers` | list | 0..4 host names/addresses | [] | busybox ntpd (needs the applet) | live | 2iy3 | mib-cs NTP_ENABLED, mib-cs NTP_SERVER_HOST1, mib-cs NTP_SERVER_HOST2, mib-cs NTP_SERVER_ID |
| `system.reboot_schedule` | str | HH:MM or empty | "" | odi daemon | live | both | mib-cs REBOOT_TIME |
| `system.syslog_server` | str | host[:port] or empty | "" | busybox syslogd -R (needs the applet) | live | both | mib-cs SYSLOG, mib-cs SYSLOG_LOG_LEVEL |

#### loop-detect

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `loop_detect.recovery` | int | 10..1800 s | 300 | odi daemon; /proc/loopback_detect enableport | live | 2iy3 | mib-cs LBD_CANCEL_PERIOD |
| `loop_detect.enable` | bool |  | true (stock LBD_ENABLE=1; owner decision) | odi daemon: LBD frames + /proc/loopback_detect | live | both | mib-cs LBD_ENABLE, proc /proc/loopback_detect, proc /proc/sys/loopback_detect/lan_port_remapping, daemon loopback (LBD) |
| `loop_detect.ether_type` | int | 0x0600..0xffff | 0xfffa | odi daemon (frame EtherType) | live | 2iy3 | mib-cs LBD_ETHER_TYPE |
| `loop_detect.interval` | int | 1..60 s | 5 | odi daemon | live | 2iy3 | mib-cs LBD_EXIST_PERIOD |
| `loop_detect.vlans` | list | 0..8 VIDs, 0 = untagged | ["0"] | odi daemon | live | 2iy3 | mib-chain LBD_VLAN_TBL |
| `loop_detect.hw_rldp` | bool |  | false | rtk_rldp_config_set/portConfig_set (if the kernel implements them) | live | both | rtdrv rtk_rldp_config_set, rtdrv rtk_rldp_portConfig_set |

#### pon-optics

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `pon.led_spec` | int | 0..15 (verify) | 0 | rtk_pon_led_SpecType_set | reboot | both | mib-hs PON_LED_SPEC, boot startup: PON LED spec, rtdrv rtk_pon_led_SpecType_set |
| `sfp.eeprom` | table | vendor_name, vendor_oui, vendor_pn, vendor_rev, vendor_sn, date_code | unset = factory EEPROM untouched | 2iy3: rtk_i2c_eepMirror_write (or /proc/lan_sds/eeprom) | live | both | proc /proc/lan_sds/eeprom, rtdrv rtk_i2c_eepMirror_set, rtdrv rtk_i2c_eepMirror_write |
| `sfp.ddm` | bool |  | true (stock echo 1 > /proc/lan_sds/sfp_app) | /proc/lan_sds/sfp_app | reboot | 2iy3 | proc /proc/lan_sds/sfp_app |

#### port

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `host.speed` | enum | auto\|1000\|100\|10 | "auto" | rtk_port_macForceAbility_set + macForceAbilityState_set (port 0) | live+confirm | both | mib-chain SW_PORT_TBL, rtdrv rtk_port_macForceAbilityState_set, rtdrv rtk_port_macForceAbility_set |
| `host.duplex` | enum | auto\|full\|half | "auto" | rtk_port_macForceAbility_set (port 0) | live+confirm | both | mib-chain SW_PORT_TBL, rtdrv rtk_port_macForceAbilityState_set, rtdrv rtk_port_macForceAbility_set |
| `host.flow_control` | enum | auto\|on\|off | "auto" | rtk_port_macForceAbility_set (port 0) | live+confirm | both | mib-chain SW_PORT_TBL, rtdrv rtk_port_macForceAbilityState_set, rtdrv rtk_port_macForceAbility_set |

#### qos-rate

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `rg.rate_limit` | table | broadcast\|unknown_da\|unlearned_sa\|arp_request\|ipv4_mcast = rate + ports | off (verify) | /proc/rg/* rate-limit entries (names from `ls /proc/rg`) | live | 2iy3 | proc /proc/rg/<rate limits> |
| `switch.rate_limit.include_ifg` | bool |  | chip default (read on a stick) | rtk_rate_port{Igr,Egr}BandwidthCtrlIncludeIfg_set | live | both | rtdrv rtk_rate_egrBandwidthCtrlIncludeIfg_get, rtdrv rtk_rate_egrBandwidthCtrlIncludeIfg_set, rtdrv rtk_rate_portEgrBandwidthCtrlIncludeIfg_get, rtdrv rtk_rate_portEgrBandwidthCtrlIncludeIfg_set, rtdrv rtk_rate_portIgrBandwidthCtrlIncludeIfg_get, rtdrv rtk_rate_portIgrBandwidthCtrlIncludeIfg_set |
| `switch.rate_limit.egress` | int | 0 = no limit, else kbit/s up to the chip maximum (read it on a stick) | 0 | rtk_rate_portEgrBandwidthCtrlRate_set (ports 0, 2) | live | both | rtdrv rtk_rate_portEgrBandwidthCtrlRate_get, rtdrv rtk_rate_portEgrBandwidthCtrlRate_set |
| `switch.rate_limit.ports` | list | lan\|pon | ["lan"] | which ports the limits apply to | live | both | rtdrv rtk_rate_portEgrBandwidthCtrlRate_get, rtdrv rtk_rate_portEgrBandwidthCtrlRate_set, rtdrv rtk_rate_portIgrBandwidthCtrlRate_get, rtdrv rtk_rate_portIgrBandwidthCtrlRate_set |
| `switch.rate_limit.ingress` | int | 0 = no limit, else kbit/s up to the chip maximum (read it on a stick) | 0 | rtk_rate_portIgrBandwidthCtrlRate_set (ports 0, 2) | live | both | rtdrv rtk_rate_portIgrBandwidthCtrlRate_get, rtdrv rtk_rate_portIgrBandwidthCtrlRate_set |

#### serdes

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `host.sds_mode:mode2` | enum value | adds mode2 (LAN_SDS_MODE 2) | - | /proc/lan_sds/lan_sds_cfg | reboot+confirm | both | serdes LAN_SDS_MODE 2, serdes LAN_SDS_MODE 2 |
| `host.sds_mode:2500-force` | enum value | renames mode4 on the 2IY3 (LAN_SDS_MODE 4) | - | /proc/lan_sds/lan_sds_cfg | reboot+confirm | 2iy3 | serdes LAN_SDS_MODE 4 (name) |
| `host.sds_mode:mode0` | enum value | adds mode0 (LAN_SDS_MODE 0, 2C3 configd default; meaning unknown) | stock 2C3: LAN_SDS_MODE 0 (no hs override) | /proc/lan_sds/lan_sds_cfg | reboot+confirm | 2c3 | serdes LAN_SDS_MODE 0 |
| `host.sds_mode:auto` | enum value | adds auto | stock behaviour: boa cycles 1, 3, 4, 7 while the host link is down | odi daemon: link down > 20 s -> next mode via /proc/lan_sds/lan_sds_cfg (live, no reboot) | live | both | serdes boa: host SerDes auto-detect |

#### mac-table

| Key | Type | Range | Default | Backend | Apply | Device | Covers |
|---|---|---|---|---|---|---|---|
| `switch.aging` | int | 0..1048575 s, 0 = off | chip/RG default (read on a stick) | rtk_l2_aging_set | live | both | rtdrv rtk_l2_aging_get, rtdrv rtk_l2_aging_set |
| `switch.flush_on_link_down` | bool |  | chip default (read on a stick) | rtk_l2_flushLinkDownPortAddrEnable_set | live | both | rtdrv rtk_l2_flushLinkDownPortAddrEnable_set |
| `switch.learning_limit_action` | enum | forward\|drop\|trap | "forward" | rtk_l2_portLimitLearningCntAction_set | live | both | rtdrv rtk_l2_limitLearningCntAction_set, rtdrv rtk_l2_limitLearningEntryAction_set, rtdrv rtk_l2_portLimitLearningCntAction_set |
| `switch.learning_limit` | int | 0..2048, 0 = unlimited | 0 | rtk_l2_portLimitLearningCnt_set (port 0) | live | both | rtdrv rtk_l2_limitLearningCnt_set, rtdrv rtk_l2_portLimitLearningCnt_set |

### Class a: covered by existing keys

| Key | Functions |
|---|---|
| `identity.gpon_sn` | omci_app-argv -s, omci_app-flash get GPON_SN, mib-hs GPON_SN, rtdrv rtk_gpon_serialNumber_set |
| `identity.ploam_password` | omci_app-argv -p, mib-cs GPON_PLOAM_PASSWD, rtdrv rtk_gpon_password_set |
| `identity.loid` | omci_app-argv -l, mib-cs LOID, mib-cs LOID_OLD |
| `identity.loid_password` | omci_app-argv -w, mib-cs LOID_PASSWD, mib-cs LOID_PASSWD_OLD |
| `omci.log,omci.log_mask` | omci_app-argv -f |
| `omci.debug` | omci_app-argv -d, mib-cs OMCI_DBGLVL |
| `omci.custom.bdp` | omci_app-argv -cb, feature-plugin bdp_00000001.ko, feature-plugin bdp_00000002.ko, feature-plugin bdp_00000008.so, feature-plugin bdp_00000010.ko, feature-plugin bdp_00000080.so, feature-plugin bdp_00000100.ko, 2c3 feature-plugin bdp_00000100.so, mib-cs OMCI_CUSTOM_BDP |
| `omci.custom.rdp` | omci_app-argv -cr, feature-plugin rdp_00000001.so, feature-plugin rdp_00000002.ko, 2c3 feature-plugin rdp_00000004.so, mib-cs OMCI_CUSTOM_RDP |
| `omci.custom.mcast` | omci_app-argv -cmc, feature-plugin mc_00000001.so, feature-plugin mc_00000002.so, feature-plugin mc_00000004.so, mib-cs OMCI_CUSTOM_MCAST |
| `omci.custom.me` | omci_app-argv -cme, feature-plugin me_00000001.ko, feature-plugin me_00000004.so, feature-plugin me_00000008.so, feature-plugin me_00000040.so, feature-plugin me_00000100.so, feature-plugin me_00000200.ko, 2iy3 feature-plugin me_00001000.so, feature-plugin me_00008000.so, feature-plugin me_00010000.so, feature-plugin me_00020000.ko, feature-plugin me_00040000.so, feature-plugin me_00080000.so, feature-plugin me_00100000.ko, mib-cs OMCI_CUSTOM_ME |
| `vlan.mode` | omci_app-argv -iot_vt, omci_app-argv -iot_vm, mib-cs VLAN_CFG_TYPE, mib-cs VLAN_MANU_MODE |
| `vlan.vid` | omci_app-argv -iot_vid, mib-cs VLAN_MANU_TAG_VID |
| `vlan.priority` | omci_app-argv -iot_pri, mib-cs VLAN_MANU_TAG_PRI |
| `omci.veip_slot` | omci_app-argv -slot_veip, mib-cs OMCI_VEIP_SLOT_ID |
| `omci.mac_filter_mc` | omci_app-argv -pon_mac_filter_mc, 2c3 igmp_gpon.conf gponMacFilterMc, 2iy3 igmp_gpon.conf gponMacFilterMc |
| `identity.mac_key` | omci_app-flash get MAC_KEY, mib-hs MAC_KEY |
| `identity.mac` | omci_app-flash get ELAN_MAC_ADDR, mib-hs ELAN_MAC_ADDR, boot startup: br0, eth0.2, ELAN MAC |
| `identity.hw_version` | omci_app-flash get HW_HWVER, mib-hs HW_HWVER |
| `identity.vendor_id` | omci_app-flash get PON_VENDOR_ID, mib-hs PON_VENDOR_ID |
| `omci.tm_option` | omci_app-flash get OMCI_TM_OPT, mib-cs OMCI_TM_OPT |
| `omci.omcc_version` | omci_app-flash get OMCC_VER, mib-cs OMCC_VER |
| `identity.onu_model` | omci_app-flash get GPON_ONU_MODEL, mib-hs GPON_ONU_MODEL |
| `identity.vendor_product_code` | omci_app-flash get OMCI_VENDOR_PRODUCT_CODE, mib-cs OMCI_VENDOR_PRODUCT_CODE |
| `omci.sw_version` | omci_app-flash get OMCI_SW_VER1, omci_app-flash get OMCI_SW_VER2, mib-cs OMCI_SW_VER1, mib-cs OMCI_SW_VER2 |
| `identity.hw_serial` | omci_app-flash get HW_SERIAL_NO, mib-hs HW_SERIAL_NO |
| `management.address` | mib-cs LAN_IP_ADDR, mib-cs LAN_SUBNET, boot startup: LAN IP on br0, 2iy3 rtdrv rtk_rg_intfInfo_find, 2iy3 rtdrv rtk_rg_lanInterface_add |
| `host.sds_mode` | mib-hs LAN_SDS_MODE, 2iy3 proc /proc/lan_sds/lan_sds_cfg, 2c3 proc /proc/lan_sds/lan_sds_cfg, 2iy3 serdes LAN_SDS_MODE 1, 2c3 serdes LAN_SDS_MODE 1, 2iy3 serdes LAN_SDS_MODE 3, 2c3 serdes LAN_SDS_MODE 3, 2iy3 serdes LAN_SDS_MODE 4, 2c3 serdes LAN_SDS_MODE 4, 2iy3 serdes LAN_SDS_MODE 5, 2c3 serdes LAN_SDS_MODE 5, 2iy3 serdes LAN_SDS_MODE 6, 2c3 serdes LAN_SDS_MODE 6, 2iy3 serdes LAN_SDS_MODE 7, 2c3 serdes LAN_SDS_MODE 7 |
| `management.vlan` | 2iy3 mib-cs LAN_VLAN_ID1 |
| `omci.log` | mib-cs OMCI_LOGFILE |
| `omci.log_mask` | mib-cs OMCI_LOGFILE_MASK |
| `omci.olt_mode` | mib-cs OMCI_OLT_MODE |
| `system.watchdog` | proc /proc/watchdog/watchdog_flag, boot rc34 watchdog |
| `switch.storm_control.broadcast,switch.storm_control.unknown_unicast,switch.storm_control.unknown_multicast,switch.storm_control.multicast,switch.storm_control.unit,switch.storm_control.ports` | 2iy3 boot Init_rg_api storm control, rtdrv rtk_rate_shareMeterMode_get, rtdrv rtk_rate_shareMeterMode_set, rtdrv rtk_rate_shareMeter_get, rtdrv rtk_rate_shareMeter_set, rtdrv rtk_rate_stormControlEnable_get, rtdrv rtk_rate_stormControlEnable_set, rtdrv rtk_rate_stormControlMeterIdx_get, rtdrv rtk_rate_stormControlMeterIdx_set, rtdrv rtk_rate_stormControlPortEnable_get, rtdrv rtk_rate_stormControlPortEnable_set |
| `pon.cdr_reset` | daemon pondetect: CDR reset, rtdrv rtk_ponmac_serdesCdr_reset |
| `ssh.port` | odi dropbear port |
| `ssh.authorized_keys` | odi dropbear authorized_keys |
| `management.gateway` | odi default route for management |
| `switch.enforce_storm_control` | odi storm-control re-assert loop (examples rc.local) |
| `system.trial_timeout` | odi trial guard: health deadline of a new bank |
| `system.trial_omci` | odi trial guard: omci_app required for a healthy trial |
| `switch.max_frame` | rtdrv rtk_switch_maxPktLenByPort_get, rtdrv rtk_switch_maxPktLenByPort_set |

### Class c: read-only state (odi show, metrics)

| Device | Source | Reason | Functions |
|---|---|---|---|
| 2iy3 | mib-rs | loop detection per-port state (runtime) | LBD_PORT_STATUS |
| 2iy3 | proc | EEPROM/DDM dump for odi show optics | /proc/lan_sds/dump_eeprom |
| both | proc | watchdog state | /proc/watchdog/registers |
| both | proc | capabilities | /proc/realtek/sys_capability, /proc/realtek/uni_capability |
| 2iy3 | proc | IP stats | /proc/ipstats |
| 2iy3 | proc | clock | /proc/rtc |
| both | proc | OMCI driver state dump (odi show omci) | /proc/omci/cfAlloc, /proc/omci/debugInfo, /proc/omci/f2dq, /proc/omci/l2, /proc/omci/mb, /proc/omci/macFilter, /proc/omci/pMacFilter, /proc/omci/uniQos, /proc/omci/usage, /proc/omci/veip, /proc/omci/vgf |
| both | proc | standard kernel state | /proc/{meminfo,mtd,cmdline,net/dev,stat,version,...} |
| both | uboot-env | running bank (odi system firmware status) | sw_active |
| both | uboot-env | committed bank; set only by odi system firmware install --commit | sw_commit |
| both | uboot-env | one-shot trial bank; set only by odi system firmware install | sw_tryactive |
| both | uboot-env | bank 0 version (OMCI software image ME); writing it for a new bank is a Todo | sw_version0 |
| both | uboot-env | as sw_version0 | sw_version1 |
| both | uboot-env | bank 0 validity (omci_app) | sw_valid0 |
| both | uboot-env | as sw_valid0 | sw_valid1 |
| both | rtdrv | GPON state/counters (odi show pon) | rtk_gpon_aesKeySwitch_get, rtk_gpon_alarmStatus_get, rtk_gpon_autoBoh_get, rtk_gpon_autoTcont_get, rtk_gpon_berInterval_get, rtk_gpon_broadcastPass_get, rtk_gpon_dbruBlockSize_get, rtk_gpon_devInfo_show, rtk_gpon_dsFecSts_get, rtk_gpon_dsFlow_get, rtk_gpon_dsFlow_show, rtk_gpon_eqdOffset_get, rtk_gpon_extMsg_get, rtk_gpon_flowCounter_get, rtk_gpon_flowCounter_show, rtk_gpon_globalCounter_get, rtk_gpon_globalCounter_show, rtk_gpon_gtc_show, rtk_gpon_macEntry_get, rtk_gpon_macFilterMode_get, rtk_gpon_macTable_show, rtk_gpon_mcForceMode_get, rtk_gpon_multicastAddrCheck_get, rtk_gpon_nonMcastPass_get, rtk_gpon_parameter_get, rtk_gpon_password_get, rtk_gpon_ponStatus_get, rtk_gpon_powerLevel_get, rtk_gpon_ppsCnt_readClear, rtk_gpon_rdi_get, rtk_gpon_rogueSdCnt_get, rtk_gpon_serialNumber_get, rtk_gpon_tcontCounter_get, rtk_gpon_tcontCounter_show, rtk_gpon_tcont_get, rtk_gpon_tcont_show, rtk_gpon_usFecSts_get, rtk_gpon_usFlow_get, rtk_gpon_usFlow_show, rtk_gpon_version_show |
| both | rtdrv | emulated SFP EEPROM contents | rtk_i2c_eepMirror_get, rtk_i2c_eepMirror_read |
| both | rtdrv | MAC table / learning state (odi show mac-table) | rtk_l2_addr_get, rtk_l2_camState_get, rtk_l2_extMemberConfig_get, rtk_l2_extPortEgrFilterMask_get, rtk_l2_flushLinkDownPortAddrEnable_get, rtk_l2_illegalPortMoveAction_get, rtk_l2_ip6mcReservedAddrEnable_get, rtk_l2_ipMcastAddr_get, rtk_l2_ipmcGroupExtMemberIdx_get, rtk_l2_ipmcGroupExtPortmask_get, rtk_l2_ipmcGroupLookupMissHash_get, rtk_l2_ipmcGroup_get, rtk_l2_ipmcMode_get, rtk_l2_ipmcSipFilter_get, rtk_l2_ipmcVlanMode_get, rtk_l2_ipv6mcMode_get, rtk_l2_learningCnt_get, rtk_l2_limitLearningCntAction_get, rtk_l2_limitLearningCnt_get, rtk_l2_limitLearningEntryAction_get, rtk_l2_limitLearningOverStatus_clear, rtk_l2_limitLearningOverStatus_get, rtk_l2_limitLearningPortMask_get, rtk_l2_lookupMissAction_get, rtk_l2_lookupMissFloodPortMask_get, rtk_l2_mcastAddr_get, rtk_l2_newMacOp_get, rtk_l2_nextValidAddrOnPort_get, rtk_l2_nextValidAddr_get, rtk_l2_nextValidEntry_get, rtk_l2_nextValidIpMcastAddr_get, rtk_l2_nextValidMcastAddr_get, rtk_l2_portAgingEnable_get, rtk_l2_portIpmcAction_get, rtk_l2_portLearningCnt_get, rtk_l2_portLimitLearningCntAction_get, rtk_l2_portLimitLearningCnt_get, rtk_l2_portLimitLearningOverStatus_clear, rtk_l2_portLimitLearningOverStatus_get, rtk_l2_portLookupMissAction_get, rtk_l2_srcPortEgrFilterMask_get, rtk_l2_vidUnmatchAction_get |
| both | rtdrv | PON MAC state (odi show pon/optics) | rtk_ponmac_bwThreshold_get, rtk_ponmac_egrBandwidthCtrlRate_get, rtk_ponmac_egrScheduleIdRate_get, rtk_ponmac_flow2Queue_get, rtk_ponmac_linkState_get, rtk_ponmac_losState_get, rtk_ponmac_mode_get, rtk_ponmac_queue_get, rtk_ponmac_schedulingType_get, rtk_ponmac_sidValid_get, rtk_ponmac_transceiver_get, rtk_ponmac_txDisGpioId_get, rtk_ponmac_txPowerGpioId_get |
| both | rtdrv | link state (odi show status) | rtk_port_cpuPortId_get, rtk_port_flowctrl_get, rtk_port_link_get, rtk_port_speedDuplex_get |
| both | rtdrv | forced link state | rtk_port_macForceAbilityState_get, rtk_port_macForceAbility_get |
| both | rtdrv | meter exceed flags | rtk_rate_shareMeterExceed_clear, rtk_rate_shareMeterExceed_get |
| 2iy3 | rtdrv | state (duplicates direct calls) | rtk_rg_driverVersion_get, rtk_rg_interfaceMibCounter_get, rtk_rg_portMibInfo_get, rtk_rg_portStatus_get |
| both | rtdrv | loop detection state | rtk_rldp_config_get, rtk_rldp_init, rtk_rldp_portConfig_get, rtk_rldp_portStatus_clear, rtk_rldp_portStatus_get, rtk_rldp_status_get |
| both | rtdrv | counters (odi show counters) | rtk_stat_global_get, rtk_stat_global_getAll, rtk_stat_global_reset, rtk_stat_hostCnt_get, rtk_stat_log_get, rtk_stat_pktInfo_get, rtk_stat_port_get, rtk_stat_port_getAll, rtk_stat_port_reset |
| both | rtdrv | counter engine settings | rtk_stat_hostState_get, rtk_stat_logCtrl_get, rtk_stat_mibCntMode_get, rtk_stat_mibCntTagLen_get, rtk_stat_mibLatchTimer_get, rtk_stat_mibSyncMode_get, rtk_stat_rstCntValue_get |
| both | rtdrv | state for odi probe/show (debug) | rtk_svlan_c2s_get, rtk_svlan_deiKeepState_get, rtk_svlan_dmacVidSelForcedState_get, rtk_svlan_dmacVidSelState_get, rtk_svlan_enhancedFidEnable_get, rtk_svlan_enhancedFid_get, rtk_svlan_extPortPvid_get, rtk_svlan_fidEnable_get, rtk_svlan_fid_get, rtk_svlan_ipmc2s_get, rtk_svlan_l2mc2s_get, rtk_svlan_lookupType_get, rtk_svlan_memberPortEntry_get, rtk_svlan_memberPort_get, rtk_svlan_portSvid_get, rtk_svlan_priorityRef_get, rtk_svlan_priority_get, rtk_svlan_servicePort_get, rtk_svlan_sp2cPriority_get, rtk_svlan_sp2cUnmatchCtagging_get, rtk_svlan_sp2c_get, rtk_svlan_svlanFunctionEnable_get, rtk_svlan_tpidEnable_get, rtk_svlan_tpidEntry_get, rtk_svlan_trapPri_get, rtk_svlan_unmatchAction_get, rtk_svlan_untagAction_get, rtk_vlan_cfiKeepEnable_get, rtk_vlan_extPortProtoVlan_get, rtk_vlan_extPortPvid_get, rtk_vlan_extPort_get, rtk_vlan_extPortmaskCfg_get, rtk_vlan_extPortmaskIndex_get, rtk_vlan_fidMode_get, rtk_vlan_fid_get, rtk_vlan_keepType_get, rtk_vlan_leaky_get, rtk_vlan_lutSvlanHashState_get, rtk_vlan_policingEnable_get, rtk_vlan_policingMeterIdx_get, rtk_vlan_portAcceptFrameType_get, rtk_vlan_portEgrTagKeepType_get, rtk_vlan_portFid_get, rtk_vlan_portIgrFilterEnable_get, rtk_vlan_portLeaky_get, rtk_vlan_portPriority_get, rtk_vlan_portProtoVlan_get, rtk_vlan_portPvid_get, rtk_vlan_port_get, rtk_vlan_priorityEnable_get, rtk_vlan_priority_get, rtk_vlan_protoGroup_get, rtk_vlan_reservedVidAction_get, rtk_vlan_stg_get, rtk_vlan_tagModeIp4mc_get, rtk_vlan_tagModeIp6mc_get, rtk_vlan_tagMode_get, rtk_vlan_transparentEnable_get, rtk_vlan_vlanFunctionEnable_get |
| both | rtdrv | chip info (odi show status) | rtk_switch_csExtId_get, rtk_switch_deviceInfo_get, rtk_switch_patch_info_get, rtk_switch_version_get |

### Class d: out of scope, with the reason

| Device | Source | Reason | Functions |
|---|---|---|---|
| both | omci_app-argv | TR-069 over OMCI (DUAL_MGMT_MODE: disable\|enable_wq\|enable_bc_mc\|enable_wq_bc_mc); TR-069 is out of scope, odi always passes disable | -m |
| both | omci_app-argv | device type bridge\|router\|hybrid: fixed bridge by design (router/hybrid are router-only) | -t |
| both | omci_app-argv | VoIP vendor (1 with /etc/rc_voip): VoIP, no POTS on the stick; odi passes 0 | -voice_vendor |
| both | omci_app-flash | omci_app writes runtime values back; the shim keeps them in RAM (design), nothing to configure | set <KEY> <n> |
| both | omci_app-flash | MIB reset to factory defaults from the hsq plugin: refused by the shim (OMCI hazards) | default cs\|hs |
| both | omci_app-env | OLT bank activate/commit: refused by the nv shim (decided) | nv setenv sw_* |
| both | omci_app-proc | OLT-requested reboot; legitimate, stays (OMCI hazards) | /proc/load_reboot |
| both | omci_app-script | OMCI software download: always refused (decided) | fwu_starter.sh |
| both | omci_custom_opt.conf | keep-my-copy flag; odi keeps a copy whose DEBUG_MODE is non-zero, as runomci.sh does | DEBUG_MODE |
| both | omci_mib.cfg | as omci_custom_opt.conf | DEBUG_MODE |
| both | feature-plugin | TR-069 over OMCI; out of scope | libtr142.so / rtk_tr142.ko |
| 2c3 | feature-plugin | IPC between omci_app and igmpd; no settings of its own (igmpd keys are under multicast.*) | libigmpipc.so |
| both | module-param | no module parameters (modinfo lists none) | omcidrv.ko |
| 2iy3 | module-param | no module parameters | pf_rg.ko |
| 2c3 | module-param | no module parameters | pf_rtk.ko, igmp_drv.ko |
| 2iy3 | module-param | no module parameters; TR-069, out of scope | rtk_tr142.ko |
| 2iy3 | module-param | RTL8290 laser driver: not loaded on the 2IY3 (hardware this stick does not drive) | europa_drv.ko PON_MODE, europa_drv.ko I2C_PORT, europa_drv.ko INTR_PIN, europa_drv.ko TXDIS_PIN, europa_drv.ko TXPWR_PIN, europa_drv.ko loopmode, europa_drv.ko W6932 |
| 2c3 | module-param | board wiring, fixed: rtkbosa/insert_europa.sh pass PON_MODE=1 I2C_PORT=1 INTR_PIN=29 TXDIS_PIN=13 TXPWR_PIN=0; the 2C3 image must load it so | europa_drv.ko PON_MODE, europa_drv.ko I2C_PORT, europa_drv.ko INTR_PIN, europa_drv.ko TXDIS_PIN, europa_drv.ko TXPWR_PIN |
| 2c3 | module-param | laser loop mode / analogue gain: factory tuning, stock never passes it; a wrong value can make the ONU a rogue on the PON | europa_drv.ko loopmode, europa_drv.ko W6932 |
| 2c3 | igmp_gpon.conf | workaround for the 9601B test chip (comment in the file); stock 0 | gponMacTblReplaceL2MacTbl |
| 2c3 | igmp_gpon.conf | debug logging | logEnable |
| 2c3 | igmp_gpon.conf | GPON always (PON_MODE fixed) | ponMode |
| 2c3 | igmp_gpon.conf | keep-my-copy flag, as omci_custom_opt.conf | DEBUG_MODE |
| 2c3 | igmpd-argv | config file path, fixed | argv -f |
| 2c3 | igmpd-argv | SDK type luna/OpenWrt, fixed luna | argv -s |
| 2iy3 | mib-cs | router (routing, firewall, NAT, ALG, UPnP, DHCP options, RG router VLANs) | ACL_CAPABILITY, DDNS_CAPABILITY, DMZ_ENABLE, DMZ_IP, FWD_BIND_INTERNET_VLAN_ID, FWD_BIND_OTHER_VLAN_ID, FWD_CPU_SVLAN_ID, FWD_CPU_VLAN_ID, FWD_PROTO_BLOCK_VLAN_ID, IGMP_PROXY, IGMP_PROXY_ITF, IPF_IN_ACTION, IPF_OUT_ACTION, MACF_IN_ACTION, MACF_OUT_ACTION, MIB_IP_ALG_FTP, MIB_IP_ALG_H323, MIB_IP_ALG_PPTP, MIB_IP_ALG_SIP, PORT_FW_ENABLE, RIP_ENABLE, RIP_VERSION |
| both | mib-cs | DSL/ATM: no DSL hardware | ADSLDBG, ADSL_HIGH_INP, ADSL_MODE, ADSL_OLR, ADSL_TONE, LAN_AUTOSEARCH, VC_AUTOSEARCH |
| both | mib-cs | router (routing, firewall, NAT, ALG, UPnP, DHCP options, RG router VLANs) | BOOT_FILENAME, LAN_RIP, NTP_EXT_ITF, SPC_ENABLED, SPC_IPTYPE, TFTP_SERVER_ADDR, UPNP, UPNP_EXT_ITF |
| both | mib-cs | brctl setageing on br0, whose only port is eth0.2 (management): no effect; switch ageing is switch.aging | BR_AGEING_TIME |
| both | mib-cs | STP on br0 (one port); 2C3 default 0, 2IY3 1; stock default differs: 2IY3 '1', 2C3 '0' | BR_STP_ENABLED |
| both | mib-hs | configd self-test entry | BYTE, DWORD, INT1, INT2, WORD |
| both | mib-cs | router host name (DHCP/UPnP) | DEVICE_NAME |
| both | mib-cs | always bridge (design); stock 2IY3 ships router | DEVICE_TYPE |
| 2iy3 | mib-cs | DHCP server/client: router | DHCPS, DHCPS_DNS1, DHCPS_DNS2, DHCPS_DNS3, DHCPV6R_UPPER_IFINDEX, DHCPV6S_CLIENT_DUID, DHCPV6S_DEFAULT_LEASE, DHCPV6S_PREFERRED_LIFETIME, DHCPV6S_PREFIX_LENGTH, DHCPV6S_RANGE_END, DHCPV6S_RANGE_START, DHCPV6S_REBIND_TIME, DHCPV6S_RENEW_TIME, DHCPV6_MODE, DHCP_MODE, DHCP_SUBNET_MASK, LAN_DHCP, LAN_DHCP_DNS_OPT, LAN_DHCP_DOMAIN, LAN_DHCP_END, LAN_DHCP_GATEWAY, LAN_DHCP_LEASE, LAN_DHCP_POOLUSE, LAN_DHCP_POOL_END, LAN_DHCP_POOL_START, LAN_DHCP_START |
| both | mib-cs | DHCP server/client: router | DHCP_PORT_FILTER |
| both | mib-cs | startup reads it for the router WAN set-up; no bridge-path use found | DIRECT_BRIDGE_MODE |
| 2iy3 | mib-cs | router WAN DMAC-to-CVID translation (/proc/rg/wan_dmac2cvid_force_disabled) | DMAC2CVID_DISABLE |
| both | mib-cs | router IPv6/DNS (RA, DHCPv6, DNS relay); IPv6 management is an owner decision | DNS1, DNS2, DNS3, DNS_MODE |
| 2iy3 | mib-cs | router IPv6/DNS (RA, DHCPv6, DNS relay); IPv6 management is an owner decision | DNSV61, DNSV62, DNSV63, DNSV6_MODE, IPV6_LAN_IP_ADDR, LAN_IPV6_ADDR1, LAN_IPV6_ADDR2, LAN_IPV6_MODE1, LAN_IPV6_MODE2, LAN_IPV6_PREFIX_LEN1, LAN_IPV6_PREFIX_LEN2, LAN_IP_VERSION1, LAN_IP_VERSION2, V6_ADVCURHOPLIMIT, V6_ADVDEFAULTLIFETIME, V6_ADVLINKMTU, V6_ADVREACHABLETIME, V6_ADVRETRANSTIMER, V6_AUTONOMOUS, V6_IPF_IN_ACTION, V6_IPF_OUT_ACTION, V6_IPV6_ENABLE, V6_MANAGEDFLAG, V6_MAXRTRADVINTERVAL, V6_MINRTRADVINTERVAL, V6_ONLINK, V6_OTHERCONFIGFLAG, V6_PREFERREDLIFETIME, V6_PREFIX_ENABLE, V6_PREFIX_IP, V6_PREFIX_LEN, V6_PREFIX_MODE, V6_RDNSS1, V6_RDNSS2, V6_SENDADVERT, V6_ULAPREFIX, V6_ULAPREFIX_LEN, V6_ULAPREFIX_PREFER_TIME, V6_ULAPREFIX_VALID_TIME, V6_ULAPrefixEnable, V6_VALIDLIFETIME |
| both | mib-cs | TR-069 over OMCI: out of scope | DUAL_MGMT_MODE |
| both | mib-cs | web UI / telnet logins: odi is key-only SSH | E8BDUSER_NAME, E8BDUSER_PASSWORD, SUSER_NAME, SUSER_PASSWORD, USER_NAME, USER_PASSWORD |
| both | mib-hs | EPON only; the image is GPON only | EPON_EXTONU_MODEL, EPON_ONU_MODEL, EPON_SILENT_MODE |
| both | mib-cs | only for PON_MODE 3 (fibre ethernet), not a GPON function | FIBER_MODE |
| both | mib-cs | web UI input format for the PLOAM password (ASCII/hex); omci_app gets the stored string, identity.ploam_password takes it as is | GPON_PLOAM_FORMAT |
| both | mib-hs | Wi-Fi: the stick has no radio | HW_ANT_DIVERSITY, HW_CCA_MODE, HW_CS_THRESHOLD, HW_FON_KEYWORD, HW_PHY_TYPE, HW_RF_TYPE, HW_TX_ANT, HW_WLAN0_11N_PA_TYPE, HW_WLAN0_11N_TARGET_PWR, HW_WLAN0_11N_THER, HW_WLAN0_11N_THER_2, HW_WLAN0_11N_TRSWITCH, HW_WLAN0_11N_TRSWPAPE_C9, HW_WLAN0_11N_TRSWPAPE_CC, HW_WLAN0_11N_TSSI1, HW_WLAN0_11N_TSSI2, HW_WLAN0_11N_XCAP, HW_WLAN0_11N_XCAP_2, HW_WLAN0_COUNTRYCODE, HW_WLAN0_COUNTRYSTR, HW_WLAN0_REG_DOMAIN, HW_WLAN0_TX_POWER_CCK_A, HW_WLAN0_TX_POWER_CCK_B, HW_WLAN0_TX_POWER_DIFF_HT20, HW_WLAN0_TX_POWER_DIFF_HT40_2S, HW_WLAN0_TX_POWER_DIFF_OFDM, HW_WLAN0_TX_POWER_HT40_1S_A, HW_WLAN0_TX_POWER_HT40_1S_B, HW_WLAN1_COUNTRYCODE, HW_WLAN1_COUNTRYSTR, HW_WLAN_LED_TYPE, WIFI_SUPPORT, WLAN_MAC_ADDR |
| both | mib-hs | TR-069 product class: out of scope | HW_CWMP_PRODUCTCLASS |
| both | mib-cs | stock console/init behaviour; the new image owns inittab | INIT_LINE |
| both | mib-cs | as INIT_LINE | INIT_SCRIPT |
| 2iy3 | mib-cs | RG LAN interface port mask: fixed port 0 + CPU | LAN_PORT_MASK1 |
| 2iy3 | mib-cs | as LAN_PORT_MASK1 | LAN_PORT_MASK2 |
| both | mib-hs | startup applies it only when PON_MODE=2 (EPON laser polarity) | LASER_POLARITY_TYPE |
| 2iy3 | mib-cs | RG init param: part of the replay | MAC_BASED_TAG_DECISION |
| both | mib-cs | size of the web UI log buffer | MAXLOGLEN |
| both | mib-cs | router MAC access control | MIB_ETH_MAC_CTRL |
| both | mib-cs | Wi-Fi: no radio | MIB_WLAN_MAC_CTRL |
| both | mib-cs | factory test flag | MP_FIN |
| both | mib-cs | factory test mode | MP_MODE |
| both | mib-cs | web UI language | MULTI_LINGUAL_STATE |
| 2iy3 | mib-rs | TR-069: out of scope | OMCI_ACS_CONFIGURED, OMCI_ACS_PASSWD, OMCI_ACS_URL, OMCI_ACS_USERNAME, OMCI_TR069_IF_ID |
| both | mib-cs | read by no kept program (omci_app/plugins do not ask the shim for it); purpose unknown, web UI only | OMCI_PORT_TYPE |
| both | mib-hs | TR-069 DeviceInfo OUI (web GPON page); no OMCI reader | OUI |
| both | mib-hs | GPON/EPON auto-detect + reboot: off by design | PON_DETECT_ENABLE |
| both | mib-hs | always GPON (EPON/fibre modes need hardware/firmware this image drops) | PON_MODE |
| both | mib-cs | PPPoE: router | PROVINCE_TRAP_PPPOE_TRAFFIC |
| both | mib-hs | enables the Fiber Reset / factory-reset trigger: gone deliberately | RESTORE_DEFAULT_EN |
| both | mib-rs | TR-069: out of scope | RS_CWMP_SESSION_END_TIME, RS_CWMP_SESSION_START_TIME |
| both | mib-rs | web UI diagnostics runtime values | RS_PING_HOST, RS_PING_INTF, RS_TRACEROUTE_HOST, RS_TRACEROUTE_INTF |
| both | mib-cs | TR-069: out of scope | RTK_DEVID_MANUFACTURER, RTK_DEVID_OUI, RTK_DEVID_PRODUCTCLASS, RTK_DEVINFO_HWVER, RTK_DEVINFO_SPECVER, RTK_DEVINFO_SWVER |
| 2c3 | mib-cs | igmpd debug output | RTK_IGMP_DBGEN |
| both | mib-cs | no SNMP agent in the image (owner decision whether SNMP is wanted) | SNMP_SYS_NAME |
| both | mib-hs | web UI / telnet logins: odi is key-only SSH | SUPER_NAME, SUPER_PASSWORD |
| both | mib-cs | web UI log display level | SYSLOG_DISPLAY_LEVEL |
| both | mib-hs | factory (mass production) test | TEST_MAC_ADDR |
| 2iy3 | mib-cs | RG internal VLAN for untagged WANs (router) | UNTAG_WAN_VLAN_ID |
| both | mib-cs | router WAN mode mask | WAN_MODE |
| both | mib-hs | RG WAN port index: part of the RG init params replay | WAN_PHY_PORT |
| 2iy3 | mib-cs | web UI / telnet logins: odi is key-only SSH | WEB_AUTOLOGOUT, WEB_REFRESH |
| 2iy3 | mib-chain | web UI/telnet access ACL; odi has SSH keys | ACL_IP_TBL |
| both | mib-chain | WAN connection table (RG WAN interfaces): router; in bridge mode omci_app builds the data path | ATM_VC_TBL |
| both | mib-chain | DSL/ATM: no DSL hardware | AUTO_PVC_SEARCH_TBL |
| 2iy3 | mib-chain | DHCPv6 server: router | DHCPV6S_DOMAIN_SEARCH_TBL, DHCPV6S_NAME_SERVER_TBL |
| both | mib-chain | DHCP server: router | DHCP_RESERVED_IPADDR_TBL, MAC_BASE_DHCP_TBL |
| both | mib-chain | EPON only | EPON_LLID_TBL |
| 2iy3 | mib-chain | routing: router | IPV6_ROUTE_TBL, IP_ROUTE_TBL |
| 2iy3 | mib-chain | firewall: router | IP_PORT_FILTER_TBL, V6_IP_PORT_FILTER_TBL |
| 2iy3 | mib-chain | router MAC filter (OMCI MAC bridge port filter tables cover the bridge case) | MAC_FILTER_TBL |
| 2iy3 | mib-chain | dynamic DNS: router | MIB_DDNS_TBL |
| 2iy3 | mib-chain | router port binding | PORT_BINDING_TBL |
| 2iy3 | mib-chain | port forwarding: router | PORT_FW_TBL |
| both | mib-chain | PPPoE: router | PPPOE_SESSION_TBL |
| both | mib-chain | routing: router | RIP_TBL |
| 2c3 | proc | SerDes debug | /proc/lan_sds/lan_sds_debug |
| 2iy3 | proc | SerDes mirror, debug | /proc/lan_sds/mirror |
| both | proc | kernel default, stock never writes it; a wrong value reboot-loops the stick | /proc/watchdog/kick_wdg_time |
| both | proc | as kick_wdg_time | /proc/watchdog/wdg_timeout |
| both | proc | fixed: odi init writes "0 eth0.2" | /proc/rtl8686gmac/dev_port_mapping |
| both | proc | fixed: odi init writes 0 as startup does (meaning unverified) | /proc/power_flag |
| both | proc | PON_MODE 3 (fibre ethernet) only | /proc/fiber_mode |
| both | proc | factory reset trigger: gone deliberately | /proc/load_default |
| both | proc | factory LED test | /proc/led_test |
| both | proc | factory test | /proc/mptest |
| both | proc | web UI upgrade state | /proc/fwupgrade_flag |
| both | proc | rldp_drv.ko is not in either image | /proc/rldp_drv/rldp_enable |
| both | proc | libmib writes 1: CPU-path bridge acceleration for br0; management traffic only (verify) | /proc/fastbridge |
| both | proc | router NAT fast path | /proc/FastPath |
| both | proc | EPON only | /proc/epon_mpcp/mac_allow_register_flag |
| both | proc | driver action | /proc/realtek/netdev_reset |
| both | proc | VoIP | /proc/capabilities/voip/channel_num |
| both | proc | router WAN smux | /proc/rtk_smux/wan_mode |
| both | proc | router internet LED | /proc/IntnetLED |
| both | proc | not used (JFFS2) | /proc/yaffs |
| 2iy3 | proc | router internet state | /proc/internet_flag |
| 2iy3 | proc | Wi-Fi | /proc/wlan_onoff, /proc/rg/wifi_ingress_rate_limit |
| 2iy3 | proc | router ALGs | /proc/algonoff_ftp\|h323\|sip\|pptp |
| 2iy3 | proc | IGMP proxy: router | /proc/br_igmpProxy |
| 2c3 | proc | br0 IGMP querier: router-side | /proc/br_igmpquery |
| 2c3 | proc | console log level: fixed by the image | /proc/sys/kernel/printk |
| 2c3 | proc | ATM: no DSL | /proc/net/atm/br2684 |
| 2iy3 | proc | TR-069 module | /proc/rtk_tr142/* |
| 2iy3 | proc | debug | /proc/dumper |
| 2iy3 | proc | fixed: odi init writes 1 (Init_rg_api) | /proc/rg/layer2LookupMissFlood2CPU |
| 2iy3 | proc | fixed: odi init writes "10000 12000" | /proc/rg/port_range_used_by_ps |
| 2iy3 | proc | fixed: odi init writes 1 | /proc/rg/proc_to_pipe |
| 2iy3 | proc | written by eponoamd only: EPON | /proc/rg/ivlMulticastSupport |
| 2iy3 | proc | loopback daemon internals (port keep); part of loop_detect if implemented | /proc/rg/keep_ps_eth |
| 2iy3 | proc | PPPoE: router | /proc/rg/gpon_pppoe_status, /proc/rg/pppoe_bc_passthrought_to_bindingWan |
| 2iy3 | proc | hybrid router mode | /proc/rg/hybrid_pptp_portmask |
| 2iy3 | proc | router WAN | /proc/rg/wan_dmac2cvid_force_disabled |
| 2iy3 | proc | not enumerable offline (no kernel image in the dump); RG tuning/debug; re-audit from `ls /proc/rg` on a stick | /proc/rg/<other ~130 entries> |
| both | proc | debug: mirror OMCI to a port; candidate for an odi debug command, not config | /proc/omci/omciMirror |
| both | proc | device mode, written by omci_app: fixed bridge | /proc/omci/devMode |
| both | proc | dual management (TR-069) | /proc/omci/dmMode |
| 2iy3 | proc | router WAN info | /proc/omci/wanInfo |
| 2iy3 | proc | router WAN data (libmib writes it) | /proc/omci/wanData |
| both | proc | fixed 0 (bridge) | /proc/sys/net/ipv4/ip_forward |
| both | proc | fixed: IPv6 off (design); router RA/forwarding knobs | /proc/sys/net/ipv6/* |
| both | proc | router sysctls (rc10) | /proc/sys/net/{core,ipv4 tcp/conntrack} |
| both | proc | fixed mdev (rcS) | /proc/sys/kernel/hotplug |
| both | uboot-env | OLT-driven commit: refused | sw_commit_later |
| both | uboot-env | boot logic; editing it can brick the stick | bootcmd |
| both | uboot-env | boot logic | boot_by_commit, boot_by_tryactive, set_act0, set_act1, b0, b1 |
| both | uboot-env | boot logic (arms the watchdog for a trial) | en_wdt |
| both | uboot-env | not in the dumps; audit `nv getenv` output from a stick (bootargs, baudrate, ethaddr, ...); nothing there is a bridge setting | <rest of the environment> |
| 2c3 | file | per-stick laser calibration (europacli init flash): must be kept and loaded as is; never a config key | /var/config/europa.data, rtl8290b.data |
| 2c3 | file | BOSA calibration backup loaded by rc32; keep the stock behaviour | /var/config/rtl-3320-backup.bin (rtkbosa -c) |
| both | boot | no copper PHY on either stick; a no-op kept out (verify nothing changes on a stick) | startup: phy-force-power-down disable on all ports |
| both | boot | odi is key-only SSH plus the console shell | startup: /var/passwd from SUPER_NAME/USER_NAME |
| 2c3 | boot | board GPIO cleared at boot; which pin and why is unknown: read startup on a 2C3 before shipping its image | startup: diag debug gpio set pin <n> databit 0 |
| both | boot | router | rc10/rc14 router sysctls |
| both | boot | odi init moves odi.toml aside instead (design); not a setting | reset_default.sh rst2dfl=1 |
| both | daemon | GPON only | pondetect: GPON/EPON detection and reboot |
| 2iy3 | daemon | remote factory-reset hook from the host side; dropped deliberately | sfpapp: in-band LOID set / flash default cs |
| 2c3 | daemon | must keep: the 2C3 laser driver and its calibration load this way; fixed, no key | rtkbosa -c (loads europa_drv.ko via insert_europa.sh) |
| 2iy3 | daemon | no calibration file on the 2IY3: does nothing | rtkbosa -c |
| both | daemon | settings store, router netlink, web UI, PPP, DHCP, DNS, telnet: replaced or router-only | configd, systemd, boa, spppd, udhcpd, dnsmasq, inetd/telnetd, login |
| both | daemon | factory reset by fibre replug: gone deliberately | Fiber Reset (replug 5-6 times) |
| both | rtdrv | internal plumbing of OMCI/RG rules; no user meaning | rtk_acl_dbgHitReason_get, rtk_acl_dbgInfo_get, rtk_acl_fieldSelect_get, rtk_acl_igrPermitState_get, rtk_acl_igrRuleEntry_get, rtk_acl_igrRuleMode_get, rtk_acl_igrState_get, rtk_acl_igrUnmatchAction_get, rtk_acl_ipRange_get, rtk_acl_packetLengthRange_get, rtk_acl_portRange_get, rtk_acl_template_get, rtk_acl_vidRange_get, rtk_classify_cfPri2Dscp_get, rtk_classify_cfSel_get, rtk_classify_cfgEntry_get, rtk_classify_defaultWanIf_get, rtk_classify_entryNumPattern1_get, rtk_classify_ipRange_get, rtk_classify_permit_sel_get, rtk_classify_portRange_get, rtk_classify_templateCfgPattern0_get, rtk_classify_trapPri_get, rtk_classify_unmatchAction_ds_get, rtk_classify_unmatchAction_get, rtk_classify_us1pRemarkPrior_get, rtk_cpu_awarePortMask_get, rtk_cpu_tagAwareByPort_get, rtk_cpu_tagAware_get, rtk_cpu_tagFormat_get, rtk_cpu_trapInsertTagByPort_get, rtk_cpu_trapInsertTag_get, rtk_qos_1pPriRemapGroup_get, rtk_qos_1pRemarkEnable_get, rtk_qos_1pRemarkGroup_get, rtk_qos_dscp2DscpRemarkGroup_get, rtk_qos_dscpPriRemapGroup_get, rtk_qos_dscpRemarkEnable_get, rtk_qos_dscpRemarkGroup_get, rtk_qos_fwd2CpuPriRemap_get, rtk_qos_portDot1pRemarkSrcSel_get, rtk_qos_portDscpRemarkSrcSel_get, rtk_qos_portPriMap_get, rtk_qos_portPriSelGroup_get, rtk_qos_portPri_get, rtk_qos_priMap_get, rtk_qos_priSelGroup_get, rtk_qos_schedulingQueue_get, rtk_qos_schedulingType_get, rtk_trap_cpuTrapHashMask_get, rtk_trap_cpuTrapHashPort_get, rtk_trap_cpuTrapHashState_get, rtk_trap_igmpCtrlPkt2CpuEnable_get, rtk_trap_ipMcastPkt2CpuEnable_get, rtk_trap_l2McastPkt2CpuEnable_get, rtk_trap_mldCtrlPkt2CpuEnable_get, rtk_trap_oamPduAction_get, rtk_trap_oamPduPri_get, rtk_trap_portIgmpMldCtrlPktAction_get, rtk_trap_portOamPduAction_get, rtk_trap_reasonTrapToCpuPriority_get, rtk_trap_rmaAction_get, rtk_trap_rmaPri_get, rtk_trap_uniTrapPriorityEnable_get, rtk_trap_uniTrapPriorityPriority_get |
| both | rtdrv | programmed by omci_app/pf_rg from the OLT provisioning; a static key would be overwritten or break the OMCI flows | rtk_acl_fieldSelect_set, rtk_acl_igrPermitState_set, rtk_acl_igrRuleEntry_add, rtk_acl_igrRuleEntry_del, rtk_acl_igrRuleEntry_delAll, rtk_acl_igrRuleMode_set, rtk_acl_igrState_set, rtk_acl_igrUnmatchAction_set, rtk_acl_init, rtk_acl_ipRange_set, rtk_acl_packetLengthRange_set, rtk_acl_portRange_set, rtk_acl_template_set, rtk_acl_vidRange_set, rtk_classify_cfPri2Dscp_set, rtk_classify_cfSel_set, rtk_classify_cfgEntry_add, rtk_classify_cfgEntry_del, rtk_classify_defaultWanIf_set, rtk_classify_entryNumPattern1_set, rtk_classify_init, rtk_classify_ipRange_set, rtk_classify_permit_sel_set, rtk_classify_portRange_set, rtk_classify_templateCfgPattern0_set, rtk_classify_trapPri_set, rtk_classify_unmatchAction_ds_set, rtk_classify_unmatchAction_set, rtk_classify_us1pRemarkPrior_set, rtk_cpu_awarePortMask_set, rtk_cpu_init, rtk_cpu_tagAwareByPort_set, rtk_cpu_tagAware_set, rtk_cpu_tagFormat_set, rtk_cpu_trapInsertTagByPort_set, rtk_cpu_trapInsertTag_set, rtk_qos_1pPriRemapGroup_set, rtk_qos_1pRemarkEnable_set, rtk_qos_1pRemarkGroup_set, rtk_qos_dscp2DscpRemarkGroup_set, rtk_qos_dscpPriRemapGroup_set, rtk_qos_dscpRemarkEnable_set, rtk_qos_dscpRemarkGroup_set, rtk_qos_fwd2CpuPriRemap_set, rtk_qos_init, rtk_qos_portDot1pRemarkSrcSel_set, rtk_qos_portDscpRemarkSrcSel_set, rtk_qos_portPriMap_set, rtk_qos_portPriSelGroup_set, rtk_qos_portPri_set, rtk_qos_priMap_set, rtk_qos_priSelGroup_set, rtk_qos_schedulingQueue_set, rtk_qos_schedulingType_set, rtk_svlan_c2s_add, rtk_svlan_c2s_del, rtk_svlan_create, rtk_svlan_deiKeepState_set, rtk_svlan_destroy, rtk_svlan_dmacVidSelForcedState_set, rtk_svlan_dmacVidSelState_set, rtk_svlan_enhancedFidEnable_set, rtk_svlan_enhancedFid_set, rtk_svlan_extPortPvid_set, rtk_svlan_fidEnable_set, rtk_svlan_fid_set, rtk_svlan_init, rtk_svlan_ipmc2s_add, rtk_svlan_ipmc2s_del, rtk_svlan_l2mc2s_add, rtk_svlan_l2mc2s_del, rtk_svlan_lookupType_set, rtk_svlan_memberPortEntry_set, rtk_svlan_memberPort_set, rtk_svlan_portSvid_set, rtk_svlan_priorityRef_set, rtk_svlan_priority_set, rtk_svlan_servicePort_set, rtk_svlan_sp2cPriority_add, rtk_svlan_sp2cUnmatchCtagging_set, rtk_svlan_sp2c_add, rtk_svlan_sp2c_del, rtk_svlan_svlanFunctionEnable_set, rtk_svlan_tpidEnable_set, rtk_svlan_tpidEntry_set, rtk_svlan_trapPri_set, rtk_svlan_unmatchAction_set, rtk_svlan_untagAction_set, rtk_trap_cpuTrapHashMask_set, rtk_trap_cpuTrapHashPort_set, rtk_trap_cpuTrapHashState_set, rtk_trap_igmpCtrlPkt2CpuEnable_set, rtk_trap_init, rtk_trap_ipMcastPkt2CpuEnable_set, rtk_trap_l2McastPkt2CpuEnable_set, rtk_trap_mldCtrlPkt2CpuEnable_set, rtk_trap_oamPduAction_set, rtk_trap_oamPduPri_set, rtk_trap_portIgmpMldCtrlPktAction_set, rtk_trap_portOamPduAction_set, rtk_trap_reasonTrapToCpuPriority_set, rtk_trap_rmaAction_set, rtk_trap_rmaPri_set, rtk_trap_uniTrapPriorityEnable_set, rtk_trap_uniTrapPriorityPriority_set, rtk_vlan_cfiKeepEnable_set, rtk_vlan_create, rtk_vlan_destroy, rtk_vlan_destroyAll, rtk_vlan_extPortProtoVlan_set, rtk_vlan_extPortPvid_set, rtk_vlan_extPort_set, rtk_vlan_extPortmaskCfg_set, rtk_vlan_extPortmaskIndex_set, rtk_vlan_fidMode_set, rtk_vlan_fid_set, rtk_vlan_init, rtk_vlan_keepType_set, rtk_vlan_leaky_set, rtk_vlan_lutSvlanHashState_set, rtk_vlan_policingEnable_set, rtk_vlan_policingMeterIdx_set, rtk_vlan_portAcceptFrameType_set, rtk_vlan_portEgrTagKeepType_set, rtk_vlan_portFid_set, rtk_vlan_portIgrFilterEnable_set, rtk_vlan_portLeaky_set, rtk_vlan_portPriority_set, rtk_vlan_portProtoVlan_set, rtk_vlan_portPvid_set, rtk_vlan_port_set, rtk_vlan_priorityEnable_set, rtk_vlan_priority_set, rtk_vlan_protoGroup_set, rtk_vlan_reservedVidAction_set, rtk_vlan_stg_set, rtk_vlan_tagModeIp4mc_set, rtk_vlan_tagModeIp6mc_set, rtk_vlan_tagMode_set, rtk_vlan_transparentEnable_set |
| both | rtdrv | 802.1X port authentication: the host/router side; a GPON ONU authenticates by serial/PLOAM/LOID | rtk_dot1x_guestVlanBehavior_get, rtk_dot1x_guestVlanBehavior_set, rtk_dot1x_guestVlan_get, rtk_dot1x_guestVlan_set, rtk_dot1x_init, rtk_dot1x_macBasedDirection_get, rtk_dot1x_macBasedDirection_set, rtk_dot1x_macBasedEnable_get, rtk_dot1x_macBasedEnable_set, rtk_dot1x_portBasedAuthStatus_get, rtk_dot1x_portBasedAuthStatus_set, rtk_dot1x_portBasedDirection_get, rtk_dot1x_portBasedDirection_set, rtk_dot1x_portBasedEnable_get, rtk_dot1x_portBasedEnable_set, rtk_dot1x_trapPri_get, rtk_dot1x_trapPri_set, rtk_dot1x_unauthPacketOper_get, rtk_dot1x_unauthPacketOper_set |
| both | rtdrv | EPON only | rtk_epon_churningKey_get, rtk_epon_churningKey_set, rtk_epon_churningStatus_get, rtk_epon_dbgInfo_get, rtk_epon_dsFecState_get, rtk_epon_dsFecState_set, rtk_epon_fecState_get, rtk_epon_fecState_set, rtk_epon_forceLaserState_get, rtk_epon_forceLaserState_set, rtk_epon_forcePRBS_get, rtk_epon_forcePRBS_set, rtk_epon_init, rtk_epon_intrMask_get, rtk_epon_intrMask_set, rtk_epon_intr_disableAll, rtk_epon_intr_get, rtk_epon_laserTime_get, rtk_epon_laserTime_set, rtk_epon_llidEntryNum_get, rtk_epon_llid_entry_get, rtk_epon_llid_entry_set, rtk_epon_losState_get, rtk_epon_mibCounter_get, rtk_epon_mibGlobal_reset, rtk_epon_mibLlidIdx_reset, rtk_epon_mpcpTimeoutVal_get, rtk_epon_mpcpTimeoutVal_set, rtk_epon_multiLlidMode_get, rtk_epon_multiLlidMode_set, rtk_epon_opticalPolarity_get, rtk_epon_opticalPolarity_set, rtk_epon_registerReq_get, rtk_epon_registerReq_set, rtk_epon_syncTime_get, rtk_epon_thresholdReport_get, rtk_epon_thresholdReport_set, rtk_epon_usFecState_get, rtk_epon_usFecState_set |
| both | rtdrv | board GPIOs (TX disable, power): driving them by hand can kill the laser; no use as config | rtk_gpio_databit_get, rtk_gpio_databit_set, rtk_gpio_init, rtk_gpio_intrStatus_clean, rtk_gpio_intrStatus_get, rtk_gpio_intr_get, rtk_gpio_intr_set, rtk_gpio_mode_get, rtk_gpio_mode_set, rtk_gpio_state_get, rtk_gpio_state_set |
| both | rtdrv | GPON MAC control: programmed by omci_app/pf_rg from the OLT provisioning; a static key would be overwritten or break the OMCI flows (PLOAM/OMCI state machine) | rtk_gpon_activate, rtk_gpon_autoBoh_set, rtk_gpon_autoDisTx_set, rtk_gpon_autoTcont_set, rtk_gpon_berTimerEnable_set, rtk_gpon_broadcastPass_set, rtk_gpon_dbruBlockSize_set, rtk_gpon_deActivate, rtk_gpon_deinitial, rtk_gpon_dsFlow_set, rtk_gpon_eqdOffset_set, rtk_gpon_extMsg_set, rtk_gpon_initial, rtk_gpon_macEntry_add, rtk_gpon_macEntry_del, rtk_gpon_macFilterMode_set, rtk_gpon_mcForceMode_set, rtk_gpon_multicastAddrCheck_set, rtk_gpon_nonMcastPass_set, rtk_gpon_parameter_set, rtk_gpon_powerLevel_set, rtk_gpon_rdi_set, rtk_gpon_rogueOnt_set, rtk_gpon_tcont_create, rtk_gpon_tcont_destroy, rtk_gpon_usFlow_set |
| both | rtdrv | test/debug; forcing the laser can disturb every ONU on the PON | rtk_gpon_debug_set, rtk_gpon_omci_tx, rtk_gpon_test_get, rtk_gpon_test_set, rtk_gpon_txForceIdle_get, rtk_gpon_txForceIdle_set, rtk_gpon_txForceLaser_get, rtk_gpon_txForceLaser_set, rtk_gpon_txForcePRBS_get, rtk_gpon_txForcePRBS_set, rtk_gpon_unit_test |
| both | rtdrv | raw I2C bus access/setup: debug, and a wrong write can corrupt the optics | rtk_i2c_addrWidth_get, rtk_i2c_addrWidth_set, rtk_i2c_clock_get, rtk_i2c_clock_set, rtk_i2c_dataWidth_get, rtk_i2c_dataWidth_set, rtk_i2c_enable_get, rtk_i2c_enable_set, rtk_i2c_init, rtk_i2c_noWait_write, rtk_i2c_read, rtk_i2c_width_get, rtk_i2c_width_set, rtk_i2c_write |
| both | rtdrv | kernel interrupt plumbing | rtk_intr_gphyStatus_clear, rtk_intr_gphyStatus_get, rtk_intr_imr_get, rtk_intr_imr_restore, rtk_intr_imr_set, rtk_intr_ims_clear, rtk_intr_ims_get, rtk_intr_init, rtk_intr_isr_counter_dump, rtk_intr_isr_get, rtk_intr_isr_set, rtk_intr_linkdownStatus_clear, rtk_intr_linkdownStatus_get, rtk_intr_linkupStatus_clear, rtk_intr_linkupStatus_get, rtk_intr_polarity_get, rtk_intr_polarity_set, rtk_intr_speedChangeStatus_clear, rtk_intr_speedChangeStatus_get |
| both | rtdrv | L2/multicast table entries and modes: programmed by omci_app/pf_rg from the OLT provisioning; a static key would be overwritten or break the OMCI flows; IGMP snooping owns the multicast groups | rtk_l2_addr_add, rtk_l2_addr_del, rtk_l2_addr_delAll, rtk_l2_camState_set, rtk_l2_extMemberConfig_set, rtk_l2_extPortEgrFilterMask_set, rtk_l2_illegalPortMoveAction_set, rtk_l2_init, rtk_l2_ip6mcReservedAddrEnable_set, rtk_l2_ipMcastAddr_add, rtk_l2_ipMcastAddr_del, rtk_l2_ipmcGroupExtMemberIdx_add, rtk_l2_ipmcGroupExtPortmask_add, rtk_l2_ipmcGroupLookupMissHash_set, rtk_l2_ipmcGroup_add, rtk_l2_ipmcGroup_del, rtk_l2_ipmcMode_set, rtk_l2_ipmcSipFilter_set, rtk_l2_ipmcVlanMode_set, rtk_l2_ipv6mcMode_set, rtk_l2_limitLearningPortMask_set, rtk_l2_lookupMissAction_set, rtk_l2_lookupMissFloodPortMask_add, rtk_l2_lookupMissFloodPortMask_del, rtk_l2_lookupMissFloodPortMask_set, rtk_l2_mcastAddr_add, rtk_l2_mcastAddr_del, rtk_l2_newMacOp_set, rtk_l2_portAgingEnable_set, rtk_l2_portIpmcAction_set, rtk_l2_srcPortEgrFilterMask_set, rtk_l2_vidUnmatchAction_set |
| both | rtdrv | an action, not config: candidate for an odi command | rtk_l2_table_clear, rtk_l2_ucastAddr_flush |
| both | rtdrv | L3/L4 routing/NAT engine: router | rtk_l34_arpTable_del, rtk_l34_arpTable_get, rtk_l34_arpTable_set, rtk_l34_arpTrfIndicator_get, rtk_l34_arpTrfIndicator_get_all, rtk_l34_arpTrfTb_get, rtk_l34_arp_add, rtk_l34_arp_del, rtk_l34_arp_get, rtk_l34_bindingAction_get, rtk_l34_bindingAction_set, rtk_l34_bindingTable_get, rtk_l34_bindingTable_set, rtk_l34_connectTrack_add, rtk_l34_connectTrack_del, rtk_l34_connectTrack_get, rtk_l34_dsliteControl_get, rtk_l34_dsliteControl_set, rtk_l34_dsliteInfTable_get, rtk_l34_dsliteInfTable_set, rtk_l34_dsliteMcTable_get, rtk_l34_dsliteMcTable_set, rtk_l34_extIntIPTable_del, rtk_l34_extIntIPTable_get, rtk_l34_extIntIPTable_set, rtk_l34_flowRouteTable_get, rtk_l34_flowRouteTable_set, rtk_l34_flowTrfIndicator_get, rtk_l34_globalCfg_get, rtk_l34_globalState_get, rtk_l34_globalState_set, rtk_l34_hsaData_get, rtk_l34_hsabMode_get, rtk_l34_hsabMode_set, rtk_l34_hsbData_get, rtk_l34_hsdState_get, rtk_l34_hsdState_set, rtk_l34_hwArpTrfWrkTbl_Clear, rtk_l34_hwArpTrfWrkTbl_get, rtk_l34_hwArpTrfWrkTbl_set, rtk_l34_hwL4TrfWrkTbl_Clear, rtk_l34_hwL4TrfWrkTbl_get, rtk_l34_hwL4TrfWrkTbl_set, rtk_l34_init, rtk_l34_ip6mcRoutingTransIdx_get, rtk_l34_ip6mcRoutingTransIdx_set, rtk_l34_ipmcTransTable_get, rtk_l34_ipmcTransTable_set, rtk_l34_ipv6NeighborTable_get, rtk_l34_ipv6NeighborTable_set, rtk_l34_ipv6RoutingTable_get, rtk_l34_ipv6RoutingTable_set, rtk_l34_l4TrfTb_get, rtk_l34_lite_init, rtk_l34_lookupMode_get, rtk_l34_lookupMode_set, rtk_l34_lookupPortMap_get, rtk_l34_lookupPortMap_set, rtk_l34_lutLookupMiss_get, rtk_l34_lutLookupMiss_set, rtk_l34_mib_get, rtk_l34_mib_reset, rtk_l34_naptInboundTable_get, rtk_l34_naptInboundTable_set, rtk_l34_naptOutboundTable_get, rtk_l34_naptOutboundTable_set, rtk_l34_naptTrfIndicator_get, rtk_l34_naptTrfIndicator_get_all, rtk_l34_neigh6_add, rtk_l34_neigh6_del, rtk_l34_neigh6_get, rtk_l34_neighTrfIndicator_get, rtk_l34_netifGateway_set, rtk_l34_netifIp6addr_add, rtk_l34_netifIp6addr_del, rtk_l34_netifIpaddr_set, rtk_l34_netifMac_set, rtk_l34_netifMtu_set, rtk_l34_netifNat_set, rtk_l34_netifPPPoE_set, rtk_l34_netifRoutingState_set, rtk_l34_netifState_set, rtk_l34_netifTable_get, rtk_l34_netifTable_set, rtk_l34_netifVlan_set, rtk_l34_netif_create, rtk_l34_netif_del, rtk_l34_netif_get, rtk_l34_netif_set, rtk_l34_nexthopTable_get, rtk_l34_nexthopTable_set, rtk_l34_portWanMap_get, rtk_l34_portWanMap_set, rtk_l34_pppTrfIndicator_get, rtk_l34_pppTrfIndicator_get_all, rtk_l34_pppoeTable_get, rtk_l34_pppoeTable_set, rtk_l34_route6_add, rtk_l34_route6_del, rtk_l34_route6_get, rtk_l34_route_add, rtk_l34_route_del, rtk_l34_route_get, rtk_l34_routingTable_del, rtk_l34_routingTable_get, rtk_l34_routingTable_set, rtk_l34_table_reset, rtk_l34_wanRoutMode_get, rtk_l34_wanRoutMode_set, rtk_l34_wanTypeTable_get, rtk_l34_wanTypeTable_set |
| both | rtdrv | RTL8290 laser driver: on the 2IY3 not loaded; on the 2C3 factory laser calibration (europa.data); a wrong value can make the ONU a rogue on the PON | rtk_ldd_apcEnableFlow_set, rtk_ldd_apcErTrim_set, rtk_ldd_apcEr_set, rtk_ldd_apcIavg_set, rtk_ldd_apdLut_set, rtk_ldd_api_test, rtk_ldd_calibration_state_set, rtk_ldd_chip_init, rtk_ldd_config_refresh, rtk_ldd_gpio_init, rtk_ldd_i2c_init, rtk_ldd_integration_mode_fixup, rtk_ldd_integration_mode_set, rtk_ldd_laserLut_set, rtk_ldd_loopMode_set, rtk_ldd_parameter_set, rtk_ldd_reset, rtk_ldd_rxEnableFlow_set, rtk_ldd_rxlosHystSel_set, rtk_ldd_rxlosRefDac_set, rtk_ldd_steering_mode_fixup, rtk_ldd_steering_mode_set, rtk_ldd_txCross_set, rtk_ldd_txEnableFlow_set, rtk_ldd_tx_bias_set, rtk_ldd_tx_mod_set |
| both | rtdrv | RTL8290 laser driver: on the 2IY3 not loaded; on the 2C3 telemetry duplicated by ponmac_transceiver_get (odi show optics) | rtk_ldd_apcErTrim_get, rtk_ldd_apcEr_get, rtk_ldd_apcIavg_get, rtk_ldd_driver_version_get, rtk_ldd_mpd0_get, rtk_ldd_parameter_get, rtk_ldd_powerOnStatus_get, rtk_ldd_rssiV0_get, rtk_ldd_rssiVoltage_get, rtk_ldd_rx_power_get, rtk_ldd_rxlosHystSel_get, rtk_ldd_rxlosRefDac_get, rtk_ldd_temperature_get, rtk_ldd_txCross_get, rtk_ldd_tx_bias_get, rtk_ldd_tx_mod_get, rtk_ldd_tx_power_get, rtk_ldd_vdd_get |
| both | rtdrv | LED pins: no LEDs on the SFP body; their wiring on these boards is unknown (may drive SFP pins) | rtk_led_blinkRate_get, rtk_led_blinkRate_set, rtk_led_config_get, rtk_led_config_set, rtk_led_init, rtk_led_modeForce_get, rtk_led_modeForce_set, rtk_led_operation_get, rtk_led_operation_set, rtk_led_parallelEnable_get, rtk_led_parallelEnable_set, rtk_led_ponAlarm_get, rtk_led_ponAlarm_set, rtk_led_ponWarning_get, rtk_led_ponWarning_set, rtk_led_pon_port_set, rtk_led_serialMode_get, rtk_led_serialMode_set |
| both | rtdrv | MDIO to external PHYs: none on these sticks | rtk_mdio_c22_read, rtk_mdio_c22_write, rtk_mdio_c45_read, rtk_mdio_c45_write, rtk_mdio_cfg_get, rtk_mdio_cfg_set, rtk_mdio_init |
| both | rtdrv | debug: port mirroring; candidate for an odi debug command, not config | rtk_mirror_init, rtk_mirror_portBased_get, rtk_mirror_portBased_set, rtk_mirror_portIso_get, rtk_mirror_portIso_set |
| both | rtdrv | 802.3ah OAM: the EPON management channel (eponoamd) | rtk_oam_init, rtk_oam_multiplexerAction_get, rtk_oam_multiplexerAction_set, rtk_oam_parserAction_get, rtk_oam_parserAction_set |
| both | rtdrv | packet buffer init | rtk_pbo_init |
| both | rtdrv | debug packet TX/RX dump | rtk_pkt_continuouslyTxCnt_get, rtk_pkt_continuouslyTxCnt_set, rtk_pkt_continuouslyTx_send, rtk_pkt_rxDumpEnable_set, rtk_pkt_rxDump_clear, rtk_pkt_rxDump_get, rtk_pkt_rxFifoDump_get, rtk_pkt_tx_send |
| both | rtdrv | LED state driven by the stack | rtk_pon_led_status_set |
| both | rtdrv | T-CONT/queue/scheduler: programmed by omci_app/pf_rg from the OLT provisioning; a static key would be overwritten or break the OMCI flows | rtk_ponmac_bwThreshold_set, rtk_ponmac_egrBandwidthCtrlRate_set, rtk_ponmac_egrScheduleIdRate_set, rtk_ponmac_flow2Queue_set, rtk_ponmac_init, rtk_ponmac_queueDrainOut_set, rtk_ponmac_queue_add, rtk_ponmac_queue_del, rtk_ponmac_schedulingType_set, rtk_ponmac_sidValid_set |
| both | rtdrv | fixed GPON | rtk_ponmac_mode_set |
| both | rtdrv | disabling the only LAN port locks management out; no use | rtk_port_adminEnable_get, rtk_port_adminEnable_set |
| both | rtdrv | no copper PHY: port 0 is a SerDes to the host, port 2 the PON MAC | rtk_port_eeeEnable_get, rtk_port_eeeEnable_set, rtk_port_gigaLiteEnable_get, rtk_port_gigaLiteEnable_set, rtk_port_greenEnable_get, rtk_port_greenEnable_set, rtk_port_phyAutoNegoAbility_get, rtk_port_phyAutoNegoAbility_set, rtk_port_phyAutoNegoEnable_get, rtk_port_phyAutoNegoEnable_set, rtk_port_phyCrossOverMode_get, rtk_port_phyCrossOverMode_set, rtk_port_phyForceModeAbility_get, rtk_port_phyForceModeAbility_set, rtk_port_phyMasterSlave_get, rtk_port_phyMasterSlave_set, rtk_port_phyPowerDown_get, rtk_port_phyPowerDown_set, rtk_port_phyReg_get, rtk_port_phyReg_set, rtk_port_phyTestMode_get, rtk_port_phyTestMode_set, rtk_port_rtctResult_get, rtk_port_rtct_start |
| both | rtdrv | chip internals, stock never sets them | rtk_port_enhancedFid_get, rtk_port_enhancedFid_set, rtk_port_init, rtk_port_specialCongestStatus_clear, rtk_port_specialCongestStatus_get, rtk_port_specialCongest_get, rtk_port_specialCongest_set |
| both | rtdrv | port isolation is RG/OMCI plumbing; stock never sets it | rtk_port_isolationCtagPktConfig_get, rtk_port_isolationCtagPktConfig_set, rtk_port_isolationEntryExt_get, rtk_port_isolationEntryExt_set, rtk_port_isolationEntry_get, rtk_port_isolationEntry_set, rtk_port_isolationExtL34_get, rtk_port_isolationExtL34_set, rtk_port_isolationExt_get, rtk_port_isolationExt_set, rtk_port_isolationIpmcLeaky_get, rtk_port_isolationIpmcLeaky_set, rtk_port_isolationL34PktConfig_get, rtk_port_isolationL34PktConfig_set, rtk_port_isolationL34_get, rtk_port_isolationL34_set, rtk_port_isolationLeaky_get, rtk_port_isolationLeaky_set, rtk_port_isolationPortLeaky_get, rtk_port_isolationPortLeaky_set, rtk_port_isolation_get, rtk_port_isolation_set |
| both | rtdrv | external RGMII port: not wired on these sticks | rtk_port_macExtMode_get, rtk_port_macExtMode_set, rtk_port_macExtRgmiiDelay_get, rtk_port_macExtRgmiiDelay_set |
| both | rtdrv | debug loopback | rtk_port_macLocalLoopbackEnable_get, rtk_port_macLocalLoopbackEnable_set, rtk_port_macRemoteLoopbackEnable_get, rtk_port_macRemoteLoopbackEnable_set |
| both | rtdrv | 1PPS/ToD output pins: not wired on an SFP stick | rtk_ppstod_baudrate_get, rtk_ppstod_baudrate_set, rtk_ppstod_delay_get, rtk_ppstod_delay_set, rtk_ppstod_frameData_get, rtk_ppstod_frameData_set, rtk_ppstod_frameLen_get, rtk_ppstod_frameLen_set, rtk_ppstod_init, rtk_ppstod_mode_get, rtk_ppstod_mode_set, rtk_ppstod_pulseWidth_get, rtk_ppstod_pulseWidth_set, rtk_ppstod_sarpGpsWeek_get, rtk_ppstod_sarpGpsWeek_set, rtk_ppstod_sarpUtcSec_get, rtk_ppstod_sarpUtcSec_set |
| both | rtdrv | queue shaping: programmed by omci_app/pf_rg from the OLT provisioning; a static key would be overwritten or break the OMCI flows | rtk_rate_egrQueueBwCtrlEnable_get, rtk_rate_egrQueueBwCtrlEnable_set, rtk_rate_egrQueueBwCtrlMeterIdx_get, rtk_rate_egrQueueBwCtrlMeterIdx_set |
| both | rtdrv | per-host (MAC) shaping: router feature | rtk_rate_hostBwCtrlMeterIdx_get, rtk_rate_hostBwCtrlMeterIdx_set, rtk_rate_hostEgrBwCtrlMeterIdx_get, rtk_rate_hostEgrBwCtrlMeterIdx_set, rtk_rate_hostEgrBwCtrlState_get, rtk_rate_hostEgrBwCtrlState_set, rtk_rate_hostIgrBwCtrlMeterIdx_get, rtk_rate_hostIgrBwCtrlMeterIdx_set, rtk_rate_hostIgrBwCtrlState_get, rtk_rate_hostIgrBwCtrlState_set, rtk_rate_hostMacAddr_get, rtk_rate_hostMacAddr_set |
| both | rtdrv | chip tuning (meter bucket, storm bypass of control frames); stock never sets it | rtk_rate_init, rtk_rate_shareMeterBucket_get, rtk_rate_shareMeterBucket_set, rtk_rate_stormBypass_get, rtk_rate_stormBypass_set |
| 2iy3 | rtdrv | RG router API (NAT, routing, PPPoE/L2TP/PPTP/DS-Lite, DHCP, ALG, firewall, URL filter, UPnP, DoS) | rtk_rg_accessWanLimitCategory_get, rtk_rg_accessWanLimitCategory_set, rtk_rg_accessWanLimit_get, rtk_rg_accessWanLimit_set, rtk_rg_aclLogCounterControl_get, rtk_rg_aclLogCounterControl_set, rtk_rg_aclLogCounter_get, rtk_rg_aclLogCounter_reset, rtk_rg_algApps_get, rtk_rg_algApps_set, rtk_rg_algServerInLanAppsIpAddr_add, rtk_rg_algServerInLanAppsIpAddr_del, rtk_rg_arpEntry_add, rtk_rg_arpEntry_del, rtk_rg_arpEntry_find, rtk_rg_cpuPortForceTrafficCtrl_get, rtk_rg_cpuPortForceTrafficCtrl_set, rtk_rg_dhcpClientInfo_set, rtk_rg_dhcpRequest_set, rtk_rg_dmzHost_get, rtk_rg_dmzHost_set, rtk_rg_dosFloodType_get, rtk_rg_dosFloodType_set, rtk_rg_dosPortMaskEnable_get, rtk_rg_dosPortMaskEnable_set, rtk_rg_dosType_get, rtk_rg_dosType_set, rtk_rg_dsliteControl_get, rtk_rg_dsliteControl_set, rtk_rg_dsliteInfo_set, rtk_rg_dsliteMcTable_get, rtk_rg_dsliteMcTable_set, rtk_rg_gatewayServicePortRegister_add, rtk_rg_gatewayServicePortRegister_del, rtk_rg_gatewayServicePortRegister_find, rtk_rg_hostPoliceControl_get, rtk_rg_hostPoliceControl_set, rtk_rg_hostPoliceLogging_del, rtk_rg_hostPoliceLogging_get, rtk_rg_interface_del, rtk_rg_l2tpClientInfoAfterDial_set, rtk_rg_l2tpClientInfoBeforeDial_set, rtk_rg_macFilter_add, rtk_rg_macFilter_del, rtk_rg_macFilter_find, rtk_rg_naptConnection_add, rtk_rg_naptConnection_del, rtk_rg_naptConnection_find, rtk_rg_naptFilterAndQos_add, rtk_rg_naptFilterAndQos_del, rtk_rg_naptFilterAndQos_find, rtk_rg_neighborEntry_add, rtk_rg_neighborEntry_del, rtk_rg_neighborEntry_find, rtk_rg_portTrigger_add, rtk_rg_portTrigger_del, rtk_rg_pppoeClientInfoAfterDial_set, rtk_rg_pppoeClientInfoBeforeDial_set, rtk_rg_pppoeDsliteInfoAfterDial_set, rtk_rg_pppoeDsliteInfoBeforeDial_set, rtk_rg_pppoeInterfaceIdleTime_get, rtk_rg_pptpClientInfoAfterDial_set, rtk_rg_pptpClientInfoBeforeDial_set, rtk_rg_redirectHttpAll_get, rtk_rg_redirectHttpAll_set, rtk_rg_redirectHttpCount_get, rtk_rg_redirectHttpCount_set, rtk_rg_redirectHttpRsp_get, rtk_rg_redirectHttpRsp_set, rtk_rg_redirectHttpURL_add, rtk_rg_redirectHttpURL_del, rtk_rg_redirectHttpWhiteList_add, rtk_rg_redirectHttpWhiteList_del, rtk_rg_staticInfo_set, rtk_rg_staticRoute_add, rtk_rg_staticRoute_del, rtk_rg_staticRoute_find, rtk_rg_upnpConnection_add, rtk_rg_upnpConnection_del, rtk_rg_upnpConnection_find, rtk_rg_urlFilterString_add, rtk_rg_urlFilterString_del, rtk_rg_urlFilterString_find, rtk_rg_virtualServer_add, rtk_rg_virtualServer_del, rtk_rg_virtualServer_find, rtk_rg_vlanBinding_add, rtk_rg_vlanBinding_del, rtk_rg_vlanBinding_find, rtk_rg_wanInterface_add |
| 2iy3 | rtdrv | stock control-packet ACLs are part of the Init_rg_api replay (Todo); router filters otherwise | rtk_rg_aclFilterAndQos_add, rtk_rg_aclFilterAndQos_del, rtk_rg_aclFilterAndQos_find |
| 2iy3 | rtdrv | programmed by omci_app/pf_rg from the OLT provisioning; a static key would be overwritten or break the OMCI flows | rtk_rg_classifyEntry_add, rtk_rg_classifyEntry_del, rtk_rg_classifyEntry_find, rtk_rg_cvlan_add, rtk_rg_cvlan_del, rtk_rg_cvlan_get, rtk_rg_gponDsBcFilterAndRemarking_Enable, rtk_rg_gponDsBcFilterAndRemarking_add, rtk_rg_gponDsBcFilterAndRemarking_del, rtk_rg_gponDsBcFilterAndRemarking_del_all, rtk_rg_gponDsBcFilterAndRemarking_find, rtk_rg_l2MultiCastFlow_add, rtk_rg_multicastFlow_add, rtk_rg_multicastFlow_del, rtk_rg_multicastFlow_find, rtk_rg_portBasedCVlanId_get, rtk_rg_portBasedCVlanId_set, rtk_rg_qosDot1pPriRemapToInternalPri_get, rtk_rg_qosDot1pPriRemapToInternalPri_set, rtk_rg_qosDot1pPriRemarkByInternalPriEgressPortEnable_get, rtk_rg_qosDot1pPriRemarkByInternalPriEgressPortEnable_set, rtk_rg_qosDot1pPriRemarkByInternalPri_get, rtk_rg_qosDot1pPriRemarkByInternalPri_set, rtk_rg_qosDscpRemapToInternalPri_get, rtk_rg_qosDscpRemapToInternalPri_set, rtk_rg_qosDscpRemarkByDscp_get, rtk_rg_qosDscpRemarkByDscp_set, rtk_rg_qosDscpRemarkByInternalPri_get, rtk_rg_qosDscpRemarkByInternalPri_set, rtk_rg_qosDscpRemarkEgressPortEnableAndSrcSelect_get, rtk_rg_qosDscpRemarkEgressPortEnableAndSrcSelect_set, rtk_rg_qosInternalPriDecisionByWeight_get, rtk_rg_qosInternalPriDecisionByWeight_set, rtk_rg_qosInternalPriMapToQueueId_get, rtk_rg_qosInternalPriMapToQueueId_set, rtk_rg_qosPortBasedPriority_get, rtk_rg_qosPortBasedPriority_set, rtk_rg_qosStrictPriorityOrWeightFairQueue_get, rtk_rg_qosStrictPriorityOrWeightFairQueue_set, rtk_rg_svlanServicePort_get, rtk_rg_svlanServicePort_set, rtk_rg_svlanTpid2_enable_get, rtk_rg_svlanTpid2_enable_set, rtk_rg_svlanTpid2_get, rtk_rg_svlanTpid2_set, rtk_rg_svlanTpid_get, rtk_rg_svlanTpid_set |
| 2iy3 | rtdrv | fixed: replay of the stock RG init params (Todo, odi probe captures them) | rtk_rg_initParam_get, rtk_rg_initParam_set |
| 2iy3 | rtdrv | RG table plumbing | rtk_rg_interfaceMibCounter_del, rtk_rg_macEntry_add, rtk_rg_macEntry_del, rtk_rg_macEntry_find, rtk_rg_portMibInfo_clear |
| 2iy3 | rtdrv | RG wrapper of a direct rtk_* call; keys use the direct call | rtk_rg_phyPortForceAbility_get, rtk_rg_phyPortForceAbility_set, rtk_rg_portEgrBandwidthCtrlRate_get, rtk_rg_portEgrBandwidthCtrlRate_set, rtk_rg_portIgrBandwidthCtrlRate_get, rtk_rg_portIgrBandwidthCtrlRate_set, rtk_rg_shareMeter_get, rtk_rg_shareMeter_set, rtk_rg_softwareSourceAddrLearningLimit_get, rtk_rg_softwareSourceAddrLearningLimit_set, rtk_rg_stormControl_add, rtk_rg_stormControl_del, rtk_rg_stormControl_find |
| 2iy3 | rtdrv | debug or RG-owned port plumbing | rtk_rg_portIsolation_get, rtk_rg_portIsolation_set, rtk_rg_portMirror_clear, rtk_rg_portMirror_get, rtk_rg_portMirror_set, rtk_rg_stpBlockingPortmask_get, rtk_rg_stpBlockingPortmask_set |
| 2iy3 | rtdrv | Wi-Fi | rtk_rg_wlanDevBasedCVlanId_get, rtk_rg_wlanDevBasedCVlanId_set, rtk_rg_wlanSoftwareSourceAddrLearningLimit_get, rtk_rg_wlanSoftwareSourceAddrLearningLimit_set |
| both | rtdrv | Realtek loop prevention trap type: chip internals | rtk_rlpp_init, rtk_rlpp_trapType_get, rtk_rlpp_trapType_set |
| both | rtdrv | DoS attack prevention for the gateway's own IP: router | rtk_sec_attackFloodThresh_get, rtk_sec_attackFloodThresh_set, rtk_sec_attackPrevent_get, rtk_sec_attackPrevent_set, rtk_sec_init, rtk_sec_portAttackPreventState_get, rtk_sec_portAttackPreventState_set |
| both | rtdrv | counter engine tuning; stock defaults | rtk_stat_hostCnt_reset, rtk_stat_hostState_set, rtk_stat_init, rtk_stat_logCtrl_set, rtk_stat_log_reset, rtk_stat_mibCntMode_set, rtk_stat_mibCntTagLen_set, rtk_stat_mibLatchTimer_set, rtk_stat_mibSyncMode_set, rtk_stat_rstCntValue_set |
| both | rtdrv | spanning tree on a single-LAN-port bridge: no use | rtk_stp_init, rtk_stp_mstpState_get, rtk_stp_mstpState_set |
| both | rtdrv | SDK port-mask helpers/init, no state of their own | rtk_switch_allExtPortMask_set, rtk_switch_allPortMask_set, rtk_switch_changeDuplex_get, rtk_switch_changeDuplex_set, rtk_switch_init, rtk_switch_logicalPort_get, rtk_switch_nextPortInMask_get, rtk_switch_phyPortId_get, rtk_switch_port2PortMask_clear, rtk_switch_port2PortMask_set, rtk_switch_portIdInMask_check, rtk_switch_portMask_Clear, rtk_switch_system_init |
| both | rtdrv | dangerous: resets the switch under omci_app | rtk_switch_chip_reset |
| both | rtdrv | "Not support" on this chip; switch.max_frame uses ByPort | rtk_switch_maxPktLenLinkSpeed_get, rtk_switch_maxPktLenLinkSpeed_set |
| both | rtdrv | set from identity.mac by RG/driver init | rtk_switch_mgmtMacAddr_get, rtk_switch_mgmtMacAddr_set |
| both | rtdrv | PTP/ToD for mobile backhaul: ToD comes from OMCI; no PTP on the SFP edge | rtk_time_curTime_get, rtk_time_curTime_latch, rtk_time_frequency_get, rtk_time_frequency_set, rtk_time_init, rtk_time_meanPathDelay_get, rtk_time_meanPathDelay_set, rtk_time_ponTodTime_get, rtk_time_ponTodTime_set, rtk_time_portPtpEnable_get, rtk_time_portPtpEnable_set, rtk_time_portPtpTxIndicator_get, rtk_time_portTransparentEnable_get, rtk_time_portTransparentEnable_set, rtk_time_ppsEnable_get, rtk_time_ppsEnable_set, rtk_time_ppsMode_get, rtk_time_ppsMode_set, rtk_time_ptpEgrMsgAction_get, rtk_time_ptpEgrMsgAction_set, rtk_time_ptpIgrMsgAction_get, rtk_time_ptpIgrMsgAction_set, rtk_time_refTime_get, rtk_time_refTime_set, rtk_time_rxTime_get, rtk_time_rxTime_set, rtk_time_todEnable_get, rtk_time_todEnable_set |
| both | rtdrv | link aggregation needs two LAN ports; the stick has one | rtk_trunk_distributionAlgorithm_get, rtk_trunk_distributionAlgorithm_set, rtk_trunk_hashMappingTable_get, rtk_trunk_hashMappingTable_set, rtk_trunk_init, rtk_trunk_mode_get, rtk_trunk_mode_set, rtk_trunk_portQueueEmpty_get, rtk_trunk_port_get, rtk_trunk_port_set, rtk_trunk_trafficPause_get, rtk_trunk_trafficPause_set, rtk_trunk_trafficSeparate_get, rtk_trunk_trafficSeparate_set |
| both | rtdrv | programmed by omci_app/pf_rg from the OLT provisioning; a static key would be overwritten or break the OMCI flows; enabling VLAN filtering with PVID 0 is a lockout trap | rtk_vlan_vlanFunctionEnable_set |
<!-- coverage:end -->
