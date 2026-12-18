# Custom firmware for the 2IY3 (design)

A replacement userland for the DFP-34X-2IY3: the stock kernel and the Realtek
pieces the PON needs, and nothing else. One TOML file holds the whole
configuration, a small CLI (`odi`) edits and applies it, SSH is key-only, and
there is no web UI, telnet, DHCP server, PPP or router code. The stick is
always a bridge.

This page is the design. It describes how the stock firmware boots and reaches
the hardware, what the new image keeps, the new boot sequence, the config model
and CLI, and the assumptions that still need a live stick
([Verify on a stick](#verify-on-a-stick), [Testing on a stick](#testing-on-a-stick)).
The owner's decisions are collected in [Decisions](#decisions). Everything here was read from the
stock `V1.1.4-250620` rootfs (strings, ELF headers, MIPS disassembly) and from
read-only output of a running stick.

## Summary

| | Stock | New |
|---|---|---|
| Rootfs image (LZMA squashfs) | 2,538,400 bytes, 33 KB free | 1,449,984 bytes, 1.12 MB free ([sizes](#image-size)) |
| Resident processes | configd, omci_app, pondetect, sfpapp, systemd, spppd, boa, udhcpd, dnsmasq, inetd, login | omci_app, dropbear, `odi` daemon, init, console shell |
| Settings | `lastgood.xml` + `lastgood_hs.xml`, read through configd | `/var/config/odi.toml` |
| Hardware access from tools | `diag` (1.9 MB) + `librtk.so` (1 MB) per call | direct `getsockopt`/`setsockopt` and `/proc` from a static `odi` |

The CLI is C, one static binary built with the repo's MIPS-I musl toolchain
([ssh-firmware.md](ssh-firmware.md#why-a-custom-toolchain)). With about 1 MB of
free RAM and a kernel that has no `rdhwr` emulation, a Go or Python runtime is
out of the question; nothing found argues against C.

## How the stock firmware boots

BusyBox `init` runs `/etc/init.d/rcS`, which runs `rc0`…`rc63` in order. Its
default `PATH` is `/sbin:/usr/sbin:/bin:/usr/bin:/etc/scripts`, which is how
every program finds the `flash` script. Then `inittab` respawns `login` on
`ttyS0`, `inetd` (telnet) and `/bin/systemd`.

1. **rc2**: mount `proc`, `ramfs` on `/var`, `sysfs`, `tmpfs` on `/dev`;
   `mdev -s`; create `/var/{tmp,log,run,lock,ppp,config,udhcpd,udhcpc,mnt,ct}`;
   `mnt_cfgfs.sh` mounts the `config` MTD (JFFS2) on `/var/config` and
   **erases and reformats it if the mount fails**; `lo` up; `nas0` up.
2. **rc3**:
   - `reset_default.sh`: if `rst2dfl=1` is on the kernel command line, delete
     `lastgood.xml`.
   - `configd &`: owns the settings in SysV shared memory and a message queue.
     `libmib` (`mib_get`/`mib_set`) and `xmlconfig` talk to it; nothing in
     `libmib` works without it.
   - `config_xmlconfig.sh -b`: waits for configd, loads program defaults, then
     `lastgood_hs.xml` (hardware settings: identity, MAC, `MAC_KEY`,
     `LAN_SDS_MODE`) and `lastgood.xml` (everything else), falling back to the
     `_bak` copies, the factory `lastgood_mp_hs2.xml` and `config_default*.xml`.
   - `chk_swver.sh`: if U-Boot's `sw_version0` and `sw_version1` are both `0`,
     set them to `/etc/version`.
   - `checkomci` → `libmib` `checkOMCImib()`: translates `OMCI_OLT_MODE` into
     `OMCI_SW_VER1/2` (mode 0: the U-Boot `sw_version0/1`; modes 1–3: a table,
     mode 1 = `V1R007C00S001`) and commits.
   - `initRGapi` → `libmib` `Init_rg_api()`: `rtk_rg_initParam_set` (RG = the
     Realtek "Rome Gateway" forwarding engine built into this kernel),
     `echo 1 > /proc/rg/layer2LookupMissFlood2CPU`, `"10000 12000"` into
     `/proc/rg/port_range_used_by_ps`, `echo 1 > /proc/rg/proc_to_pipe`, storm
     control (below), control-packet ACLs.
   - `rtkbosa.sh`: `rtkbosa -c /var/config/rtkbosa_*k.bin`. None of those files
     exist on the 2IY3, so this does nothing (the optics are calibrated
     elsewhere, see [Verify](#verify-on-a-stick)).
   - `insdrv.sh`: `insmod omcidrv.ko`; `/proc/rg` exists, so `pf_rg.ko` and
     `gpon_pppoe_adv.ko` (not in the image: the insmod fails); with
     `DUAL_MGMT_MODE=1` also `rtk_tr142.ko` (TR-069 over OMCI).
   - `runsdk.sh`: `runomci.sh` (below), `pondetect 1 <sn> <0|1> &`, and
     `insmod rldp_drv.ko`, which is not in the image either.
   - `runlansds.sh`: `LAN_SDS_MODE` into `/proc/lan_sds/lan_sds_cfg`,
     `echo 1 > /proc/lan_sds/sfp_app`, `sfpapp &`.
3. **runomci.sh**: copies `/etc/omci_custom_opt.conf` and `/etc/omci_mib.cfg`
   to `/var/config` (every boot, unless the copy carries `DEBUG_MODE=1`), then
   starts `omci_app` with everything on its command line:

   ```
   omci_app -s <GPON_SN> -f <log format> <mask> -m <dual mgmt> -d <debug level>
            -t bridge|router|hybrid [-p <ploam>] [-l <loid>] [-w <loid pw>]
            -cb <OMCI_CUSTOM_BDP> -cr <RDP> -cmc <MCAST> -cme <ME>
            -iot_vt <0|1> -iot_vm <mode> -iot_vid <vid> -iot_pri <pri>
            [-slot_veip <n>] -voice_vendor 0 -pon_mac_filter_mc <0|1>
   ```

4. **rc10, rc14**: router sysctls (`ip_forward=1`, IPv6 forwarding, conntrack
   timeouts).
5. **rc32** `startup &` (a thin wrapper over `libmib`): IGMP/MLD snooping,
   DHCP server, then the LAN bridge: `brctl addbr br0`, MAC from
   `ELAN_MAC_ADDR`, `stp off`, `setfd`,
   `setageing`, `brctl addif br0 eth0.2`,
   `echo 0 eth0.2 > /proc/rtl8686gmac/dev_port_mapping`; `Init_rg_api` again;
   `Init_RG_ELan` (`rtk_rg_lanInterface_add` with the LAN IP, mask, MAC, MTU
   1500 and port mask); `ifconfig br0 <ip> netmask <mask> mtu <mtu>`; writes
   `/var/passwd` from `SUPER_NAME`/`USER_NAME`; `startDaemon`, `startPON`
   (PON LED spec: `rtk_pon_led_SpecType_set` with `PON_LED_SPEC`), the
   laser pins, `Init_RG_ELan(1, 1)` (the LAN interface again, CPU port
   untagged), routes, `startWan`, `startRest`; `diag port set
   phy-force-power-down port all state disable`; the WAN-entry RG ACLs
   ([RG init](#rg-init-and-the-lan-interface)); `0` into `/proc/power_flag`;
   `diag l2-table set lookup-miss port 0|2 ip-mcast action flood-in-vlan`;
   `boa`.
6. **rc34**: `echo 1 > /proc/watchdog/watchdog_flag`. The watchdog is kicked by
   a kernel thread (`watchdog` in `ps`); no userland process feeds it.

Ports on the switch: 0 = LAN (the SFP host side), 2 = PON, 3 = CPU. The CPU
sees port 0 as `eth0.2` once it's mapped through `dev_port_mapping`.

What runs afterwards and what each one is for:

| Process | Does | Bridge needs it? |
|---|---|---|
| `omci_app` | OMCI stack; builds the data path from the OLT's provisioning | yes |
| `configd` | settings store for everything linked to `libmib` | no, see [mib store](#the-vendor-mib-store-bypassed) |
| `pondetect` | every 2 s reads the PON link state; resets the SerDes CDR while there is signal without sync; with detection on, rewrites `PON_MODE` and reboots on a GPON/EPON mismatch | the CDR reset only; `odi` takes it over |
| `sfpapp` | registers a packet-redirect hook so the host side can set the LOID or run `flash default cs` in-band; spawns `omcicli get loidauth \| sed`, which was seen hung on a live stick | no, and it's a remote factory-reset hook |
| `systemd` | Realtek netlink listener: WAN IP changes, OMCI "configuration complete" events, PPPoE offload into RG | no (router mode) |
| `boa`, `udhcpd`, `dnsmasq`, `spppd`, `inetd`/`telnetd` | web UI, DHCP, DNS, PPP, telnet | no |
| kernel threads `watchdog`, `sfp_main`, `led_swBlink`, `RG_CB_WQ` | watchdog kick, SFP DDM emulation, LEDs, RG callbacks | kept, kernel |

## How the userland reaches the hardware

There is no `/dev` node for the switch SDK (only `/dev/omcidrv` and
`/dev/rtk_tr142`). Every `rtk_*` call in `librtk.so` is the same stub: open a
raw socket, pass a fixed-size struct through `getsockopt` or `setsockopt` on
level `IPPROTO_IP`, close the socket. The kernel side is a netfilter sockopt
handler (the Realtek "RTDRV" interface). Example, `rtk_vlan_portPvid_set(port,
pvid)`:

```
socket(AF_INET, SOCK_RAW, IPPROTO_RAW)        ; 2, 3, 255
setsockopt(fd, 0, 12438, &buf, 132)            ; buf+0x34 = port, buf+0x44 = pvid
close(fd)
```

So `odi` can make the same calls with a few lines of C and no Realtek library:
no 1 MB shared library mapped, no fork, no exec. Get and set use separate
option-number spaces (the same number can mean different calls). All 1,182
wrappers were extracted (601 get, 581 set); the ones the design needs:

| Call | Dir | Opt | Len | Layout (byte offsets) |
|---|---|---|---|---|
| `rtk_gpon_ponStatus_get(&state)` | get | 12519 | 4 | the int itself; O1..O7 |
| `rtk_gpon_alarmStatus_get(type, &st)` | get | 12520 | 8 | type @0, status @4 |
| `rtk_gpon_serialNumber_get(&sn)` | get | 12517 | 8 | 4 vendor characters @0, 4 serial bytes @4 |
| `rtk_gpon_flowCounter_get(flow, type, &c)` | get | 12549 | 24 | flow @0 |
| `rtk_ponmac_mode_get(&mode)` | get | 11322 | 100 | mode @0x40 |
| `rtk_ponmac_linkState_get(mode, &sd, &sync)` | get | 11323 | 100 | mode @0x40 (from `rtk_ponmac_mode_get`, as `pondetect` does), sd @0x44, sync @0x48 |
| `rtk_ponmac_serdesCdr_reset()` | set | 11325 | 100 | none |
| `rtk_ponmac_transceiver_get(type, &data)` | get | 11321 | 100 | type @0x24, 24 raw bytes @0x28 |
| `rtk_stat_port_get(port, idx, &u64)` | get | 11822 | 376 | port @0, counter index @0x20, value @0x10 (big-endian u64) |
| `rtk_stat_port_reset(port)` | set | 11821 | 376 | port @0 |
| `rtk_switch_deviceInfo_get(&info)` | get | 12119 | 656 | shared meter count @0xb4 (stock uses the last meter, count − 1) |
| `rtk_rate_shareMeter_get/set(idx, rate, ifg)` | get, set | 12729 | 64 | rate @4, ifg @8, idx @0x1c |
| `rtk_rate_shareMeterMode_get/set(idx, mode)` | get, set | 12732 | 64 | idx @0x1c, mode @0x34 (0 = bit, 1 = packet) |
| `rtk_rate_stormControlEnable_get/set(&en)` | get, set | 12727 | 64 | one byte per storm type @0x20..0x26, the global enable; stock read-modify-writes bytes 0, 1 and 3 |
| `rtk_rate_stormControlPortEnable_get/set(port, type, en)` | get, set | 12726 | 64 | port @0, enable @0xc, type @0x18 |
| `rtk_rate_stormControlMeterIdx_get/set(port, type, idx)` | get, set | 12725 | 64 | port @0, type @0x18, idx @0x1c |
| `rtk_rate_portIgrBandwidthCtrlRate_set(port, rate)` | set | 12718 | 64 | port @0, rate @4 |
| `rtk_rate_portEgrBandwidthCtrlRate_set(port, rate)` | set | 12720 | 64 | port @0, rate @4 |
| `rtk_vlan_portPvid_get(port, &pvid)` | get | 12434 | 132 | port @0x34, pvid @0x44 |
| `rtk_vlan_portPvid_set(port, pvid)` | set | 12438 | 132 | port @0x34, pvid @0x44 |
| `rtk_l2_portLookupMissAction_set(port, type, action)` | set | 10832 | 516 | port @0x34, type @0x3c, action @0x40 |
| `rtk_l2_aging_get/set(time)` | get 10830, set 10829 | — | 516 | time @0x38, in 0.1 s on both sticks (the 2C3's `pf_rtk.ko` passes OMCI's seconds times 10; the 2IY3's `pf_rg.ko` turns it into seconds per age step as `aging / 70`) |
| `rtk_l2_portLimitLearningCnt_get/set(port, count)` | get 10828, set 10827 | — | 516 | port @0x34, count @0x2c; the chip maximum means no limit |
| `rtk_l2_portLimitLearningCntAction_get/set(port, action)` | get 10829, set 10828 | — | 516 | port @0x34, action @0x30 (0 forward, 1 drop, 2 trap, 3 copy) |
| `rtk_l2_flushLinkDownPortAddrEnable_get/set(en)` | get 10819, set 10820 | — | 516 | enable @0 |
| `rtk_l2_addr_add(&ucast)` | set | 10837 | 516 | the 52-byte `rtk_l2_ucastAddr_t` @0x140: vid @0, MAC @4, fid @0xc, efid @0x10, port @0x14, flags @0x1c (0x4 static, 0x40 by VLAN), index @0x2c; the [management pins](#management-pins); unverified |
| `rtk_acl_igrRuleEntry_get(&entry)` | get | 10221 | 500 | the entry @0x30: index (u16) @0, template (u16) @0x48, port mask @0x84, forward enable @0x98, action @0xd0 (0 copy, 3 trap), its port mask @0xd4, valid @0xfc; unverified |
| `rtk_acl_igrRuleEntry_add(&entry)` | set 10222 per field, then 10223 | — | 500 | the entry as the get; the field @0x130: type @0 (1 DMAC: the MAC @4, mask @10; 9 ethertype: value @4, mask @8). `odi` makes no raw ACL adds: on the 2IY3 the add answers RT_ERR_FAILED, which shows as EPERM, while RG runs (a stick, 2026-12-18). No stock 2IY3 program but `diag` adds one; `pf_rg.ko`, `libmib` and `omci_app` use RG ACLs, and the one module that adds raw rules (`bdp_00000010.ko`) first puts its field in template 1 (`rtk_acl_template_set`). The kernel, which holds the check, is not in the dumps |
| `rtk_acl_igrRuleEntry_del(idx)` | set | 10224 | 500 | index @0x158; no encoder, unverified |
| `rtk_acl_igrState_get(port, &state)` | get | 10223 | 500 | port @0x15c, state @0x164; unverified |
| `rtk_vlan_portAcceptFrameType_get(port, &type)` | get | 12428 | 132 | port @0x34, type @0x38 (0 all); unverified |
| `rtk_vlan_portIgrFilterEnable_get(port, &en)` | get | 12430 | 132 | port @0x34, enable @0x2c; unverified |
| `rtk_vlan_port_set(vid, &member, &untag)` | set | 12425 | 132 | vid @0, member @0x18, untag @0x1c (the get reads them @0x10, @0x14); no encoder yet, unverified |
| `rtk_vlan_vlanFunctionEnable_set(en)` | set | 12433 | 132 | enable @0x2c; no encoder yet, unverified |
| `rtk_switch_maxPktLenByPort_get/set(port, len)` | get, set | 12127 | 656 | port @0x240, len @0x24c |
| `rtk_switch_maxPktLenLinkSpeed_set(speed, len)` | set | 12124 | 656 | @0x248, @0x24c; `diag` says "Not support" on this chip, so `odi` uses `ByPort` |
| `rtk_pon_led_SpecType_set(type)` | set | 13719 | 12 | type @0 |
| `rtk_rg_initParam_get/set` | get | 13218 / 13219 | 156 | [RG init](#rg-init-and-the-lan-interface) |
| `rtk_rg_lanInterface_add(&conf, &idx)` | get | 13220 | 76 | the 72-byte `conf`, then the index in and out @0x48 ([RG init](#rg-init-and-the-lan-interface)) |
| `rtk_rg_intfInfo_find(&info, &idx)` | get | 13235 | 396 | index in and out @0x188; a LAN interface's `conf` @0x24 |
| `rtk_rg_interface_del(idx)` | set | 13219 | 4 | the index @0 ([RG init](#rg-init-and-the-lan-interface)) |
| `rtk_rg_aclFilterAndQos_del(idx)` | set | 13227 | 4 | the index @0 (2IY3 `librtk` ca8f8); the debug image's [management ladder](first-flash.md#the-management-ladder) undoes its own rule with it; unverified |
| `rtk_rg_gatewayServicePortRegister_add(&svc, &idx)` | get | 13308 | 16 | valid @0, port (u16) @4, type @8, index out @0xc |
| `rtk_port_adminEnable_get(port, &en)` | get | 11442 | 260 | port @0, enable @0x18 |
| `rtk_port_adminEnable_set(port, en)` | set | 11439 | 260 | port @0, enable @0x18; the [host link drop](#host-link-drop), the host search's port flap |
| `rtk_port_link_get(port, &up)` | get | 11419 | 260 | port @0, link @4 |
| `rtusr_reg_address_get(addr, &v)` | get | 12822 | 8 | address @0 (with the `0xbb000000` base), value @4 |
| `rtusr_reg_address_set(addr, v)` | set | 12819 | 8 | address @0, value @4 |

Enumerations read from `diag`'s parser:

- Storm-control type: 0 unknown unicast, 1 unknown multicast, 2 multicast,
  3 broadcast, 4 DHCP, 5 ARP, 6 IGMP/MLD.
- Transceiver data type: 0 vendor name, 1 part number, 2 temperature,
  3 voltage, 4 bias current, 5 TX power, 6 RX power. Vendor and part are
  the optics' own (`DFP-34X-2C2` on a 2IY3), not what the host reads:
  `odi show optics` has them as `optics-vendor` and `optics-part`. The 24 bytes are raw
  SFF-8472 words (`_get_data_by_type` turns the first two bytes into °C, V, mA,
  dBm). The vendor code returns a **made-up temperature** built with `rand()`
  rather than the module's reading; `odi` decodes the SFF-8472 word as it is,
  so its temperature can differ from `diag`'s. Compare voltage, bias and power
  instead.
- Port counter index 0–68: `ifInOctets`, `ifInUcastPkts`, `ifInMulticastPkts`,
  `ifInBroadcastPkts`, `ifInDiscards`, `ifOutOctets`, `ifOutDiscards`,
  `ifOutUcastPkts`, `ifOutMulticastPkts`, `ifOutBroadcastPkts`,
  `dot1dPortDelayExceedDiscards`, `dot1dTpPortInDiscards`, … in the order of
  `diag`'s `diagStr_mibName` table. The chip keeps 46 of them: librtk's
  `dal_rtl9602c_stat_port_get` answers `RT_ERR_FAILED` for indices 4, 10,
  12, 15–17, 23, 27–31, 36–42, 54–56 and 58 (no `ifInDiscards`, FCS,
  too-long, undersize or oversize counters). `odi show counters` lists only
  the rest; its short list shows `dot1dTpPortInDiscards`,
  `etherStatsCRCAlignErrors` and `etherStatsRx{Undersize,Oversize}Pkts` for
  those.

The offsets come from tracing which stack slots each wrapper fills before the
call and reads after it. They're the same for every caller, but they are only
proven when a call returns the value `diag` shows for the same thing
([Testing on a stick](#testing-on-a-stick)). Until then every call is marked
`verified = 0` in `fw/odi/src/rtdrv.c`, and `odi show` prints `[unverified]`
after each value it read through RTDRV.

Cheap `/proc` interfaces already exposing state (one `open`/`read` each):

| Path | Use |
|---|---|
| `/proc/lan_sds/lan_sds_cfg` | host SerDes mode (read and write) |
| `/proc/lan_sds/eeprom`, `dump_eeprom` | the SFP EEPROM/DDM the stick presents to the host; `odi show optics` reads `vendor` and `part` (A0 bytes 20–35, 40–55) from `eeprom`, raw or as a hex dump; the format is not in the dumps |
| `/proc/rg/*` (~150 entries) | RG knobs, including broadcast, unknown-DA, unlearned-SA, ARP-request and IPv4-multicast rate limits with port masks |
| `/proc/omci/*` | OMCI driver state (`wanInfo`, `devMode`, `l2`, `veip` …); several print to the kernel log instead of `read()` |
| `/proc/watchdog/{watchdog_flag,kick_wdg_time,wdg_timeout}` | watchdog |
| `/proc/rtl8686gmac/dev_port_mapping` | port → netdev mapping |
| `/proc/fiber_mode`, `/proc/power_flag`, `/proc/internet_flag` | misc flags written at boot |

### Why `diag` is so expensive

Each `diag` call maps 1.7 MB of its own code plus 0.9 MB of `librtk.so`, and
dirties up to 380 KB of writable segments (mostly `librtk.so`'s relocated GOT
and data). Code pages come from a squashfs whose blocks are 256 KiB of LZMA:
each first touch decompresses a whole block. On a stick with about 1 MB free,
2.6 MB of code pushes out the page cache that `omci_app` and the C library live
in, and everything stalls while it's read back. A burst of `diag` calls is
enough to delay OMCI past the OLT's timeouts.

`odi` makes the same calls directly: a static MIPS-I binary of 295,600 bytes
(stripped), no shared libraries, one syscall per value.

## What is kept

| Kept | Size | Why |
|---|---|---|
| `bin/omci_app` | 134,808 | the OMCI stack; no replacement |
| `lib/librtk.so` | 994,548 | `omci_app` links it |
| `lib/libomci_{gos,fal,mib,api}.so`, `libpr.so` | 278,531 | `omci_app`, `omcicli` |
| `lib/omci/*.so` (83 ME plugins) | 1,896,327 | `libomci_mib` loads every `.so` in `/lib/omci/`; the OLT expects the full MIB |
| `lib/features/internal/*.so`, `lib/modules/features/*.ko` | 314,167 | `libomci_fal` loads them from `omci_custom_opt.conf` (`bdp_00000080`, `me_00100000` …) |
| `lib/modules/omcidrv.ko`, `pf_rg.ko` | 269,130 | OMCI kernel side and its RG platform |
| uClibc 0.9.30.3 (`ld`, `libc`, `libpthread`, `libdl`, `libm`, `librt`), `libgcc_s` | 413,943 | for the kept vendor binaries |
| `bin/omcicli` | 20,936 | debugging only, never used by `odi` for routine work |
| `bin/nv` | 15,572 | U-Boot environment (banks); wrapped, see [OMCI hazards](#omci-hazards) |
| `etc/omci_mib.cfg`, `etc/omci_custom_opt.conf`, `etc/version`, `etc/buildtime` | ~8 KB | `omci_app` reads them |
| new: `lib/odi/mib_ExtVlanTagOperCfgData.so` | 26,221 | the stock ME 171 plugin with 8 bytes patched, for `vlan.mode = "pvid"` ([The LAN port's VLAN](#the-lan-ports-vlan)) |
| new: `bin/odi` | 363,076 | CLI, init helper, daemon, `flash` and `nv` shims |
| new: `bin/dropbearmulti` | 342,720 | key-only SSH, ed25519 only ([ssh-firmware.md](ssh-firmware.md)) |
| new: `bin/busybox` + applet links | 825,788 | static, from source (`fw/busybox/config`): shell, `mount`, `mdev`, `insmod`, `ifconfig`, `brctl`, `flash_eraseall` …; replaces the stock `busybox`, `brctl` and `flash_eraseall` |

## What is dropped

Everything else, about 7.5 MB uncompressed. The largest items:

| Dropped | Size | Note |
|---|---|---|
| `bin/diag` | 1,933,684 | replaced by direct calls; not shipped, not even for debugging ([Decisions](#decisions)) |
| `bin/boa`, `home/httpd` | 1,050,834 | web UI |
| `bin/eponoamd`, `oamcli`, `lib/modules/epon*` | ~430 KB | EPON |
| `bin/dhcpd`, `dhclient`, `udhcpd`, `udhcpc`, `dnsmasq`, `radvd`, `routed`, `spppd`, `ip`, `iptables`, `ip6tables`, `ebtables`, `igmpproxy` … | ~1.9 MB | router functions |
| `lib/libmib.so`, `bin/configd`, `xmlconfig`, `mib`, `startup`, `systemd`, `checkomci`, `initRGapi`, `loadconfig`, `saveconfig` … | ~1 MB | the vendor settings stack |
| `bin/europacli`, `rtkbosa`, `lib/modules/europa_drv.ko` | 561,051 | BOSA tools for a laser driver this stick doesn't load |
| `lib/libcommon`, `libomapi`, `libres`, `libdst`, `libmultilang_*`, `libcrypt`, `libmd5` … | ~950 KB | only used by dropped binaries |
| `bin/pondetect`, `sfpapp`, `led`, `ledtest`, `inetd`, `telnetd`, `login`, `ShowStatus`, `show` … | ~140 KB | replaced or not needed |
| `lib/modules/rtk_tr142.ko`, `lib/features/libtr142.so` | ~50 KB | TR-069 over OMCI (`DUAL_MGMT_MODE`) |

### Image size

Measured by repacking trial trees (mksquashfs 4.7.5, LZMA, `-all-root`); the
stock image repacks to 2,539,520 bytes against the original 2,538,400, so the
method is within 0.1 %. The trial tree is the keep set plus 520 KB of MIPS code
standing in for `dropbearmulti` and `odi`.

| Tree | Block 256 KiB | 128 KiB | 64 KiB |
|---|---|---|---|
| Stock | 2,539,520 | 2,646,016 | 2,805,760 |
| Keep set | **1,052,672** | 1,101,824 | 1,191,936 |
| Keep set + `diag` (not shipped) | 1,257,472 | | |

Partition: 2,572,288 bytes. The trial tree left about 1.5 MB free at 256 KiB
blocks.

The image `fw/build-image.sh` builds from a stock `r1` dump (128 KiB blocks)
measures **1,449,984 bytes, 1,122,304 free** (44 % of the partition). Each
part packed on its own:

| Part | Bytes |
|---|---|
| Vendor keep set (libraries, OMCI, modules, `/etc` files) | 835,584 |
| `busybox` (825,788 uncompressed) | 327,680 |
| `dropbearmulti` (342,720; 403,164 and 163,840 with RSA and DH group14) | 143,360 |
| `odi` (363,076) | 143,360 |
| `fw/image/root` + keys | 4,096 |

The free space is smaller than the trial tree's because the static BusyBox
is larger than the stock one it replaces. The build is reproducible: the same
dump, keys and commit give the same image and padded MD5.

**128 KiB blocks (decided).** Squashfs 4.0 as in mainline 2.6.30 allocates one data
block and three fragment blocks of cache at mount time and keeps them for the
life of the mount, so its fixed cost is four blocks: 1 MiB at the stock
256 KiB, 512 KiB at 128 KiB, and 4 MiB with the 1 MiB blocks that
[tools/build-rootfs.sh](../tools/build-rootfs.sh) and the SSH firmware
currently use. Smaller blocks also mean less to decompress per page fault. The
128 KiB image still leaves 1.12 MB free. Realtek's LZMA squashfs may differ
from mainline here; the live SSH-image stick shows 8 MB of unreclaimable slab,
and comparing it with the stock bank settles it
([Verify](#verify-on-a-stick)).

### RAM

Writable mappings (binary + its libraries), the most each process can dirty
before heap and stack:

| Stock process | Writable | New |
|---|---|---|
| `omci_app` | 1,300 KB (mostly untouched `.bss`) | same |
| `boa` | 340 KB | — |
| `spppd` | 247 KB | — |
| `configd` | 218 KB + its SysV shm | — |
| `udhcpd`, `dnsmasq` | 179 KB each | — |
| `systemd` | 173 KB | — |
| `sfpapp`, `pondetect` | 164 KB each | — |
| `inetd` | 21 KB | — |
| `odi daemon` (static musl, measured on the host build: see [odi daemon](#odi-daemon)) | | about 130 KB anonymous with the SNMP agent, plus the 16 KB log ring; 296 KB binary shared with page cache |
| `dropbear` (static musl) | | tens of KB |

Every process linked to `librtk.so` carries its 115 KB writable segment,
because the loader fills its 2,700-entry GOT and applies 2,500 data
relocations across it. The dropped daemons account for about 1.7 MB of writable mappings plus their heaps, stacks
and configd's shared memory, against 1 MB free today. The real figure is
`VmRSS`/`VmData` per process on a live stick ([Verify](#verify-on-a-stick)).

## The vendor mib store: bypassed

`configd` + `libmib` is the only way into `lastgood*.xml`, and every `libmib`
user needs `configd` resident (`startup` exits with "configd not started"). The
new firmware keeps none of them, because the kept binaries don't need it:

- `omci_app`, `omcicli`, `librtk.so`, the OMCI plugins and kernel modules don't
  link `libmib`.
- `omci_app` gets identity, PLOAM, LOID, device type and VLAN on its command
  line.
- It reads the rest by running `flash get <KEY>` (found via init's `PATH`):
  `MAC_KEY`, `ELAN_MAC_ADDR`, `PORT_REMAPPING`, `OMCI_WAN_QOS_QUEUE_NUM`,
  `OMCI_FAKE_OK`, and at every MIB reset `HW_HWVER`, `PON_VENDOR_ID`,
  `OMCI_TM_OPT`, `OMCC_VER`, `GPON_ONU_MODEL`, `OMCI_VENDOR_PRODUCT_CODE`,
  `OMCI_SW_VER1`, `OMCI_SW_VER2`. The `mib_hsq_default.so` plugin also reads
  `GPON_SN`, `HW_SERIAL_NO` and `HW_CWMP_MANUFACTURER`, and can run
  `flash set` and `flash default cs|hs`. `omci_app` runs `flash set <KEY> <n>`.

So `/etc/scripts/flash` (and `/bin/flash`, since `omci_app` finds it through
`PATH`) becomes a link to `odi`. It answers `get` from the applied config in
the exact `KEY=value` form the vendor script prints, answers a key it has no
value for with the vendor's failure line (`[ERR] entry(KEY) get failed`, exit
0, no `=`: `omci_app` takes the text after the first `=` up to the newline,
so no `=` reads as a failure), keeps `set` in RAM (`/var/run/odi/flash-set`,
logged to the kernel log; later `get`s return it until reboot), and refuses
`default`. Nothing writes to flash behind `odi`'s back, and nothing stays
resident for it.

| `flash get` key | Answer | Source |
|---|---|---|
| `GPON_SN` | `identity.gpon_sn` | fails while unset |
| `PON_VENDOR_ID` | `identity.vendor_id`, else the serial's first 4 characters | configd: `RTKG` |
| `HW_SERIAL_NO` | `identity.hw_serial` | |
| `GPON_ONU_MODEL` | `identity.onu_model` (default `IGD`) | configd default |
| `HW_HWVER` | `identity.hw_version` (default `RTL960x`) | configd default |
| `OMCI_VENDOR_PRODUCT_CODE` | `identity.vendor_product_code` (default 15) | configd default |
| `ELAN_MAC_ADDR` | `identity.mac` as 12 hex digits; `auto`: the stock XML's value when it has a `MAC_KEY` too, else `00e04c867001` | the SDK placeholder, which is also `omci_app`'s built-in default: `mac_check` accepts it without a key |
| `MAC_KEY` | `identity.mac_key`; `auto`: the stock XML's key when the XML has the MAC too, else empty | a MAC without its key makes `omci_app` exit |
| `OMCI_TM_OPT` | `omci.tm_option` (2) | `OMCI_TM_OPT_DEF` is 2 for every OLT mode |
| `OMCC_VER`, `OMCI_SW_VER1/2` | `omci.olt_mode` table below | libmib `checkOMCImib` |
| `PORT_REMAPPING` | `00,01,00,00` | configd's 4-byte default; `omci_app` splits on `,` and `strtoul`s each |
| `OMCI_WAN_QOS_QUEUE_NUM`, `OMCI_FAKE_OK` | `1` | configd defaults |
| `HW_CWMP_MANUFACTURER` | `Realtek` | configd default (hsq plugin only) |

`omci.olt_mode`, from libmib `checkOMCImib()` (`OMCI_SW_VER_DEF`,
`OMCC_VER_DEF`; the mode names are boa's: Default, Huawei, ZTE, Customized):

| Mode | `OMCI_SW_VER1`, `OMCI_SW_VER2` | `OMCC_VER` |
|---|---|---|
| `generic` (0) | U-Boot `sw_version0`, `sw_version1`; a `0` or unset one is stock 2IY3's `V1.1.4-250620` (what `chk_swver.sh` fills in), never `0` and never odi's version (decision 30) | 0x80 |
| `huawei` (1) | `V1R007C00S001` both | 0x86 |
| `zte` (2) | `V1.7.1` both | 0xa0 |
| `custom` (3) | `V1.7.1` both (editable in stock) | 0x80 |

A non-empty `omci.sw_version` item or a non-zero `omci.omcc_version` overrides
the table in any mode.

`odi import` reads `lastgood_hs.xml` and `lastgood.xml` and maps what a stick
moving from stock needs to keep. `odi init` does it once on the first boot with
no `odi.toml` (straight into `odi.toml`); by hand it goes to the pending config,
for review with `odi config diff`. The XML files stay where they are, so the
stock bank still boots with its own settings.

| Stock value | Config key | Rule |
|---|---|---|
| `GPON_SN`, `GPON_PLOAM_PASSWD`, `PON_VENDOR_ID`, `HW_SERIAL_NO`, `GPON_ONU_MODEL`, `HW_HWVER` | `identity.*` | as is |
| `LOID`, `LOID_PASSWD`, `LOID_OLD`, `LOID_PASSWD_OLD` | `identity.loid`, `loid_password` | `runomci.sh`: the `_OLD` pair wins when it differs |
| `ELAN_MAC_ADDR`, `MAC_KEY` | `identity.mac`, `mac_key` | only as a pair (a MAC without its key stays `auto`) |
| `OMCI_OLT_MODE` | `omci.olt_mode` | 0–3; `OMCI_SW_VER1/2` and `OMCC_VER` only for modes 1–3 (generic takes them from U-Boot) |
| `OMCI_VENDOR_PRODUCT_CODE`, `OMCI_TM_OPT`, `OMCI_CUSTOM_*`, `OMCI_VEIP_SLOT_ID` | `identity.vendor_product_code`, `omci.*` | as is |
| `OMCI_LOGFILE`, `OMCI_LOGFILE_MASK`, `OMCI_DBGLVL` | `omci.log`, `log_mask`, `debug` | `runomci.sh`'s names |
| `VLAN_CFG_TYPE` 1 with `VLAN_MANU_MODE` 1 | `vlan.mode` `pvid` + `vid`, `priority` | other manual modes are reported and stay `auto` |
| `LAN_SDS_MODE` | `host.sds_mode` | `auto` for 0..7 (stock `boa` searches whatever it holds; the 2IY3 holds 0); another value is reported |
| `LAN_IP_ADDR`, `LAN_SUBNET` | `management.address` | CIDR; a non-contiguous mask is reported |

Only values directly in `MIB_TABLE` and `HW_MIB_TABLE` count (chain tables
reuse names); entities are decoded; a file that isn't the plain XML (an
encrypted `lastgood`) is refused. Anything that doesn't map is reported with
secrets masked and left at the default.

What bypassing loses, and how it's covered:

| Stock behaviour lost | Covered by |
|---|---|
| `checkomci`'s `OMCI_OLT_MODE` → `OMCI_SW_VER1/2` table | `odi` renders the same table (`omci.olt_mode`), overridable per key |
| `Init_rg_api`: RG init params | `odi init` sets stock's factory values ([RG init](#rg-init-and-the-lan-interface)) |
| `Init_rg_api`: storm control (last shared meter at 1000 pps, packet mode, unknown unicast, unknown multicast and broadcast on ports 0–2) | `switch.storm_control` |
| `Init_RG_ELan`: RG LAN interface | `odi init`, one interface per management address ([RG init](#rg-init-and-the-lan-interface)) |
| `startup`'s gateway service ports (53, 123, 5060, 67) | `odi init`: 53 and 123, the two `odi` uses |
| `startup`'s bridge, port mapping, `/proc` writes | `odi init` (below) |
| `pondetect`'s CDR reset | `odi` daemon |
| Fiber Reset (replug 5–6 times → factory defaults) | gone, deliberately |

## New boot sequence

`inittab` runs `/etc/init.d/rcS`, a short shell script that does the base
system and then runs `odi init` once; nothing of the stock `rc*` survives.
In order:

1. **Base system** (rcS). Mount `proc`, `sysfs`, `ramfs` on `/var`, `tmpfs`
   on `/dev`, `mdev -s`, create the `/var` directories, `lo` up, `nas0` up.
   Sysctls for a bridge: `ip_forward=0`, IPv6 disabled on all interfaces.
   No `syslogd` or `klogd`: `odi daemon` reads `/dev/log` and `/proc/kmsg`
   itself ([Logging and time](#logging-and-time)). From here on `odi init`
   writes each line to the kernel log too, so the daemon finds the boot.
2. **Trial guard** (`odi init` from here). If the running bank is not
   `sw_commit` (a `sw_tryactive` trial of a new bank), fork the trial guard
   before anything else can hang or fail ([the trial
   guard](#the-trial-guard)).
3. **Config partition.** Mount `/dev/mtdblock<N>`
   (`config`, found by name in `/proc/mtd`) as JFFS2 on `/var/config`. If it
   fails, **don't format it** (it holds the stick's identity and `MAC_KEY`):
   boot on the built-in defaults with SSH up, say so on the console, and
   leave `/var/run/odi/config-unmounted`, which makes `config save` refuse
   (decided). Mounted, the boot is counted in `/var/config/odi.boots`; the
   fourth boot in a row that follows three unhealthy ones runs in
   [safe mode](#safe-mode).
4. **Clock.** There is no RTC: the clock starts at 1970. If
   `/var/config/odi.clock` holds a plausible time ahead of the clock, step
   to it and mark the clock "restored, not synced"; before the config is
   loaded and `omci_app` starts, so every later line carries it ([No RTC:
   what the clock says](#no-rtc-what-the-clock-says)). A failed step counts
   as a failure.
5. **Config.** If the kernel command line has `rst2dfl=1`, move `odi.toml` to
   `odi.toml.rst2dfl` (stock `reset_default.sh` deletes `lastgood.xml`; `odi`
   loses nothing for good). With no `odi.toml` and stock XML present, import
   it into `odi.toml` (once). `odi config boot` settles a reboot-class
   `apply --confirm` from the previous boot: the first boot after it becomes
   the trial, and a boot that finds the trial still unconfirmed restores the
   saved previous config first ([CLI](#cli)). Load and validate `odi.toml`,
   or fall back to the built-in defaults; clear the last boot's pending
   config and `flash set` values; write the applied config. The `flash` shim
   needs nothing rendered: it reads the applied config when called. The
   passwd file is the image's own (`root` with no password, for the console).
6. **Host SerDes.** Write `host.sds_mode` to `/proc/lan_sds/lan_sds_cfg`:
   for `auto` that is 0, what stock `runlansds.sh` writes on the 2IY3 (its
   `LAN_SDS_MODE`), before `boa`'s search takes over (`odi daemon`). Then
   write 1 to `/proc/lan_sds/sfp_app`, as stock `runlansds.sh` does next;
   don't start `sfpapp` (in-band LOID and factory-reset commands only).
   The kernel then redirects host commands to user app 5, which is `sfpapp`
   (libpr `ptk_redirect_userApp_reg(sock, 5, 1600)` on a NETLINK protocol 2
   socket; commands 1 set LOID, 2 `flash default cs`, 3 LOID auth status),
   and with no one registered says `send to user app (5) fail (-1)` every
   1.2 s. `odi daemon` registers as app 5 the same way and drops what
   comes; `odi show status`'s `sfp app` line counts it.
7. **Banks.** `odi` writes no U-Boot variable at boot. Stock `chk_swver.sh`
   sets `sw_version0/1` to `/etc/version` when both are `0`; `odi`'s `flash`
   shim answers stock 2IY3's version, `V1.1.4-250620`, a constant in `odi`,
   for a `0` instead (generic OLT mode, decision 30).
8. **RG and OMCI driver.** In `Init_rg_api`'s order:
   `/proc/rg/layer2LookupMissFlood2CPU=1`, `rtk_rg_initParam_set`,
   `port_range_used_by_ps=10000 12000`, `proc_to_pipe=1`, storm control,
   the control-packet ACLs; then `insmod omcidrv.ko`; `insmod pf_rg.ko`
   ([RG init](#rg-init-and-the-lan-interface)).
9. **Management.** `br0` with `eth0.2`, MAC from `identity.mac` (`auto`: the
   stock XML's `ELAN_MAC_ADDR`, else the kernel's), set on `eth0.2` too
   before it joins `br0` (down and up around the change), forward delay 0.
   The port's MAC is what matters: the 2.6.30 kernel's bridge passes a
   unicast frame up to `br0` only when its forwarding table has a local
   entry for the destination, and it makes local entries from its ports'
   MACs alone, not from a MAC set on `br0`. The driver gives `eth0`,
   `eth0.2` and the other ports a placeholder MAC (`00:00:00:01:00:0x`), so
   with the MAC on `br0` alone unicast to it (ping, SSH) is flooded back
   out of the bridge, never received, while broadcasts are. A refused
   port MAC counts as an `odi init` failure; the bridge is still made.
   The stock dumps don't show how stock avoids this (its `startup` sets
   the MAC on `br0` only, before `addif`; the kernel is not in them).
   Then `0 eth0.2` into `/proc/rtl8686gmac/dev_port_mapping`; an RG LAN
   interface for each management address and the gateway service ports
   ([RG init](#rg-init-and-the-lan-interface)); `management.address`
   on `br0`, or on `br0.<vid>` if `management.vlan` is set, and each of
   `management.extra_addresses` on the untagged alias `br0:<n>`; `0` into
   `/proc/power_flag`.
10. **Switch.** Frame size: a direct call.
11. **OMCI.** Write `/var/config/omci_custom_opt.conf` from
   `omci.feature_options` and `/var/config/omci_mib.cfg` as the image's file
   plus the `omci.mib_cfg` lines, only if they differ (the stock copy
   rewrites JFFS2 on every boot), and keep a copy whose `DEBUG_MODE` is
   non-zero, as `runomci.sh` does (`config apply` of an omci key rewrites
   them the same way, for the next boot); then
   start `omci_app` with arguments rendered from the config (`-t bridge`
   always; `-m disable` unless TR-069 over OMCI is wanted). Then stock
   `startup`'s fixed writes, in its order: the PON LED spec (decision 29),
   the two laser pins (decision 17), and unknown IPv4 multicast flooding
   on ports 2 and 0 (decision 28). IPv6 multicast lookup-miss is left as
   the chip has it, as stock leaves it (read it on a stick:
   [odi-coverage.md](odi-coverage.md)).
12. **SSH.** The keys baked into the image (`/etc/odi/authorized_keys`)
    followed by `ssh.authorized_keys` go to `/var/run/odi/authorized_keys`,
    which the image links as root's `authorized_keys`. The ed25519 host key
    in `/var/config` is generated on first boot (`dropbearkey`).
13. **Watchdog.** `echo 1 > /proc/watchdog/watchdog_flag` when
    `system.watchdog` is on (the default), as stock. It is the last step,
    after the trial guard is armed: whatever hangs before it is left to the
    hardware watchdog U-Boot arms for a trial boot (whether the kernel kicks
    it while the flag is 0 is not known yet: [Testing on a
    stick](#trial-guard-and-watchdog)).
14. **Daemons** (`inittab`). `odi daemon` and `odi sshd` are respawned by
    init: the log ring and remote syslog, NTP, the PON link watch with the
    CDR reset, the management trap and storm-control re-assertion after OMCI
    provisioning (the Calix case, [calix-axos.md](calix-axos.md)), the
    `apply --confirm` deadline,
    restarting `omci_app` if it dies; dropbear in the foreground, key-only.
15. **Console.** `inittab` respawns a root shell on `ttyS0` with no password
    (decided: physical access to the serial pins is already full control).

### RG init and the LAN interface

RG, the Realtek gateway engine in this kernel, decides what reaches the CPU.
With no LAN interface it answers ARP for `br0`'s address itself and drops the
IP traffic to it, so the stick shows a link and nothing more. `odi init`
makes the three calls stock makes, with stock's values. Every `rtk_rg_*`
call in `librtk` is a `getsockopt` that carries the whole struct in and
copies it back (option, length and the copy are the same in all three
wrappers); `odi` does the same.

**`rtk_rg_initParam_set`** (get 13219, 156 bytes), as `libmib`
`Init_rg_api` builds it from stock's factory values; the 33 callback
pointers after the VLANs stay 0:

| Offset | Value | From |
|---|---|---|
| @0 | `0x70000000`: bits 31:30 IGMP snooping 1, bit 29 MAC-based tag decision 1, bit 28 GPON WAN 1, bit 27 IVL multicast 0 | `MP_MODE` 4 (& 4), `MAC_BASED_TAG_DECISION` 1, `PON_MODE` 1 |
| @0x4..@0x14 | 4001, 4002, 4000, 4005, 4012 | `FWD_CPU_VLAN_ID`, `FWD_CPU_SVLAN_ID`, `FWD_PROTO_BLOCK_VLAN_ID`, `FWD_BIND_INTERNET_VLAN_ID`, `FWD_BIND_OTHER_VLAN_ID` |

It runs where `Init_rg_api` runs it: after `layer2LookupMissFlood2CPU`,
before the port range, `proc_to_pipe`, storm control, the control-packet
ACLs (below) and the two `insmod`s.

**Control-packet ACLs.** After storm control, `Init_rg_api` calls
`assign_loopback_detect_to_high_queue`, then
`RTK_RG_Control_Packet_Ingress_ACL_Rule_set` and
`RTK_RG_Control_Packet_Egress_ACL_Rule_set` (2IY3 `libmib` 30398, 2f408,
2d0bc), and `RG_add_vxd_wlanDevMask`, which is an empty function. Each
rule is one `rtk_rg_aclFilterAndQos_add` (get 13250, 424 bytes: the
416-byte rule and the index @0x1a0, 0 in). None depends on a MIB setting
except the WAN-interface ARP rule (one per enabled WAN entry) and the web
rule (`LAN_IP_ADDR`); all are added on every boot, and a failure is only
printed. **Every rule's action is QoS** (action type 3: 0 drop, 1
permit, 2 trap, 3 QoS, 4 trap to the protocol stack, from `diag`'s `rg
show acl-filter`): it sets the internal priority to 7, or for two of
them a share meter. None traps, drops or permits, so none decides what
reaches the CPU; they decide which queue a control packet waits in. The
field offsets and filter bits are the ones `diag`'s `rg set acl-filter`
handlers write (`fw/odi/src/rtdrv.h`).

Ports are bit masks: LAN = `RG_get_lan_phyPortMask` = 0x1, PON =
`RG_get_wan_phyPortMask` = 1 << the PON's physical port = 0x4, CPU = 0x8.
Weight 400 unless noted.

| # | From | Matches | Does | `odi` |
|---|---|---|---|---|
| L | LAN, CPU | ethertype 0xfffa (Realtek loop detection) | priority 7 | no: loop detection is dropped (owner), `rldp_drv.ko` isn't in the image and nothing on the stick sends or answers 0xfffa |
| I1 | LAN | ARP (0x0806) to the stick's MAC (`ELAN_MAC_ADDR`) | priority 7 | yes, `br0`'s MAC |
| I2 | LAN | ARP to ff:ff:ff:ff:ff:ff | priority 7 | yes |
| I3 | PON | ARP to each enabled WAN interface's MAC (`ATM_VC_TBL`) | priority 7 | no: `odi` creates no WAN interface, so there is no such MAC |
| I4 | LAN, PON | IPv4 UDP with the source-port bit set and 67–68 in the destination range (so source port 0..0) | priority 7 | yes, as stock has it |
| I5, I6 | LAN, PON | IPv6 (0x86dd, no ethertype mask, weight 400) UDP 547→546, 546→547 (DHCPv6) | share meter 14, after `rtk_rg_shareMeter_set(14, 80, 1)` | yes, with the meter |
| I7, I8 | LAN, PON | the same | priority 7 | yes |
| I9 | PON | IPv6 to ff02::1:ff00:0/104 (solicited-node) | priority 7 | yes |
| I10 | PON | IPv6 to ff02::1 | priority 7 | yes |
| I11 | LAN, PON | PPPoE discovery (0x8863) | priority 7 | yes |
| I12 | LAN, PON | PPPoE session (0x8864), not IPv4, not IPv6 | priority 7 | yes |
| I13 | LAN | IPv4 TCP to `LAN_IP_ADDR` port 80 (the web UI) | priority 7 | no: `odi` runs no web server |
| E1 | CPU | ARP | priority 7 | yes |
| E2 | CPU | IPv4 UDP source port 67–68 (DHCP server) | priority 7 | no: `odi` sends no DHCP |
| E3, E4 | CPU | DHCPv6 546↔547 (weight 0) | priority 7 | no: `odi` sends no DHCPv6 |
| E5 | CPU | ethertype 0x886x (PPPoE) | priority 7 | no: `odi` sends no PPPoE |
| E6 | CPU | IPv4 TCP from `LAN_IP_ADDR` port 80 | priority 7 | no: no web server |
| E7 | CPU | IGMP (protocol 2) to 01:00:5e/24 | priority 7 | no: `odi` sends no IGMP (no IPTV, owner) |

The ingress function ends with `echo 7 > /proc/rg/assign_igmp_priority`,
the priority of the hosts' IGMP; `odi` leaves it, as IPTV isn't
supported (owner). The rules the CPU sends (E2–E7) only match packets
that leave the CPU port: the host's own traffic is bridged by the switch
and never does (`br0` holds only `eth0.2`).

**`rtk_rg_lanInterface_add`** (get 13220: the 72-byte `conf` and the index
@0x48, -1 in, the new index out), as stock leaves it. `startup` calls
`Init_RG_ELan(0, 0)` (402420), and on every normal boot (`INIT_SCRIPT` is
1 by default) `Init_RG_ELan(1, 1)` (402d1c) later, which deletes the LAN
interfaces and adds them again; its first argument also untags the CPU
port (36b30), its second takes the WAN ports out of the LAN mask (none
are in it):

| Offset | Field | Stock (`Init_RG_ELan`) | `odi` |
|---|---|---|---|
| @0 | IP version | `LAN_IP_VERSION1` 2 (v4 and v6) | 2 |
| @0x4 | MAC (6 bytes) | `ELAN_MAC_ADDR` | `br0`'s MAC |
| @0xc, @0x10 | IPv4 address, mask | `LAN_IP_ADDR`, `LAN_SUBNET` | the address and its prefix |
| @0x14, @0x24 | IPv6 address, prefix | `br0`'s, from `getifip6` | 0 (`odi` manages over IPv4 only) |
| @0x28 | port mask | LAN port (port 0) \| 0x18 = 0x19 | 0x19 |
| @0x2c | untagged ports | LAN port \| CPU port = 0x09 | 0x09; 0 on `management.vlan`, where `br0.<vid>` needs the tag |
| @0x30 | VLAN | `LAN_VLAN_ID1`, forced to 4009 | 4009; `management.vlan` if set |
| @0x34, @0x38 | priority enable, priority | 0, -1 | 0, -1 |
| @0x3c | MTU | 1500 | 1500 |
| @0x40, @0x44 | IVL, replace subnet | 0, 0 | 0, 0 |

Stock adds one interface, for `LAN_IP_ADDR`. `odi` adds one for
`management.address` (tagged with `management.vlan` on the host port if
that is set, else untagged on 4009), then one for each of
`management.extra_addresses`, untagged on 4009. It runs where stock's
`startup` runs it: after `br0` gets `eth0.2`, its MAC and
`dev_port_mapping`, before the address goes on `br0`.

**`rtk_rg_interface_del`** (set 13219, 4 bytes: the index; the get side's
13219 is `initParam_set`). `Init_RG_ELan` starts with libmib's
`RG_Del_All_LAN_Interfaces` (2IY3 334f0), which deletes every index an
earlier call wrote to `/var/rg_lan_inf_idx`, and writes the index of the
interface it adds there. `odi` keeps the same list in
`/var/run/odi/rg-lan`. `odi config apply` of `management.address`,
`management.vlan` or `management.extra_addresses` deletes the interfaces
in that list and adds the new set, in `odi init`'s order, with `br0`'s
MAC, before it changes `br0`. These keys need `--confirm`, so a set that
cuts off management is rolled back when the confirm runs out, and
`odi config rollback` puts the old set back the same way. An add that
fails does not stop the others; the apply then fails and rolls back at
once, which deletes what was added and adds the old set again. An
interface whose delete fails stays in the list, so the next change
deletes it. `management.gateway` alone leaves RG alone. `br0`'s MAC
(`identity.mac`) changes only at a boot, so the management trap stays as
`odi init` added it.

**`rtk_rg_gatewayServicePortRegister_add`** (get 13308: valid 1 @0, the
port as a 16-bit number @4, type 1 @8, the index out @0xc), right after
the LAN interface, as `startup`'s `RTK_RG_gatewayService_add`. Stock
registers 53, 123, 5060 and 67; `odi` registers 53 (DNS) and 123 (NTP), the
two its clients use: it runs no SIP and no DHCP.

**The management trap** (not in stock: the bridge-mode fix for a Calix
line, [calix-axos.md](calix-axos.md#dfp-34x-2iy3)). In bridge mode `pf_rg`'s
`omci_MaintainVlanTable` (`pf_rtl96xx_ActiveBdgConn` +0x164, only in
bridge or hybrid mode, on every bridge connection change) moves the LAN
port's untagged ingress out of VLAN 4009: the port's PVID becomes the CPU
port's or the service VLAN's. br0's MAC is then no longer a known L2
address for frames from the host, so they count as unknown unicast. On a
Calix line the OLT's `Dot1RateLimiter` becomes 0-kbps unknown-unicast and
broadcast meters on that port (`pf_rtl96xx_SetDot1RateLimiter`, the
TrafficDescriptor's CIR, 0 on Calix). Every frame to the stick is then
dropped, 3–8 s after the PON comes up. The 2C3 keeps management because its
`pf_rtk` pins br0's MAC with a static L2 entry on the CPU port.

`odi init` adds one ACL right after the gateway service ports:

- `rtk_rg_aclFilterAndQos_add`, filter: ingress port mask 0x1 (the LAN
  port) and the destination MAC = br0's MAC (mask ff:ff:ff:ff:ff:ff).
- Weight 500, above the control-packet rules' 400.
- Action 4, trap to the protocol stack.

That sends frames to the stick to the CPU whatever the VLAN or the meter.
`odi daemon` walks RG's ACL table every 10 s with
`rtk_rg_aclFilterAndQos_find` (get 13251, 424 bytes, the index in and out
@0x1a0; it answers the rule at that index or the next one). If the rule is
missing, for example after an OMCI connection change, the daemon adds it
again. After three checks in a row that don't find it, it stops checking
and says so, so a table that can't hold the rule doesn't get a new copy
every 10 s.

Which action reaches Linux, 4 or the plain trap 2, only a stick can show.
The debug build reads it from `/var/config/odi-debug/trap-action`, which
holds `2`, `4` or `off` (no rule, no check). Without that file, and in
every normal build, the action is 4.

ARP stays out of the trap. The router's ARP request for the stick is a
broadcast and still meets the 0-kbps broadcast meter, so on a Calix line
the router needs a static ARP entry for the stick
([calix-axos.md](calix-axos.md#dfp-34x-2iy3)), unless the management pins'
ARP rule below gets it through.

A call that fails is reported on the console with the SDK's code, the rest
of `odi init` still runs, and it exits non-zero; if management is then
unreachable, the boot is not healthy and counts towards [safe
mode](#safe-mode). `odi config apply` of a `management.*` key replaces
the RG LAN interfaces and changes `br0` at once (`rtk_rg_interface_del`
above).

**What `startup` does to RG after the LAN interface.** Up to `boa`,
every other call that reaches RG, and why `odi` makes
none of them (offsets in `/bin/startup` and 2IY3 `libmib`; WAN entry
fields from `configd`'s `ATM_VC_TBL` layout: `ChannelMode` @20,
`BridgeType` @21, `vprio` @214, `IpProtocol` @265, `RGWANIndex` @356):

| Call | What it adds | `odi` |
|---|---|---|
| `RG_check_Droute`, `RG_reset_static_route` | default and static routes | no: routing; `odi` is a bridge |
| `RTK_RG_FLUSH_Route_V6_RA_NS_ACL_FILE`, `RTK_RG_Set_ACL_Route_V6_RA_NS_Filter` (2ecd4) | RA/NS ACLs, only for a WAN entry with `ChannelMode` ≠ 0 (routed) and the IPv6 bit of `IpProtocol` | no: the stock default entry is a bridge (`ChannelMode` 0, `IpProtocol` 1), so stock adds none either |
| `RG_del_All_Acl_Rules`, `RG_add_default_Acl_Qos` (2c9c4) | per WAN entry with `vprio` ≠ 0: egress interface = its `RGWANIndex`, action QoS, 802.1p remark `vprio` - 1. It deletes only the indexes in `RG_ACL_DEFAULT_RULES_FILE`; the control-packet ACLs above are in their own files and stay | no: the rule matches only frames leaving through an RG WAN interface, and `odi` adds none (`rtk_rg_wanInterface_add` is class d) |
| `RG_del_PPPoE_Acl`, `RG_add_PPPoE_RB_passthrough_Acl` (32d20) | only for a WAN entry with `ChannelMode` 2 (PPPoE) and `BridgeType` 1 | no: the stock default entry is a bridge, so stock adds none either |
| `check_port_based_vlan_of_binding_bridge_inet_wan` | `rtk_rg_portBasedCVlanId_set` | no: `omci_app` and `pf_rg` program it from the OLT (class d) |

`odi probe` reads both back (`rtk_rg_initParam_get`, and
`rtk_rg_intfInfo_find` from index 0 on) and decodes them, so the same lines
from a stock boot and an `odi` boot can be compared
([Verify on a stick](#verify-on-a-stick)).

### Management pins

What the 2C3's stock firmware does to keep management in bridge mode, done
in the switch itself rather than in RG (not in the 2IY3's stock). `odi
init` adds them after the management trap, and `odi daemon` keeps them:

- **eth0.2 in br0.** br0's one port, which OMCI takes away. Stock
  `omci_app`'s PPTP Ethernet UNI handler (`lib/omci/mib_EthUni.so`,
  `EthUniDrvCfg` 3ac4 and `pptp_eth_uni_set_briIpInd` 3540) acts on the
  UNI's *Bridged or IP ind* attribute. The ONU creates the ME with 2
  ("depends on the parent", which the handler ignores). When the OLT
  *sets* it to a new value, the handler runs:
  - **0 (bridged):** `brctl delif br0 eth0.<n+2>`, n being the ME's
    physical port ID, so `eth0.2` here;
  - **1 (IP router):** `brctl addif br0 eth0.<n+2>`;
  - **either way:** `echo <mask> > /proc/rg/hybrid_pptp_portmask`. The
    mask starts as 1 << the PON port (2). A bridged UNI's switch port is
    set in it and an IP-router one cleared, so a bridged LAN port 0 gives
    5.

  It does nothing when the UNI-G says the UNI is not OMCI-managed.

  An OLT that sets the UNI to bridged a few seconds after O5 leaves br0
  with no port. The stack still receives on eth0.2, but its replies go
  out of br0 and are lost, and nothing in stock puts the port back.

  **`odi daemon` checks every pass (1 s)** that
  `/sys/class/net/br0/brif/eth0.2` exists. When it doesn't:
  - it puts br0's MAC back on eth0.2 if it differs (see [RG init and the
    LAN interface](#rg-init-and-the-lan-interface): br0 gets unicast only
    to its ports' MACs);
  - it adds eth0.2 back with `SIOCBRADDIF` (the same call as `odi init`,
    with br0's MAC again);
  - it checks that eth0.2 is promiscuous again, as `br_add_if` makes it.

  **What it logs:**
  - each re-add: `odi daemon: uptime 160.42 s: eth0.2 had left br0 (OMCI
    set the UNI to bridged?); added it back (1 since boot): eth0.2
    brport=yes promisc=yes`, counted in `/var/run/odi/br0-readds`. The
    fields after the colon are the ones the debug image's 1 s lines use
    (`br0 ports=1 eth0.2 brport=yes promisc=yes`), read again after the
    add;
  - a failed add: at the 1st, 2nd, 4th... failure in a row.

  **The cost:** management is cut from the `delif` to the next pass, at
  most about a second. Forward delay is 0 and STP is off, so the port
  forwards again at once. br0's forwarding database relearns the router's
  MAC from its next frame, and ARP entries are not touched.

  **Why odi leaves the hybrid mask alone.** On the 2IY3 there is no
  `/proc/rg/hybrid_pptp_portmask`: the shell's `echo` fails, and
  `mib_EthUni.so` ignores `system()`'s result (0x36e8), so stock's write
  goes nowhere. `odi probe` says so (`pin hybrid_pptp_portmask: absent`;
  `unreadable (...)` for any other error, the value where a kernel has
  the entry). No other name for it is in the dumps: `pf_rg.ko` creates no
  `/proc` entry, and the RG core with its `/proc/rg` is in the kernel,
  which isn't dumped. Nor would the mask matter to br0: br0 has no other
  port, so the software bridge cannot forward anything from eth0.2 to the
  PON; the service path is the switch's and OMCI's, not br0's.

  **Why not stop the `delif` at its source.** `omci_app` calls `system()`
  on `brctl`, so a shim on its `PATH` could refuse `delif br0 eth0.2`, as
  the `nv` shim refuses bank writes ([OMCI hazards](#omci-hazards)). That
  would avoid the second's gap, but:
  - it only covers this one caller, while the daemon's check catches
    eth0.2 leaving br0 for any reason;
  - the gap happens once per provisioning (a set that changes the value),
    not repeatedly.

  So the daemon's re-add is the fix, and a shim waits for a stick showing
  the gap matters.
- **br0's MAC on the CPU port**, `rtk_l2_addr_add` (set 10837): a static
  L2 entry (flags 0x4) for br0's MAC with port 3, the CPU, in VLAN 4009
  and in the VLAN the LAN port's PVID names (the PVID OMCI's
  `omci_MaintainVlanTable` moves it to), each by VLAN (IVL, flags 0x44)
  and by that VLAN's FID (SVL, `rtk_vlan_fid_get`; VLANs that share a FID
  share the entry). Frames from the host to br0 are then a known
  address on the CPU port, not unknown unicast for the 0-kbps meter. A PVID
  of 0 (no VLAN) or above 4095 gets no entry. An entry already there as a
  static one on the CPU port is left alone.
- **ARP to the CPU** (the "ARP copy"), `rtk_rg_aclFilterAndQos_add`: one
  RG ACL, ingress port mask 0x1 (the LAN port) and ethertype 0x0806 (mask
  0xffff), weight 500 (the management trap's), action 4, trap to the
  protocol stack. The 2C3's `omci_copyArpToCpu` copies ARP with a raw
  switch ACL; the 2IY3 refuses raw switch ACL adds while RG runs (see
  `rtk_acl_igrRuleEntry_add` in the [RTDRV
  table](#how-the-userland-reaches-the-hardware)), and RG has no copy
  action (`diag`: 0 drop, 1 permit, 2 trap, 3 QoS, 4 trap to
  the protocol stack, 5 policy route), so this is a trap. RG's ACL has no
  ARP target address field either, so the rule matches every ARP frame
  from the host, not only those for br0's address. **A trap is not a
  copy**: whether RG still forwards the trapped ARP to the PON, which a
  router's ARP for an IPoE gateway needs (PPPoE needs none), only a stick
  can show. The debug image turns it off with `odi-debug/no-arp-copy`.
  A failed add is not an `odi init` failure: `odi init` says `ARP copy:
  warning: not added; odi daemon retries it`, the count of failed adds
  goes in `/var/run/odi/arp-copy-fails`, and the daemon tries again every
  10 s.
- **`odi daemon`** reads the LAN port's PVID every 2 s and pins br0's MAC
  there as soon as it changes (`odi daemon: the LAN port's PVID changed 1
  -> 66 (OMCI?): pinning br0's MAC there`). Every 10 s it checks every
  entry and walks RG's ACL table for the ARP copy (as for the trap), and
  adds what is gone (`odi daemon: management pin: 1 L2 entry for br0's MAC
  added (VLAN 4009/fid 0, 66/fid 0)`, `odi daemon: the ARP copy RG ACL was
  gone; added again`). An ARP copy that is added three times in a row and
  never stays is no longer checked (`the ARP copy did not stay after 3
  tries`). An add that fails is tried again every 10 s; its line is printed
  at the 1st, 2nd, 4th, 8th... failure.
- **`odi show status`** has a line for them (`mgmt pins   br0 port eth0.2
  ok, L2 4 of 4 in VLAN 4009 and 66 (LAN PVID), ARP copy RG ACL 12 ok
  (unverified)`, with `(re-added <n> times)` after `eth0.2 ok` once the
  daemon has put it back, `br0 port eth0.2 missing` while it is out,
  `(<n> failed adds)` after the ARP copy once an add has failed, and `ARP
  copy missing` while it is not there), and the end of `odi probe` reads
  each back (`pin br0 port eth0.2: ok (brport=yes promisc=yes
  flags=0x1103, re-added 0 times)` and `pin hybrid_pptp_portmask: absent`,
  which the debug image's state dumps leave to its 1 s `br0 ports=N
  eth0.2 brport=... promisc=...` lines; `pin l2 vlan 4009 ivl 4009: ok
  (port=3 flags=0x44 index=...)`,
  `pin arp rg-acl 12: ok (ports=0x1 ethertype=0x806 action=4)`), with each
  port's VLAN ingress and ACL state (`port lan accept=0 igr-filter=1
  acl=1`) and the switch ACL entries in use, all RG's (`acl 94 template=0
  ports=0x4 ...`, `acl entries in use: 6 of 96 read`): the last line says
  how big the table is.

All of these RTDRV calls come from the 2IY3's `librtk.so` wrappers and
`diag`'s `l2-table` and `rg` commands; no stick has run the L2 adds yet
(`verified = 0`). Whether the pins keep management after O5, and whether
the ARP trap gets the router's ARP through, only a stick on a Calix line
can show. The debug image turns the L2 pins off with
`/var/config/odi-debug/no-l2pin` and the ARP copy with
`/var/config/odi-debug/no-arp-copy`, to compare
([first-flash.md](first-flash.md#trial-variables)); normal builds always
add them.

### The LAN port's VLAN

- `vlan.mode = "auto"`: the OLT's VLAN rules as given. The router tags the
  VLAN they expect on the LAN side (VLAN 10 on the
  [Calix line](calix-axos.md#vlan-translation)). Any ISP, any number of VLANs.
- `vlan.mode = "pvid"` + `vlan.vid`: untagged router, as on the 2C3; a
  single-VLAN service only. `vid` is the PON-side VID (66 there), never the
  LAN-side one.

**The ME 171 attach.** The 2IY3's `mib_ExtVlanTagOperCfgData.so`
(`ExtVlanTagOperCfgDataConnCheck`, 0x2bb0) attaches the OLT's Extended VLAN
tagging ME to the bridge connection. `libomci_mib.so`'s `OMCI_GenTrafficRule`
then builds the rules from ME 171 alone and never calls
`omci_UpdateTrafficRuleByManual`, so `omci_app`'s manual PVID (`-iot_vt 1
-iot_vm 1 -iot_vid`) has no effect. The 2C3's function is a stub that returns
0. `fw/image/patches/ext-vlan-off.patch` makes a copy of the 2IY3's do the same
(`jr ra; move v0,zero` at 0x2bb0). `fw/scripts/patch-bin.py` applies it when
the image is assembled, and the build fails if the stock file's md5 or the 8
bytes differ. In pvid mode `odi init` and `odi config apply` bind-mount
`/lib/odi/mib_ExtVlanTagOperCfgData.so` over the stock one before `omci_app`
starts; other modes unmount it. This turns off the OLT's VLAN translation for
the port. `odi show status`: `ext-vlan    attach: off (2C3 behaviour, pvid
mode)`; `odi probe`: `omci ext-vlan attach: ...`.

**What the OLT expects.** In O5 `odi daemon` reads `/proc/omci/l2` (pf_rg
prints the rules into the kernel log) and keeps the upstream rules for the
LAN port. `odi show status` and `odi probe` show them; nothing changes:
`vlan        auto: OLT expects C-VID 10 on LAN (rule 128 -> PON 66);
untagged router possible: vlan.mode pvid, vlan.vid 66`. The suggestion is
only shown for a single translation. The line format is taken from pf_rg's
format strings; unverified on a stick.

### odi init and odi daemon

The interface the image follows (`fw/image` builds it):

```
# /etc/inittab
::sysinit:/etc/init.d/rcS
::respawn:/bin/odi daemon
::respawn:/bin/odi sshd
ttyS0::respawn:-/bin/sh
::shutdown:/bin/odi clock save

# /etc/init.d/rcS: base system (step 1), then
/bin/odi init
```

| Path in the image | What |
|---|---|
| `/bin/odi` | the binary |
| `/bin/flash`, `/etc/scripts/flash` | links to `odi` (`omci_app` and its plugin `popen("flash ...")`; init's `PATH` is `/sbin:/usr/sbin:/bin:/usr/bin`, and `odi init` sets `/bin:/sbin:/usr/bin:/usr/sbin:/etc/scripts` when it has none) |
| `/bin/nv` | link to `odi` (refuses bank variables, passes the rest on) |
| `/bin/nv.real` | the stock `nv` |
| `/bin/dropbear`, `/bin/dropbearkey` | what `odi sshd` and `odi init` run |
| `/lib/modules/omcidrv.ko`, `pf_rg.ko` | loaded by `odi init` |
| `/etc/omci_mib.cfg`, `/etc/omci_custom_opt.conf` | copied to `/var/config` by `odi init` |
| `/etc/version` | the stock release odi is built on; its first word is the "stock base" in sysDescr, `odiStockBase` and the `stock_base` metrics label |
| `/etc/odi/authorized_keys` | baked-in keys |
| `/.ssh/authorized_keys` | link to `/var/run/odi/authorized_keys` (root's home is `/`) |
| `/etc/resolv.conf` | link to `/var/run/odi/resolv.conf`, which `odi daemon` writes ([DNS](#dns)) |
| `/etc/passwd` | `root:*:0:0::/:/bin/sh`: no password login anywhere; the console shell is spawned without `login`, dropbear is key-only |
| `/var/run` | must exist (rcS); `odi init` creates `/var/config` (the mount point) and `/var/run/odi` |

- **`odi init`** prints one `odi init: <step>` line per step and each failure
  under it, and ends with `odi init: done, N failures`; rcS keeps the output
  in `/var/log/odi-init.log` and then copies it to the console (each line also
  goes to the kernel log, so `odi log` has it too). Exit status 0 when
  nothing failed, 1 otherwise; rcS carries on either way (SSH must come up).
  It writes that status to `/var/run/odi/init-done` as it exits; on a trial
  boot the guard reboots within one check (5 s) when the status is not 0, or
  when `odi init` is gone without writing it (it crashed).
  A reboot-class trial still unconfirmed at boot is undone before anything
  is applied (the old `odi.toml` comes back); the trial deadline itself is
  `odi daemon`'s.
- **`odi daemon`** runs until `SIGTERM`; its lines go to the log ring
  ([Logging and time](#logging-and-time); `odi daemon --foreground` also
  prints them on stderr, `--passes N` runs N passes without sleeping, for
  tests). It refuses to start if another one runs
  (`/var/run/odi/daemon.pid`). Everything runs under the same lock as the
  CLI, so a pass is skipped while a command holds it.
- **`odi sshd`** execs `dropbear -F -E -s -p <ssh.port> -r
  /var/config/dropbear_ed25519_host_key` (`-s`: no passwords). At most 2
  interactive SSH sessions (with a PTY: a shell, `ssh -t`) at once: the
  kernel has only 2 BSD PTYs and no UNIX98 ones. Sessions without a PTY
  (`ssh host cmd`) are not limited.

Why C and not shell: the steps that depend on the config (paths, MAC, SerDes
mode, `omci_app`'s arguments, storm meters) sit in one process that already
parses `odi.toml`, instead of about 30 busybox forks re-reading it on a stick
with about 1 MB free; the failure handling (never format, defaults with SSH
up) is tested on the host with the rest of `odi`. What doesn't depend on the
config (mounts of `proc`/`sysfs`/`/var`/`/dev`, `mdev`, `lo`) stays in rcS,
where the image owns it.

#### odi daemon

One process, one thread, a `poll()` loop with a 1-second pass:

| Every | Does |
|---|---|
| always | log lines in from `/dev/log`, `/proc/kmsg` and `omci_app`'s FIFO, out to `log.targets`; DNS and NTP replies |
| 1 s | an NTP query that is due, DNS timeouts |
| 1 s | eth0.2 not a port of br0 (OMCI's `brctl delif`) → added back, with br0's MAC ([management pins](#management-pins)) |
| 2 s | PON link: signal without sync → reset the SerDes CDR (`pon.cdr_reset`; stock `pondetect`), logged once per episode; a PON state change is logged with `[gpon@1187710599 state=... prev=...]` |
| 2 s | `host.sds_mode = "auto"`: stock `boa`'s host search, below |
| 5 s | a pending `config apply --confirm`: the deadline and the MAC trial check (the timer child of `config apply` is not forked while the daemon runs) |
| 5 s | `omci_app` gone at two checks in a row → started again, at most once a minute; not during a MAC trial (there its exit means `mac_check` failed and the confirm rolls back), not while `identity.gpon_sn` is empty |
| 5 s | the ONU stuck in O2..O4 with `omci_app` running → [PON stall recovery](#pon-stall-recovery) |
| 10 s | the [management trap](#rg-init-and-the-lan-interface) missing from RG's ACL table → added again; after 3 checks in a row without it, no longer checked |
| 2 s | the LAN port's PVID changed → br0's MAC pinned in the new VLAN ([management pins](#management-pins)) |
| O5 +15, +45, +120 s, then 600 s | the OLT's upstream VLAN rules for the LAN port read and kept for `show status` and `probe`; a change is logged ([The LAN port's VLAN](#the-lan-ports-vlan)) |
| 10 s | a [management pin](#management-pins) gone (an L2 entry, the ARP copy RG ACL) → added again |
| 10 s | storm control differs from the config → re-asserted (`switch.enforce_storm_control`). It compares each port/type enable, the meter index of each enabled one, the per-type global enables, and each meter's rate and mode. Calix's `Dot1RateLimiter` can change any of these: an RG share meter at 0 kbps on the LAN port |
| 10 s | MAC table keys off their defaults differ from the chip → re-asserted (`switch.enforce_mac_table`; the 2C3's OMCI rewrites ageing and the limit) |
| 60 s | the fake-hwclock: the clock saved if a day has passed ([No RTC](#no-rtc-what-the-clock-says)) |
| 1 s | the status snapshot (ONU state, alarms, PON link; optics every 5 s), [events](#snmp-and-events) to the log and SNMP traps, the [host link drop](#host-link-drop); outside the lock, so events keep coming while a command runs |
| always | the SNMP agent and [`/metrics`](#prometheus-metrics): their sockets are in the same `poll`, requests are answered from the snapshot |

**The host SerDes search** (`host.sds_mode = "auto"`) is stock 2IY3
`boa`'s main loop (40bff4..40c334), on the daemon's clock from its start
(`boa` counts from its own start). `odi init` writes 0, as stock
`runlansds.sh` does on the 2IY3. A host link is two things, as `boa` checks
it: `rtk_port_link_get` on port 0 says up (libmib's
`rtk_port_get_lan_phyStatus` maps LAN port 0 through `PORT_REMAPPING`, whose
first byte is 0), and the host SerDes status register `0x021a78` holds
`0x111` (`boa`'s `sfp_port_linkstatus_get` runs `diag register get
0x00021a78` twice and compares the second read).

- Every 21 s while there is no host link, or while linked in a forced mode
  (4 or 7): check. Linked: logged when it is new. Not: the next of 1, 3, 4,
  7 (wrapping) into `/proc/lan_sds/lan_sds_cfg`; with 1 also register
  `0x021808 = 0x70e0`, as `boa` does.
- Linked, each pass: port 0 down is a lost link, and the search starts over
  at 1. Every 61 s, a port that says up while the SerDes register says not
  linked is turned off and on (`rtk_port_adminEnable_set` 0, 1 s, 1).
- A failed `rtk_port_link_get` counts as no link at a check (`boa`'s "Link
  Down return err"); a failed register read counts as not linked (`boa`
  compares `diag`'s output, which then has no `0x00000111`). Failures are
  logged, the first and then every 30th in a row.
- Nothing while the [host link drop](#host-link-drop) holds the port down.
- Unlike `boa`, `odi` does not reset port 0's MIB counters when the link
  drops (they are `odi`'s counters too).

Every step, new link state, failure and flap goes to the log, and in the
debug image to `boot-<n>.log` ([first-flash.md](first-flash.md#debug-image)).
The register calls are `diag`'s: `register get/set <address>` goes through
`ioal_mem32_read/write`, which add the switch core base `0xbb000000`, to
`rtusr_reg_address_get` (get 12822) and `rtusr_reg_address_set` (set
12819), 8 bytes: the address @0, the value @4.

The applied config is re-read only when `applied.toml` changes. All state is
static; nothing is allocated after start. Resident size: the MIPS binary is
296 KB (text 285 KB, data 8 KB, `.bss` 465 KB of which the daemon touches
only the config, log, DNS, SNMP and file buffers; the 64 KB firmware
buffers and the 32 KB U-Boot environment copies stay untouched). Logging,
NTP and DNS added 46 KB to the binary. A host build of the same code
(`-Os`, glibc), run as `odi daemon --foreground`, has 196 KB anonymous
memory, 24 KB more than before logging, NTP and DNS, next to its text; the log ring adds its
`log.ring_kb` (16 KB) of RAM-file pages, counted once for the daemon and any
`odi log`. Expect about 130 KB of private memory on the stick plus the ring
and the text pages in use, which are shared with the page cache. `VmRSS` on
a stick is the real figure ([Verify](#verify-on-a-stick)).

## Logging and time

The stock `syslogd -C64` and `klogd` are gone. `odi daemon` reads `/dev/log`
and `/proc/kmsg` itself, keeps every line in one ring in RAM, sends lines to
remote syslog servers, keeps the clock with SNTP and resolves the host names
those need. All of it is in the one daemon process: no extra programs, no
threads, nothing blocks its loop.

### The log ring

| Source | Facility | Severity | APP-NAME | PROCID |
|---|---|---|---|---|
| `/proc/kmsg`: the kernel | `kern` | the printk level (0 emerg .. 7 debug; a line without one: 4, the kernel's default) | `kernel` | `-` |
| `/proc/kmsg`: lines odi wrote to `/dev/kmsg` (`odi init`, the trial guard, the `nv` shim; they start with `odi`) | `daemon` | the level odi gave (`odi init`: info, failures err) | `odi` | `-` |
| `omci_app`'s stdout and stderr | `daemon` | info (it prints no levels) | `omci_app` | its pid |
| `/dev/log`: `syslog(3)` (dropbear, busybox tools) and odi's commands | as sent | as sent | the tag | the pid |
| `odi daemon`'s own lines and events | `daemon` | per event | `odi` | the daemon's pid |

`/proc/kmsg` hands out each line once, to the daemon; `dmesg` still shows
the kernel's buffer. Lines from before the daemon started (the kernel's boot
and `odi init`, which runs first) are in that buffer and arrive with their
printk timestamp turned into uptime. `omci_app` writes into a FIFO,
`/var/run/odi/omci-out`, opened non-blocking: while the daemon is gone the
pipe (64 KiB) fills and `omci_app`'s writes fail instead of stalling it.

The ring is `/var/run/odi/log`, `log.ring_kb` KiB (default 16; 4, 8, 16, 32
or 64), on the RAM file system: nothing is ever written to flash. The daemon
maps the file shared and writes records into it; `odi log` maps the same file
read-only. A file instead of a socket the daemon serves:

- no server code in a single-threaded daemon, and a slow or stuck `odi log
  -f` can't stall it or make it buffer;
- the ring outlives a daemon restart (init respawns it; the lines before the
  crash are still there, which is when they matter);
- the pages are counted once: the file is the ring.

The cost is that `odi log -f` polls (every 250 ms). The writer drops whole
records from the oldest end before it overwrites them and publishes the new
end last; a reader that copied a record checks the oldest end has not passed
it, so it never shows a torn line (the stick has one CPU). A new `log.ring_kb`
re-makes the file, keeping the newest lines that fit.

`odi log` prints the ring, oldest first; `-n N` the last N lines; `-f` keeps
following. The time column says how far to trust the clock:

```
[    1.500] kern.err kernel: eth0: link down
~2026-12-15 09:58:02 [   21.034] daemon.info odi[412]: odi daemon: started
2026-12-16 10:00:00 daemon.notice odi[412]: [ntp@1187710599 server="ntp.example:123" addr="192.0.2.1" offset="+0.003125" delay="0.001020" stratum="2" action="step"] first sync: clock stepped by +0.003125 s (ntp.example:123)
```

Uptime only (`[seconds]`): the clock is still 1970. `~` and uptime: the clock
was restored from the fake-hwclock file, an estimate. A plain date: NTP
synced, UTC.

### Remote syslog

`log.targets` lists up to four servers as `host[:port]` (UDP; port 514 if
not given; a host name goes through [DNS](#dns)). `log.format` is `rfc5424`
(the default; RFC 5424 over UDP as RFC 5426 has it) or `rfc3164`. `log.level`
is the least severe level sent (default `info`; the ring keeps everything).
`log.hostname` is the HOSTNAME field (default `odi`; never the GPON
serial, which would reach every collector). All are live. At boot a target
gets the ring from the start (the boot's lines); one added later by `config
apply`, or a daemon restart, sends only new lines.

```
<29>1 2026-12-16T10:00:00.004211Z odi odi 412 gpon [gpon@1187710599 state="O2" prev="O5"] PON state O5 operation -> O2 standby
<3>1 - odi kernel - - [timeQuality tzKnown="1" isSynced="0"][meta sysUpTime="150"] eth0: link down
<29>Dec 16 10:00:00 odi odi[412]: PON state O5 operation -> O2 standby [gpon@1187710599 state="O2" prev="O5"]
```

- **Before the first sync** an RFC 5424 line has the nil TIMESTAMP `-` and
  carries `[timeQuality tzKnown="1" isSynced="0"][meta sysUpTime="<1/100
  s>"]` (RFC 5424 7.1 and 7.3.2), also when the clock was restored: a
  restored time is a guess. RFC 3164 has no nil timestamp, so the clock's
  value goes out and the message starts with `[<uptime>]`.
- **odi's events** carry structured data, each SD-ID `<name>@1187710599`
  ([Decisions](#decisions)): `[gpon@1187710599 state prev]` for each PON
  state change (notice when O5 is entered or left, else info),
  `[ntp@1187710599 server addr offset delay stratum action]` for each sync,
  `[ntp@1187710599 error]` for a round in which no server answered
  (warning). Other daemon lines are plain.
  `odi_log(severity, msgid, sd, fmt, ...)` is the call; outside the daemon it
  sends the line to `/dev/log`.
- **Each target has its own place in the ring** and is sent what follows it,
  at most 64 lines per target per round. A target that resolves late still
  gets the boot; one that can't be reached loses only what the ring
  overwrites; a restarted daemon starts at the end, so nothing goes twice.
- A datagram is at most 1023 bytes (the message 480).
- **UDP only.** TCP (RFC 6587) needs a send queue per target in RAM,
  connection and reconnect handling and framing; the ring already covers a
  receiver that is away for a while. Not done.

### NTP

An SNTP client (RFC 4330) in the daemon. `ntp.servers`: up to four
`host[:port]` (port 123), tried in turn; empty (the default) means no NTP.
`ntp.interval`: minutes between syncs (default 30). `ntp.step_ms`: the offset
above which the clock is stepped (default 128, ntpd's step threshold).

- The first sync of a boot always steps (the clock is 1970, or the restored
  guess). After that an offset above `ntp.step_ms` steps and a smaller one is
  slewed with `adjtime()` (at most 0.5 ms per second on Linux).
- One query in flight, 2 s to answer. A failed server moves on to the next at
  the next pass; a round in which none answered waits 16 s, 32 s, ... up to
  the interval (5 minutes at most until the first sync).
- A reply must come from the server's address and port to our random source
  port (a connected socket), echo the transmit timestamp we sent (whose low
  bits are random), be a server reply of version 1-4 from a synchronised
  server with stratum 1-15, non-zero timestamps, and root delay / 2 + root
  dispersion under 16 s. A kiss-o'-death moves on to the next server.
  Anything else is ignored or counts as that server failing.
- NTP timestamps are read with the era by their top bit: right from 1968 to
  2104, through the 2036 rollover.
- The state is in `/var/run/odi/time`; `odi show time` prints it:

```
clock       2026-12-16 10:04:11 UTC
state       synced
server      ntp.example:123 (192.0.2.1)
offset      +0.003125 s, stepped
last sync   2026-12-16 10:00:00 UTC, 4 min ago
next        in 25 min
```

With the clock only restored: `state       restored, not synced (saved time
...)`; with neither: `not synced: no RTC and no saved time, it started at
1970`; a failure adds `error       no reply (2 failed rounds)`.

### No RTC: what the clock says

The stick has no battery-backed clock: at power-on it is 1970. `odi init`
restores the fake-hwclock right after mounting the config partition (boot
step 4), before it loads the config and starts `omci_app`, and marks the
clock restored but not synced. RFC 5424 lines keep the nil timestamp until
the first real sync, and `odi log` marks them `~`.

`/var/config/odi.clock` holds the time in decimal seconds. It is written:

- at every orderly reboot: the reboots odi makes (the trial guard, a confirm
  rollback) save before they reboot, and busybox `reboot` and `poweroff` run
  `odi clock save` from inittab's `::shutdown` (after `odi system firmware
  install` the owner reboots that way);
- while running, at most once a day: when the clock is synced or restored,
  and the file's time is a day or more behind it (or ahead of a synced
  clock, which is corrected once);
- never from a 1970 clock, and never with the same value (the write is
  skipped). Each write is atomic (temporary file, `fsync`, `rename`).

That is one small JFFS2 write a day plus one per reboot. A time outside
2020-2100 in the file is ignored, and the restore never steps the clock back.

### DNS

NTP servers, syslog targets and SNMP trap receivers may be host names, and
`getaddrinfo()` would block the daemon's loop, so the daemon has its own
A-record client (IPv4 only).

- Resolvers: `management.dns` (up to three `IPv4[:port]`), else
  `management.gateway`.
- Each query goes out on its own UDP socket, bound to a random source port
  and connected to the resolver (the kernel drops datagrams from anyone
  else), with a random 16-bit ID. An answer must echo the ID and the
  question, be a reply to a standard query, and stay within the packet
  (compression pointers bounded, at most 16 jumps); anything else is
  ignored and the query keeps waiting.
- 2 s per attempt, each resolver up to twice; NXDOMAIN or no address ends it
  at once. Answers are cached for their TTL, clamped to 60 s .. 1 hour; when
  a refresh fails the last good address is kept; failures back off from 10 s
  to 5 minutes.
- `/etc/resolv.conf` links to `/var/run/odi/resolv.conf`, which the daemon
  writes with the resolvers on port 53, for busybox `nslookup` and `ping`.
- `odi show dns` lists the resolvers; `odi show dns <name>` resolves once
  (3 s at most), for a command or a check.

## Config model

One file, `/var/config/odi.toml` (the config partition is shared by both
banks). `odi` keeps three copies, like Cumulus `nv`:

- **startup**: `/var/config/odi.toml`, read at boot;
- **applied**: `/var/run/odi/applied.toml`, what's running now;
- **pending**: `/var/run/odi/pending.toml`, edits made with `odi set`.

Each knob has an apply class:

- **live**: applied by a direct call or `/proc` write, no traffic loss;
- **omci**: `omci_app` must restart (it drops the PON session for a few
  seconds; `odi` asks for confirmation);
- **reboot**: read only during boot. `config apply` writes these to the
  startup config at once (the running system can't change them) and lists
  them in `/var/run/odi/reboot-required`, which `odi show status` prints.

Two flags sit on top of the class: **confirm** keys can cut off management, so
`config apply` refuses them without `--confirm <time>`; **secret** keys are
masked in `config show` (unless `--reveal`) and `show omci`.

`odi config keys` prints the authoritative list with types, defaults and
classes; the example below is the v1 set.

```toml
[identity]                 # omci restart unless noted
gpon_sn = "VVVVxxxxxxxx"   # GPON_SN -> omci_app -s
ploam_password = ""        # GPON_PLOAM_PASSWD -> -p
loid = ""                  # LOID -> -l
loid_password = ""         # LOID_PASSWD -> -w
vendor_id = ""             # PON_VENDOR_ID (flash get); empty = gpon_sn's first 4
hw_serial = ""             # HW_SERIAL_NO (flash get)
onu_model = "IGD"          # GPON_ONU_MODEL
hw_version = "RTL960x"     # HW_HWVER
vendor_product_code = 15   # OMCI_VENDOR_PRODUCT_CODE
manufacturer = "Realtek"   # HW_CWMP_MANUFACTURER (flash get)
mac = "auto"               # ELAN_MAC_ADDR; "auto" = the stick's own (reboot + confirm)
mac_key = "auto"           # MAC_KEY; changes with mac, under --confirm only (secret)

[omci]
olt_mode = "generic"       # generic|huawei|zte|custom -> sw versions, OMCC version
sw_version = ["", ""]      # OMCI_SW_VER1/2; empty = from olt_mode
omcc_version = 0           # OMCC_VER; 0 = from olt_mode (0x80, 0x86, 0xa0)
tm_option = 2              # OMCI_TM_OPT
veip_slot = 255            # -slot_veip (always passed, as runomci.sh does)
mac_filter_mc = false      # -pon_mac_filter_mc
log = "off"                # off|raw|parsed|both|time|console -> -f
log_mask = "0"             # -f's mask
debug = "err"              # -d (stock OMCI_DBGLVL 0 = err)
wan_qos_queues = 1         # OMCI_WAN_QOS_QUEUE_NUM (flash get), 1-8
port_remapping = "00,01,00,00"  # PORT_REMAPPING (flash get)
fake_ok = 1                # OMCI_FAKE_OK (flash get); effect unverified
feature_options = ["bdp:00000080=3", "me:00100000=c"]  # omci_custom_opt.conf, 0-16
mib_cfg = []               # lines appended to omci_mib.cfg, 0-32
custom = { bdp = 136, rdp = 0, mcast = 0, me = 36928 }   # -cb -cr -cmc -cme

[vlan]                     # omci restart
mode = "auto"              # auto|pvid -> -iot_vt/-iot_vm
vid = 0                    # -iot_vid (pvid mode): the PON-side VID
priority = 0               # -iot_pri

[host]
sds_mode = "auto"          # stock boa's search: 1, 3, 4, 7 every 21 s without host link (boots in 0); reboot + confirm; auto|1000base-x|sgmii-mac|sgmii-force|mode2|mode5|mode6 (1, 3, 7, 2, 5, 6)
speed = "auto"             # live + confirm; auto|1000|100|10; auto = the MAC is not forced (stock)
duplex = "auto"            # auto|full|half; when another host key forces, auto = full
flow_control = "auto"      # auto|on|off; when another host key forces, auto = as the MAC has it

[management]               # live + confirm
address = "192.168.1.1/24"
vlan = 0                   # 0 = untagged on br0
gateway = ""               # optional; the DNS resolver if dns is empty
dns = []                   # live; resolvers for odi's host names, IPv4[:port]

[ssh]
port = 22                  # reboot + confirm
authorized_keys = []       # live + confirm; added to the baked-in keys; ssh-ed25519 only

[switch]                   # live
storm_control = { broadcast = 1000, unknown_unicast = 1000, unknown_multicast = 1000, multicast = 0, unit = "pps", ports = ["lan", "pon"] }
enforce_storm_control = false   # re-assert after OMCI changes it (Calix)
max_frame = 1536           # rtk_switch_maxPktLenByPort_set on ports 0 and 2
aging = 0                  # MAC ageing in seconds; 0 = the chip's own
learning_limit = 0         # live + confirm; MACs learned on the LAN port; 0 = no limit
learning_limit_action = "drop"   # live + confirm; forward | drop | trap, once at the limit
flush_on_link_down = "chip"      # chip | on | off: flush the LAN port's MACs on link down
enforce_mac_table = false  # odi daemon re-asserts the four above after OMCI changes them (2C3)

[pon]
cdr_reset = true           # live; odi daemon
link_drop = { enable = false, grace = 10, hold_down = 30 }   # live; host link down while GPON is down
recovery = { enable = false, stall = 300, max_backoff = 3600 }  # live; a stuck O2..O4 restarts omci_app, then resets the PON

[snmp]                     # live; odi daemon
enable = false             # needs community
community = ""             # secret
listen = ""                # empty = all addresses
port = 161
allowed_sources = []       # addresses or a.b.c.d/n; empty = any
sys_name = ""
sys_location = ""
sys_contact = ""
trap_receivers = []        # "host" or "host:port" (162), a name or IPv4, up to 4
trap_repeat = 300          # s between repeats of a still-active trap; 0 = never
rx_power_low = ""          # dBm, e.g. "-28"; empty = no rxPowerLow

[log]                      # live; odi daemon
ring_kb = 16               # the log ring in RAM: 4, 8, 16, 32 or 64 KiB
targets = []               # remote syslog over UDP: host[:port], 514 if not given
format = "rfc5424"         # rfc5424|rfc3164
level = "info"             # the least severe level sent
hostname = ""              # HOSTNAME; empty = "odi"

[ntp]                      # live; odi daemon
servers = []               # host[:port]; empty = no NTP
interval = 30              # minutes between syncs
step_ms = 128              # step above this offset, slew below

[metrics]                  # live; odi daemon
enable = false             # Prometheus /metrics, plain HTTP
listen = ""                # empty = all addresses
port = 9100
allowed_sources = []       # addresses or a.b.c.d/n; empty = any

[system]
watchdog = true            # reboot
trial_timeout = 180        # reboot; a trial boot of a new bank must be healthy within this (60-3600 s)
trial_omci = true          # reboot; omci_app running counts towards healthy
```

How `odi` implements the model (decisions taken while building it):

- `odi set` and `odi unset` edit `pending.toml`, starting from a copy of the
  applied config; `config apply` with no pending file says "nothing to apply".
- `config save` copies applied to startup. Writes go to a temporary file,
  `fsync`, `rename`, `fsync` of the directory, and are skipped when the
  content is unchanged, so repeated saves don't wear the flash.
- Keys `odi` doesn't know are kept and written back (`config show` lists them
  as comments), so an older bank never drops a newer bank's settings.
- A bad file fails with its path and line (`pending.toml:1: floats are not
  supported`); the TOML subset is tables, dotted keys, strings, integers,
  booleans, string arrays and inline tables.
- Storm control uses one shared meter per distinct rate, counted down from the
  last meter (`deviceInfo_get`'s count − 1), sets the global
  `stormControlEnable` bytes with a read-modify-write, then each port's meter
  index and enable.
- `management.*` replaces the RG LAN interfaces and sets `br0`'s VLAN and
  address at once.

The rendered `flash get` answers are exactly the keys listed in
[the mib store](#the-vendor-mib-store-bypassed); anything else returns the
vendor's failure string.

### Knob catalogue

Mined from `config_default.xml`, `configd`'s key table, `runomci.sh` and the
calls above. v1 = exposed in the first release.

| Knob | Stock key / path | Maps to | Apply | v1 |
|---|---|---|---|---|
| `identity.gpon_sn` | `GPON_SN` | `omci_app -s`, `flash get` | omci | yes |
| `identity.ploam_password` | `GPON_PLOAM_PASSWD` | `-p` | omci | yes |
| `identity.loid`, `loid_password` | `LOID`, `LOID_PASSWD` | `-l`, `-w` | omci | yes |
| `identity.vendor_id` | `PON_VENDOR_ID` | `flash get` | omci | yes |
| `identity.hw_serial` | `HW_SERIAL_NO` | `flash get` (hsq plugin) | omci | yes |
| `identity.onu_model` | `GPON_ONU_MODEL` | `flash get` | omci | yes |
| `identity.hw_version` | `HW_HWVER` | `flash get` | omci | yes |
| `identity.vendor_product_code` | `OMCI_VENDOR_PRODUCT_CODE` | `flash get` | omci | yes |
| `identity.mac`, `mac_key` | `ELAN_MAC_ADDR`, `MAC_KEY` | `flash get`; `br0` MAC | reboot + confirm | yes, guarded |
| `omci.olt_mode` | `OMCI_OLT_MODE` | sw version + OMCC tables | omci | yes |
| `omci.sw_version` | `OMCI_SW_VER1/2` | `flash get` | omci | yes |
| `omci.omcc_version` | `OMCC_VER` | `flash get` | omci | yes |
| `omci.tm_option` | `OMCI_TM_OPT` | `flash get` | omci | yes |
| `omci.custom.*` | `OMCI_CUSTOM_BDP/RDP/MCAST/ME` | `-cb -cr -cmc -cme` | omci | yes |
| `omci.veip_slot` | `OMCI_VEIP_SLOT_ID` | `-slot_veip` | omci | yes |
| `omci.mac_filter_mc` | `igmp_gpon.conf` `gponMacFilterMc` | `-pon_mac_filter_mc` | omci | yes |
| `identity.manufacturer` | `HW_CWMP_MANUFACTURER` | `flash get` (hsq plugin) | omci | yes |
| `omci.wan_qos_queues` | `OMCI_WAN_QOS_QUEUE_NUM` | `flash get` | omci | yes |
| `omci.port_remapping` | `PORT_REMAPPING` | `flash get` | omci | yes |
| `omci.fake_ok` | `OMCI_FAKE_OK` | `flash get` | omci | yes |
| `omci.feature_options` | `omci_custom_opt.conf` | rendered to `/var/config` | omci | yes |
| `omci.mib_cfg` | `omci_mib.cfg` | appended to the image's file in `/var/config` | omci | yes |
| `omci.tr069` | `DUAL_MGMT_MODE` | `-m`, `rtk_tr142.ko` | omci | no |
| `omci.log`, `log_mask`, `debug` | `OMCI_LOGFILE(_MASK)`, `OMCI_DBGLVL` | `-f`, `-d` | omci | yes |
| `vlan.mode`, `vid`, `priority` | `VLAN_CFG_TYPE`, `VLAN_MANU_MODE`, `VLAN_MANU_TAG_VID/PRI` | `-iot_*` | omci | yes |
| `host.sds_mode` | `LAN_SDS_MODE`; `auto` is stock `boa`'s host search | `/proc/lan_sds/lan_sds_cfg`; `auto`: `odi daemon` with `rtk_port_link_get` | reboot + confirm | yes |
| `host.speed`, `duplex`, `flow_control` | (`SW_PORT_TBL`) | `rtk_port_macForceAbility_set`, `macForceAbilityState_set` on port 0 | live + confirm | yes |
| `management.address` | `LAN_IP_ADDR`, `LAN_SUBNET` | `br0`; the RG LAN interface | live + confirm | yes |
| `management.vlan` | `LAN_VLAN_ID1` | `br0.<vid>`; the RG LAN interface's VLAN | live + confirm | yes |
| `management.extra_addresses` | `LAN_IP_ADDR2`, `LAN_SUBNET2` (`LAN_ENABLE_IP2`) | untagged aliases `br0:0`..`br0:3`; an RG LAN interface each | live + confirm | yes |
| `management.dns` | — | odi's DNS client, `/etc/resolv.conf` | live | yes |
| `log.ring_kb`, `targets`, `format`, `level`, `hostname` | (`syslogd -C64`) | `odi daemon` | live | yes |
| `ntp.servers`, `interval`, `step_ms` | `NTP_*` (stock never ran it on this image) | `odi daemon` | live | yes |
| `switch.storm_control` | (`Init_rg_api` defaults) | shared meter, `stormControlEnable`, per-port calls | live | yes |
| `switch.enforce_storm_control` | (`rc.local` loop today) | `odi daemon` | live | yes |
| `switch.max_frame` | `MTU` | `rtk_switch_maxPktLenByPort_set` | live | yes |
| — (fixed) | (`startup`: ip-mcast lookup-miss flood-in-vlan) | `odi init`, `rtk_l2_portLookupMissAction_set` on ports 2 and 0 | boot | fixed |
| `switch.aging` | (`BR_AGEING_TIME` is `br0`'s, not the switch's) | `rtk_l2_aging_set` | live | yes |
| `switch.learning_limit`, `learning_limit_action` | — | `rtk_l2_portLimitLearningCnt(Action)_set` on port 0 | live + confirm | yes |
| `switch.flush_on_link_down` | — | `rtk_l2_flushLinkDownPortAddrEnable_set` | live | yes |
| `switch.enforce_mac_table` | — (the 2C3's `pf_rtk.ko` writes the OLT's ageing and limit) | `odi daemon` | live | yes |
| — (dropped) | — | port rate limits not offered: shaping belongs at the ISP or the router | — | no |
| `rg.*` rate limits | — | `/proc/rg/*` | live | no |
| — (dropped) | `/proc/rg/igmpSnooping`, `mcast_protocol`, 2C3 `igmpd` | not offered: IPTV is not supported, and the stick has one host port | — | no |
| `pon.cdr_reset` | (`pondetect`) | `odi daemon` | live | yes |
| `pon.link_drop.*` | — | `odi daemon`, `rtk_port_adminEnable_set` | live | yes |
| `pon.recovery.*` | — | `odi daemon`, `rtk_gpon_deActivate`, OMCI MIB reset, `rtk_gpon_activate` | live | yes |
| `snmp.*` | — | `odi daemon` | live | yes |
| `metrics.*` | — | `odi daemon` | live | yes |
| — (fixed) | `PON_LED_SPEC` (`startup`: `rtk_pon_led_SpecType_set`) | no key; `odi init` makes stock's write with its default, 0 | boot | fixed |
| — (dropped) | `LBD_*` | not offered: a loop can only form on the host side of the one host link, where the host's STP handles it | — | no |
| `system.watchdog` | (`rc34`) | `/proc/watchdog/watchdog_flag` | reboot | yes |
| `system.trial_timeout`, `trial_omci` | — | the trial guard | reboot | yes |
| `ssh.port` | — | dropbear | reboot + confirm | yes |
| `ssh.authorized_keys` | — | dropbear | live + confirm | yes |
| `PON_MODE`, `PON_DETECT_ENABLE`, `FIBER_MODE` | | always GPON, detection off | — | fixed |
| `DEVICE_TYPE` | | always bridge | — | fixed |

Not exposed at all: everything WAN, DHCP, a DNS service (odi only resolves
its own host names), PPP, NAT, firewall, Wi-Fi, VoIP, TR-069 ACS, web users,
EPON.

## CLI

Every command and key, generated from `odi` itself:
[odi-reference.md](odi-reference.md).

```
odi show [status|system|identity|pon|optics|omci|time]
odi show counters [lan|pon] [--all] [--clear]
odi show dns [<name>]               # the resolvers; resolve a name once
odi log [-f] [-n <lines>]           # the log ring
odi set <key> <value>...            # edit pending; several values for a list; values are literal (-15), an optional -- is dropped
odi unset <key>                     # back to the default, in pending
odi config diff [applied|startup]   # what pending (or applied) changes
odi config apply [--confirm <time>]
odi config confirm                  # keep what the last apply --confirm did
odi config rollback                 # undo the last apply --confirm now
odi config save                     # applied -> startup (odi.toml)
odi config show [pending|applied|startup] [--all] [--reveal]
odi config keys                     # every key with type, default and class
odi config boot                     # run by init: settles a confirm across a reboot
odi config tick                     # one check of a pending confirm
odi probe [-v]                      # read-only RTDRV layout check
odi version                         # odi's version and the image's manifest
odi import                          # lastgood*.xml -> pending config
odi system firmware install --manifest <rootfs.bin.manifest> [<image>]   # stdin if no file
odi system firmware install --commit
odi system firmware status
odi system safe-mode [off]          # the boot-loop count; off: the next boot is normal
odi system backup [<file>]          # odi.toml, identity, host key, stock XML
odi system restore [<file>] [--force] [--confirm <time>]
odi init | daemon | sshd            # run by the image's init
odi clock save                      # inittab at shutdown: the fake-hwclock
flash get|set|all|default ...       # as /bin/flash: the shim
```

`show` and `probe` never exec anything and never write: `status` is
`ponStatus_get`, alarms, link, serial, optics, the SerDes mode, whether the
host port's MAC is forced (and to what), the management
address, `omci_app`'s pid, the bank variables from the U-Boot environment and
any pending confirm or reboot. `counters` reads the port MIB with
`rtk_stat_port_get` (`--clear` is the one exception: it resets the port's
counters). `omci` shows `omci_app`'s argument list as `odi` would build it,
secrets masked. `optics` decodes the SFF-8472 words; see the
[temperature note](#how-the-userland-reaches-the-hardware). Every value read
through RTDRV is tagged `[unverified]` until its layout is proven.

`config apply` takes pending to applied. Live keys go to the hardware
directly. Reboot keys, the omci, identity and vlan keys among them, are
written to the startup config (and `omci_app`'s files) and listed as needing
a reboot, as stock reads them at boot and never restarts `omci_app`. A
rollback also puts back the list of keys waiting for a reboot.

`apply --confirm <time>` (30s to 24h; `s`, `m`, `h` suffixes) saves the
applied config, and the startup config if reboot keys change, as the rollback
point, applies, and starts a timer: a detached child that runs
`odi config tick` every 5 seconds, unless `odi daemon` runs, which does it.
Without `odi config confirm` before the deadline, `odi` restores the rollback
point through the same backends. For a reboot-class change it also writes a
marker to `/var/config/odi.confirm`, the only flash write the confirm makes;
the next boot (`odi config boot`) is the trial, and if that trial isn't
confirmed in time, or the stick boots again first, `odi` restores the old
`odi.toml` and reboots. If a backend fails during an `apply --confirm`, it
rolls back at once. `config save` is refused while a confirm is pending.
`odi` requires `--confirm` whenever a change could cut off management, which
covers the lockout traps in [AGENTS.md](../AGENTS.md#lockout-traps):

| Trap | Guard |
|---|---|
| VLAN filtering enabled while port 0's PVID is 0 | `odi` never enables VLAN filtering on its own; `vlan.mode=pvid` without a `vid` fails validation |
| A `LAN_SDS_MODE` the host can't link with | the default is `auto`, which keeps searching; any change to `host.sds_mode` needs `--confirm <time>` and is reboot-class: the old mode comes back on the following boot if nobody confirms (replaces `sds_confirm` in `rc.local`). Forced 2.5G (4) is not offered on its own |
| `ELAN_MAC_ADDR` without a matching `MAC_KEY` | `identity.mac` and `mac_key` are editable but must change together (both `auto` or both set), only with `--confirm`; in the trial boot, if `omci_app` is gone at three checks in a row (it exits on `mac_check fail`), `odi` restores the old startup config and reboots |
| Management address or VLAN, SSH keys | live + confirm |
| SSH port | reboot + confirm |

`nv` in the image is a link to `odi`. It passes everything to the real
`/bin/nv.real`, except `setenv` of `sw_active`, `sw_commit`, `sw_tryactive`
and `sw_commit_later`, which it refuses and logs to the kernel log
([OMCI hazards](#omci-hazards)).

## SNMP and events

The stick fails loudly. The host it sits in can read the optics over the SFP
I²C bus ([DOM to the host](#dom-to-the-host)), but nothing outside the stick
sees the GPON side: the ONU state, the PON alarms, whether the OMCI stack
runs. `odi daemon` watches them every second, turns every failure and
recovery into an event that goes to the log and, with `[snmp]` set up, to
SNMPv2c trap receivers, and answers SNMPv2c read requests for the same
state. It all runs inside the daemon: no extra process, no thread, no exec.

### Events

| Event (trap) | Raised | Cleared (trap) | Repeated |
|---|---|---|---|
| `odiGponDown` | the ONU leaves O5; or has not reached O5 180 s after the daemon started (about 3 minutes from power-up to a working WAN) | back in O5 (`odiGponUp`) | yes |
| `odiAlarmRaised` | a PON alarm (LOS, LOF, LOM, SF, SD, TX too long, TX mismatch: `rtk_gpon_alarmStatus_get`) is raised; `odiEventAlarm` says which | `odiAlarmCleared` | yes |
| `odiOmciAppDown` | `omci_app` is gone at a check (every 5 s, while `identity.gpon_sn` is set and not in a MAC trial) | running again, or a new pid between two checks (`odiOmciAppUp`) | yes |
| `odiRxPowerLow` | RX power below `snmp.rx_power_low` | 1 dB above it (`odiRxPowerNormal`) | yes |
| `odiHostLinkDown` | the [host link drop](#host-link-drop) takes the link down; sent just before | `odiHostLinkRestored`, 5 s after the link is back so the host can receive it | no |
| `odiPonRecovery` | a [PON stall recovery](#pon-stall-recovery) action, just after it; `odiEventAction` says which, `odiEventAttempt` counts them in this stall | — | no |
| `odiConfigRollback` | a `config apply --confirm` was rolled back (the deadline, or `odi config rollback`) | — | no |
| `odiSafeMode` | the stick booted in [safe mode](#safe-mode) (`odiSafeModeActive.0` true) | only by a reboot | yes |
| `coldStart` | the daemon (the agent) started | — | no |

A condition that is still active is reported again every `snmp.trap_repeat`
seconds (default 300) with `odiEventRepeat` counting up, so one lost UDP
datagram doesn't hide an outage. A value that can't be read leaves its
condition as it was: a failed read is never a recovery. Dying gasp, rogue
ONU and PLOAM disable have no RTDRV status call among the ones decoded;
TX too long is the rogue symptom the alarm call has.

TX too long and TX mismatch are the GPON MAC's checks of the transmitter's
signal detect against the bursts the OLT granted (`diag gpon get
rogue-sd-cnt` counts them as `SD too long` and `SD mismatch`). They stay on
the ONU: `omci_app` (`libomci_mib.so` `gpon_alarm_handler`) turns only the
driver's SF and SD alarms into ANI-G alarms for the OLT and drops the rest.
`rtk_gpon_alarmStatus_get` reads the driver's alarm state, which the driver
raises and clears itself (it hands `omci_app` both events); reading does
not clear it, and `librtk` has no call that does. Whether the driver
clears these two once the bursts are right again, or only when the PON is
deactivated, is in the kernel's GPON driver, which isn't in the dumps.
`omci_app` deactivates and re-activates the PON as it starts
(`OMCI_Init`: `omci_wrapper_activateGpon(0)`, serial number and password,
`activateGpon(1)`), so a `config apply` that restarts it re-ranges the ONU
(O5, O3, O5 again within a few seconds); its `SIGTERM` handler does not
deactivate, so the ONU stays in O5 without an OMCI stack until the new
one starts.

Every event is one log line ([Logging and time](#logging-and-time);
facility daemon, severity crit for a failure, err for an alarm, notice for
a recovery) through `odi_log`: in the log ring and sent to `log.targets`,
with the event's name as MSGID, `<name>@1187710599` as SD-ID and its data
as SD parameters,
e.g. `<26>1 2026-12-16T10:00:00.004211Z odi odi 412 gponDown
[gponDown@1187710599 state="1" since="0"] GPON down: the ONU is in O1, not O5`.

**Todo**: a trial boot the [trial guard](#the-trial-guard) rolls back reboots
into the committed bank before anything can be sent, and its state is in
RAM: reporting it after the reboot needs a marker on flash.

### The agent

SNMPv2c only, read-only: GetRequest, GetNextRequest and GetBulkRequest are
answered, a SetRequest gets `noAccess`, and SNMPv1/v3, a wrong community or
a source outside `snmp.allowed_sources` get no answer at all. It is off
until `snmp.enable = true` and a `snmp.community` are set; every `[snmp]`
key applies live (the socket is reopened when `listen` or `port` change).
Traps go from the agent's socket to each of `snmp.trap_receivers`. A
receiver given as a name is looked up in the background (see [DNS](#dns))
and kept for the answer's TTL; a failed send asks again at the next trap.
The `coldStart` sent at start waits for a name still being looked up, as
it is the reboot signal; it is dropped if the name does not resolve.
Other traps are not held: until a name resolves its traps are dropped, and
a `trapReceiver` warning in the log names it and the reason (once per
reason, with a notice when it resolves again).

The objects are a static table sorted by OID: the discovery scalars of the
SNMPv2-MIB system group (`sysDescr`, `sysObjectID`, `sysUpTime`, which is
the daemon's uptime, `sysContact`, `sysName`, `sysLocation`) and
[`fw/odi/mib/ODI-MIB.txt`](../fw/odi/mib/ODI-MIB.txt):

| Group | Objects |
|---|---|
| `odiGpon` | ONU state (O1–O7), seconds in it, `sysUpTime` of the last change, the 7 alarms, OLT mode, `identity.gpon_sn`, signal detect and sync, PON port octets in and out (Counter64), the PON stall recovery state and its action count |
| `odiOptics` | temperature, voltage, bias, TX and RX power, the SFF-8472 words of `rtk_ponmac_transceiver_get` as the module reports them (the vendor's `diag` invents its temperature with `rand()`; this one is the module's word) |
| `odiSystem` | odi version, stock base (`/etc/version`'s first word), running and committed bank, trial boot, daemon uptime, `omci_app` running and its restarts, `config apply --confirm` state, the last config event (applied, confirmed, rolled back) and its time, host link dropped |

Requests are answered from the snapshot the daemon takes every pass, so a
walk costs no hardware access except the two octet counters, read when
asked. `odiGponSerial` hands the GPON serial to anyone with the community;
`sysName` and the metrics labels never carry it; a value that couldn't be read has no instance (GetNext skips it).
The committed bank comes from the U-Boot environment, mapped for the read
at start and every 5 minutes and unmapped again. The parser is strict:
definite lengths of at most 2 bytes, integers that fit their type, OIDs of
at most 32 arcs, at most 16 varbinds, nothing after the message;
GetBulk max-repetitions is capped at 64 and the response at 1472 bytes.

The enterprise arc is **1.3.6.1.4.1.1187710599**. It is an unregistered
private number, not an IANA Private Enterprise Number: a random value far
above the assigned range, chosen so that a collision is practically
impossible. It is below 2^31 because net-snmp's MIB parser (5.9.4)
sign-extends larger sub-identifiers, so `snmpwalk`, `snmptrapd` and tools
built on net-snmp could not resolve ODI-MIB names. One constant, `ODI_PEN`
in `fw/odi/src/snmp_mib.h`, and the MIB.

Cost: 29 KB of MIPS code (the stripped binary grows from 220,000 to
249,560 bytes: text +27 KB, `.data` +0.9 KB) and 7 KB of `.bss`: 1.5 KB of
datagram buffers, 2.8 KB of parsed request, 3 KB of state. A host build
answering walks has 20 KB more anonymous memory than one without the agent.

### Host link drop

Off by default. With `pon.link_drop.enable = true`, once the ONU has been
out of O5 for `grace` seconds (10) the daemon takes the SFP host link down,
so a router with a backup WAN fails over at once instead of waiting for a
timeout; it comes back when the ONU is in O5 again. `hold_down` (30 s) is
the least time between two changes, so a flapping ONU doesn't flap the
host link.

- The mechanism is `rtk_port_adminEnable_set(0, 0)`: one sockopt, the
  switch SDK's own port disable, undone with `(0, 1)`. Rewriting
  `/proc/lan_sds/lan_sds_cfg` was not used: the mode is applied at boot
  and a wrong mode is a lockout trap. **Unverified**: that the host sees
  the link go down (and not only traffic stop) on a SerDes port; see
  [Testing on a stick](#snmp-traps-and-the-host-link-drop).
- The management address is reached over the same link, so management is
  gone while the link is down, by design. The drop only happens once O5
  was reached since the daemon started: a stick that never gets to O5 (a
  wrong serial, a new install) stays reachable, and so does one that is
  power-cycled during an outage.
- `odiHostLinkDown` is sent before the link goes down; recoveries during
  the outage can't leave, so `odiHostLinkRestored` follows 5 s after the
  link is back, with the current ONU state.
- A daemon that stops brings the link up; a daemon that starts finds it
  down (it died while down) and brings it up.

### PON stall recovery

An ONU that ranges but never gets to O5 (stuck in O2, O3 or O4 with
`omci_app` running) is the failure the [`omci_app` restart](#odi-daemon)
doesn't catch: nothing has died, and short of a power cycle nothing
else gets the ONU going again. With `pon.recovery.enable` (off by default until a stick has tried it), once the ONU has
been in O2..O4 for `stall` seconds without a break the daemon escalates:

1. restart `omci_app` (the same restart as when it dies; its exit and
   start are not reported as `odiOmciAppDown`/`odiOmciAppUp`, the
   recovery trap says it);
2. if the ONU is still stuck after the wait, reset the PON the way the
   stock `boa` does when the serial or password changes (2IY3 `boa`
   0x41a33c): `rtk_gpon_deActivate`, then an OMCI MIB reset, then
   `rtk_gpon_activate(O1)`. `boa` runs `omcicli mib reset` for the MIB
   reset; `odi` sends the same message itself: `omcicli` hands
   `OMCI_SendMsg` (`libomci_api.so`) command 32, type 4, priority 2, which
   `msgsnd`s it to `omci_app`'s SysV queue (key 0x800), and `omci_app`
   answers with `OMCI_MibReset_Cmd` (`omci_wrapper_resetMib`, then
   `OMCI_ResetMib`). Restarting `omci_app` would not do: its start runs
   neither;
3. then alternately `omci_app` and the PON again.

The wait before the first action is `stall` and doubles after each action
up to `max_backoff` (3600 s), so a fibre that is cut for a day costs one
action an hour, not a storm. Only O5 ends an episode: it logs the recovery
(after actions) and resets the attempt count and the backoff. O1, O6 and
O7 are the fibre's or the OLT's problem (and the
[link drop's](#host-link-drop)): no action is taken there, the stall timer
starts again on the next O2..O4, and the backoff of an episode with
actions carries on. Each action is an `odiPonRecovery` trap and an event in the log
(`ponRecovery`, severity err, `[ponRecovery@1187710599 action attempt state next]`).

Nothing is done while a recovery could hurt: not while `identity.gpon_sn`
is empty, not during a MAC trial (`config apply --confirm`), not while the
[trial guard](#the-trial-guard) is armed (a trial boot proves itself with
an untouched PON), and not when `omci_app` isn't running (the plain restart
handles that). `odi show pon` shows the state on its `recovery` line:
`idle`, `stalled` (counting towards `stall`), `recovering` (actions taken,
the attempt, the last action and the time to the next), `blocked` or
`disabled`, and the action count since the daemon started; SNMP has the
same as `odiGponRecoveryState` and `odiGponRecoveryActions`.

The default `stall` of 300 s is from the stock image: a stick goes from
power-up to O5 in about 3 minutes (the 180 s grace of `odiGponDown`), and
an OLT that is ranging many ONUs at once can take longer, so 5 minutes in
O2..O4 is well past a normal start. **Unverified**: that the PON reset
gets a stuck ONU going again (the sequence is the vendor's, from `boa`;
no stuck ONU was available to try it), hence off by default; see
[Testing on a stick](#pon-stall-recovery-and-metrics).

### Prometheus /metrics

`odi daemon` can serve Prometheus' text exposition format (version 0.0.4)
on plain HTTP: `metrics.enable = true`, port `metrics.port` (9100) on
`metrics.listen` (empty = all), and only to `metrics.allowed_sources`
(empty = any). Off by default. It reads the same snapshot as SNMP, from
the same loop: no extra process, no thread.

| Metric | Type | From |
|---|---|---|
| `odi_info{version,stock_base}` | gauge (1) | odi's version and the stock release it is built on |
| `odi_gpon_state`, `odi_gpon_state_seconds` | gauge | ONU state 1..7 (O1–O7) and the seconds in it |
| `odi_gpon_alarm{alarm}` | gauge | the 7 PON alarms, 0 or 1 |
| `odi_gpon_signal_detect`, `odi_gpon_sync` | gauge | the PON link |
| `odi_gpon_receive_bytes_total`, `odi_gpon_transmit_bytes_total` | counter | PON port octets |
| `odi_gpon_recovery_state`, `odi_gpon_recovery_actions_total` | gauge, counter | [PON stall recovery](#pon-stall-recovery) |
| `odi_optics_temperature_celsius`, `_voltage_volts`, `_bias_amperes`, `_tx_power_dbm`, `_rx_power_dbm` | gauge | the optics, in base units |
| `odi_omci_app_up`, `odi_omci_app_restarts_total` | gauge, counter | `omci_app` |
| `odi_firmware_bank{bank="running"\|"committed"}`, `odi_host_link_dropped`, `odi_config_rollbacks_total`, `odi_daemon_uptime_seconds` | gauge, counter | odi |

A value that couldn't be read is left out, as in SNMP. The listener is
non-blocking and serves one connection at a time, with 3 s for the request
and the answer; others wait in the kernel's backlog. The request is
untrusted and parsed strictly: the head must fit in 1024 bytes (else 431),
lines end in CR LF, no NUL, at most 32 headers, no `Transfer-Encoding`, a
`Content-Length` only if it is 0, nothing after the head (400); then
HTTP/1.0 or 1.1 (505), `GET` (405, with `Allow: GET`) and `/metrics`
(404). Every answer closes the connection. The parser is a pure function,
fuzzed (`fw/odi/fuzz/fuzz_metrics.c`), and checked against `promtool` and
a Prometheus server in `fw/odi/tests/metrics-interop.sh`.

### DOM to the host

The host reads the stick's diagnostics (SFF-8472 A2h: temperature, voltage,
bias, TX and RX power) over the SFP I²C bus. The kernel keeps them fresh:
the stock image runs no userland program that writes them. `sfpapp` (4 KB)
only registers a packet redirect for setting the LOID and `flash default
cs` in-band (its strings are the `flash set LOID`, `omcicli` and `flash
default` commands and nothing about DDM); the only scripted access to
`/proc/lan_sds` is `runlansds.sh` writing `lan_sds_cfg` and `sfp_app`;
`europa_drv.ko`, the one module with "Update DDMI A2" code, drives a laser
chip the 2IY3 doesn't load. What is left is the `sfp_main` kernel thread
(SFP DDM emulation), which runs without any of them. So the daemon writes
nothing for the host. `odi init` still writes `sfp_app` 1, as stock does: no
userland binary reads it, so what the kernel does with it is not in the
dumps, and the image leaves it as stock leaves it. The check is in
[Testing on a stick](#snmp-traps-and-the-host-link-drop).

## Safe mode

A config that breaks the boot every time (a key that hangs a driver, a
management address nobody can reach, `omci_app` taking the stick down) must
not need the serial console to undo.

- `/var/config/odi.boots` counts the boots in a row that were not
  healthy. `odi init` adds one as soon as the config partition is mounted,
  before anything that could hang; `odi daemon` sets it back to 0 once it
  has run 120 s with something listening on `ssh.port`. A boot that ends
  sooner, or never gets SSH up, stays counted, whatever ended it (the
  watchdog, a panic, a power cycle by someone giving up).
- After `system.safe_mode.boots` such boots (**3** by default; 0 = never,
  the boots are still counted and shown; when `odi.toml` does not parse,
  3), `odi init` runs in safe mode: `odi.toml` is not used; the stick runs on the built-in defaults, so management is on
  `192.168.1.1/24` untagged with only the SSH keys baked into the image,
  and **`omci_app` is not started** (the identity is in `odi.toml`, and
  `omci_app` with a wrong serial is no use; started on defaults it would
  also be one more thing that can crash). Only `[log]` and `[snmp]` are
  taken from `odi.toml`, when they are valid, so the alarm reaches the
  syslog server and the trap receivers.
- Loud: `odi init` prints `SAFE MODE: 3 boots in a row were not healthy
  ...` at kernel level crit; the daemon logs it at alert and sends
  `odiSafeMode` (repeated every `snmp.trap_repeat` s); `odi show status`
  starts with a `SAFE MODE` line, and `odi show system` says why, the count
  and the banks.
- The config commands still work, on `odi.toml`: `odi set` edits a pending
  copy of it, `odi config show pending|startup` and `config diff` show it,
  `odi config save` writes it. `config apply` is refused (the running
  config is the defaults on purpose).
- `odi system safe-mode off` sets the count to 0: the next boot uses
  `odi.toml` again. A healthy boot in safe mode does not clear the count,
  or a broken config would loop again.
- With the config partition not mounted there is nothing to count: the
  stick runs on defaults anyway.

### Backup and restore

`odi system backup [<file>]` puts what makes this stick this ONU into one
file: `odi.toml` (with the GPON serial, PLOAM password, LOID,
`identity.mac` and `mac_key`), the SSH host key, and the stock
`lastgood_hs.xml` and `lastgood.xml` (factory MAC and hardware identity).
The archive is text framing around the files: `odi-backup 1`, a `created`
line with the time and odi version, a `file <name> <bytes> <md5>` line
before each file, and `end <md5>` over everything before it. It holds
secrets: written mode 600, never to a terminal (`ssh root@stick odi system
backup > stick.odibk`).

`odi system restore [<file>] [--force] [--confirm <time>]`:

1. Checks everything before it writes anything: format and version, names
   from the fixed list (anything else is refused), sizes, every file's MD5
   and the archive's, and that the `odi.toml` in it parses and validates.
   The files are staged in `/var/run/odi/restore` and removed afterwards.
2. Shows each file (`replaced`, `the same`, `not in the backup`) and the
   settings that change, and asks; `--force` skips the question, and a
   backup on stdin needs it.
3. Writes the host key and the XML, then hands the config to `config
   apply`: settings that can cut off management, `identity.mac` and
   `mac_key` among them (both together), need `--confirm <time>` as in any
   apply, and roll back if not confirmed. With nothing waiting for
   confirmation the restored config is saved to `odi.toml`.

In safe mode a restore writes `odi.toml` for the next normal boot (and
refuses a MAC change: the confirm guard needs a normal boot).

## OMCI hazards

`omci_app` can change things outside its own process when the OLT asks:

- **Software download**: it writes the image to `/tmp/img.tar` and runs
  `/etc/scripts/fwu_starter.sh`, which runs the `fwu.sh` inside it. The new
  image ships a `fwu_starter.sh` that logs and fails, so the OLT always sees a
  failed download. There is no setting to allow it (decided).
- **Activate / commit image**: it runs `/bin/nv setenv` on `sw_active`,
  `sw_commit`, `sw_tryactive` and reboots. An OLT commit would make the stock
  bank permanent. The real `nv` moves to `/bin/nv.real`; `/bin/nv` is `odi`,
  which passes everything else through and always refuses those writes (the
  OLT's activate and commit fail). Only `odi system firmware install` changes
  banks, and it calls `nv.real` itself.
- **MIB reset to defaults**: the hsq plugin runs `flash default cs|hs`; the shim
  refuses it.
- **UNI set to bridged**: the PPTP UNI handler runs `brctl delif br0
  eth0.2` and writes `/proc/rg/hybrid_pptp_portmask`, which cuts
  management; `odi daemon` adds the port back within a second
  ([management pins](#management-pins)).
- **Reboot**: `omci_app` reboots on the OLT's request and writes
  `/proc/load_reboot`. That's legitimate and stays.

## Firmware upgrade

`odi system firmware install --manifest <rootfs.bin.manifest> [<image>]`
does what [tools/flash-inactive-bank.sh](../tools/flash-inactive-bank.sh)
does, without the script and without a copy in RAM, for images
`fw/build-image.sh` built:

```sh
ssh root@<stick> 'cat > /var/tmp/rootfs.manifest' < rootfs.bin.manifest
ssh root@<stick> 'odi system firmware install --manifest /var/tmp/rootfs.manifest' < rootfs.bin
```

**Manifests.** Every image carries `/etc/odi/manifest`, and the build writes
a sidecar `<rootfs.bin>.manifest` next to it:

```
# odi image manifest (fw/scripts/assemble-rootfs.sh)
device = "dfp-34x-2iy3"
version = "<fw/VERSION>+g<12 hex digits>"  # e.g. 0.1.0+g411080a1b2c3
commit = "<40 hex digits>"
build_time = <SOURCE_DATE_EPOCH: the commit's time>
payload_sha256 = "<sha256 of the tree>"
image_size = 1417216                  # sidecar only, from here on
image_sha256 = "<sha256 of rootfs.bin>"
partition_size = 2572288
padded_md5 = "<md5 of the image padded with 0xff to the partition>"
```

`payload_sha256` covers every file, directory and link in the image except
the manifest itself, in a canonical listing
([fw/scripts/payload-sha256.py](../fw/scripts/payload-sha256.py));
`check-image.sh` recomputes it, and checks the sidecar against the image.
`odi version` prints the running image's manifest. The installer reads the
sidecar: an image without one, or for another device, is refused, so
`odi` installs only images built here.

1. The sidecar must parse, carry every key with a well-formed value, name
   this device (`dfp-34x-2iy3`) and the partition size it was built for;
   otherwise nothing is written. Keys a newer build adds are ignored.
2. The banks come from `/proc/mtd` (`k0`, `r0`, `k1`, `r1`) and the running
   one from `root=31:<N>` on the kernel command line.
3. If `sw_tryactive` is already 0 or 1 (a trial armed by `odi`, or by an
   OLT before `odi`), it refuses: reboot into that trial first.
4. The image (stdin, or the file) is streamed into the inactive rootfs MTD
   one erase block at a time, padded with `0xff`; the rest of the partition is
   erased; the image's size must equal `image_size` and the partition's MD5
   `padded_md5`, which binds the sidecar to these bytes. An image larger
   than the partition stops it.
5. The running kernel is copied to the inactive kernel MTD and checked (the
   kernel must match the rootfs's modules).
6. `nv.real setenv sw_tryactive <bank>`: the next boot tries the new bank
   once; a power cycle after that returns to the committed bank.

Any failure before step 6 leaves the boot settings alone ("bank N is not
usable now"). After the trial boot works, `odi system firmware install
--commit` sets `sw_commit` to the running bank (nothing to do if it already
is). `odi system firmware status` prints the running bank, the variables,
whether this boot is a trial and the guard's state. `sw_version0/1` are
what the OLT is told (decision 30), not what runs: odi never updates
them, so they can name an older stock release than the stock base.
Nothing else may touch the bank variables: not the OLT, not `nv` from a shell.

### The trial guard

U-Boot boots a `sw_tryactive` bank once, with the hardware watchdog armed
(`run en_wdt`), and the boot after that goes back to `sw_commit`. A kernel
that hangs is caught by the watchdog. A kernel that runs while its userland
is broken (no PON, no SSH, `odi init` failing) is not: the watchdog is kicked
by a kernel thread, so the stick would stay on the broken bank until someone
power-cycles it. The trial guard closes that gap.

A boot is a trial when the running bank (`root=31:<N>`) is not `sw_commit`.
Then `odi init` forks the guard before its first step (before the config
partition, before the watchdog flag). The guard checks every 5 seconds:

| Check | Healthy when |
|---|---|
| `odi init` | finished with status 0 (`/var/run/odi/init-done`) |
| SSH | something listens on `ssh.port` (`/proc/net/tcp`, `tcp6`) |
| `odi daemon` | its pid in `/var/run/odi/daemon.pid` is alive |
| `omci_app` | running (`system.trial_omci`, default on: without it the stick does no PON) |
| Host link | up: port 0's link AND the SerDes status register `0x021a78` reading `0x111` on the second of two reads, stock boa's two-part check, which the daemon's host SerDes search also makes ([odi init and odi daemon](#odi-init-and-odi-daemon)) |
| Host unicast | `br0` has received at least one frame addressed to its own MAC (once is enough; kept in `/var/run/odi/trial-guard`) |

- All six at two checks in a row: the guard stands down. The trial keeps
  running; `odi system firmware install --commit` makes it permanent, and a
  power cycle before that still returns to the committed bank.
- `odi init` exits non-zero, or dies before writing its status: reboot at
  the next check, without waiting.
- Not healthy `system.trial_timeout` seconds (default 180) after the guard
  started: reboot. The reason goes to the kernel log and
  `/var/run/odi/trial-guard`. For the host link it says what the read
  saw: `no host link (port down)`, `(port unreadable)`, `(port up,
  SerDes status 0x...)` or `(port up, SerDes status unreadable)`. For
  the unicast it gives the link and what `br0` received instead:
  `no unicast to br0 (link up, 12 other frames)`, or `(link up, br0
  unreadable: <error>)`.
- `odi system firmware install --commit` stops an armed guard; so does a
  `sw_commit` that names the running bank (the environment is re-read at
  every check).

A reboot from the guard lands on the committed bank: U-Boot already reset
`sw_tryactive` to 2 before booting the trial.

The host link is required because a trial that never links to the host
carries no traffic and cannot be reached to commit it, which is no better
than a broken userland (decision 31). The `auto` search
boots in 0 and steps every 21 s through 1, 3, 4 and 7, so it reaches 7,
the last, about 84 s after `odi daemon` starts, inside the default 180 s.
A trial on a bench with no host plugged in rolls back; plug the host in
first.

A link is not enough either: the host's traffic must reach the stick's IP
stack. If `br0`'s MAC is not one the bridge takes as its own (on the
2.6.30 bridge a frame is delivered locally only when its destination is
a port's MAC), the host's unicast to `br0` is forwarded or dropped, never
received: the link is up, broadcasts and ARP requests arrive, and the
stick cannot be reached (decision 32). So the guard also waits for one
unicast frame to `br0`'s own MAC. It opens an `AF_PACKET` socket bound to
`br0` (every protocol, a 2 KiB receive buffer, the first 14 bytes of each
frame read) and counts a frame only when the kernel marks it for this
host (`PACKET_HOST`) and its destination is `br0`'s current MAC
(`/sys/class/net/br0/address`, re-read at every check). Broadcasts,
multicasts, frames the stick sends and frames to a port's MAC don't
count. A frame on `br0` with `PACKET_HOST` is one the bridge passed up to
the IP stack, which is what has to work. After the first one the socket
is closed. Interface counters can't tell: `br0`'s `rx_packets` counts
broadcasts and multicasts, and the IP counters in `/proc/net/snmp` are
for every interface, `lo` included. Any unicast does: a ping, the
tester's SSH, the router's ARP reply or DHCP. A host that links but
never sends anything to the stick in the window rolls the trial back.

Why 180 seconds: nothing the guard checks needs the PON to range. The stock
firmware's full time to service after a power cycle is about 3 minutes
(boot, ranging, OMCI provisioning: [calix-axos.md](calix-axos.md#timing)),
and `odi init`, dropbear, `odi daemon` and the `omci_app` process are all up
well inside the first minute of that, so 180 s from the guard's start is
about three times what a healthy boot needs. It also bounds the outage: a
broken trial is back on the committed bank in roughly the time a stock power
cycle takes to come back. `system.trial_timeout` takes 60 to 3600 seconds.

`odi system firmware status` on a trial boot:

```
trial       yes: bank 1 runs once; a reboot returns to bank 0
guard       armed: reboots in 141 s unless healthy (timeout 180 s)
  health    init ok, ssh ok, daemon ok, omci_app missing, host link down (port down), host unicast none yet
  keep it:  odi system firmware install --commit
```

then `guard       stood down: the boot was healthy`, `guard       stopped:
committed` or `guard       rebooting: <reason>`.
`sw_version<bank>` (what the OMCI software-image ME reports in generic
mode) is left alone: the OLT keeps seeing stock's version string, never
odi's (decision 30).

The config is shared, so both banks must accept the same `odi.toml`: the
schema only grows, and unknown keys are kept and reported, not rejected.

## Verify on a stick

Each assumption, and the read-only command that settles it. Run them over SSH
on the current firmware (stock bank where noted). The RTDRV layouts have their
own step-by-step procedure in [Testing on a stick](#testing-on-a-stick).

| Assumption | Command |
|---|---|
| The watchdog runs from a kernel thread once `watchdog_flag=1`, with nothing to feed from userland; whether it is kicked while the flag is 0 ([Trial guard and watchdog](#trial-guard-and-watchdog)) | `cat /proc/watchdog/watchdog_flag /proc/watchdog/kick_wdg_time /proc/watchdog/wdg_timeout; ps \| grep -i wdg` |
| How much RAM the dropped daemons really use | `for p in $(pidof configd systemd boa udhcpd dnsmasq spppd sfpapp pondetect inetd omci_app); do grep -E 'Name\|VmRSS\|VmData' /proc/$p/status; done` |
| Squashfs block cache share of the slab (1 MiB SSH image vs 256 KiB stock) | `grep -E 'MemFree\|Slab\|SUnreclaim' /proc/meminfo; cat /proc/slabinfo` on each bank |
| RTDRV sockopt layouts above | `odi probe`, step by step in [Testing on a stick](#testing-on-a-stick) |
| `odi init`'s RG init and LAN interfaces match stock's ([RG init](#rg-init-and-the-lan-interface)) | the `rtk_rg_initParam_get` and `rtk_rg_intfInfo_find` blocks of `odi probe` on the stock bank and on the `odi` bank, compared ([Testing on a stick](#testing-on-a-stick)) |
| The management trap keeps the stick reachable in bridge mode on a Calix line, and which action does it (4, trap to the protocol stack, or 2) ([RG init](#rg-init-and-the-lan-interface)) | a debug image with `odi-debug/trap-action` at `4`, then `2`. Each time, start with the fibre out and the router's static ARP entry in place. Ping the stick through the PON coming up, and `odi log \| grep 'management trap'` afterwards |
| eth0.2 back in br0 restores management after OMCI's `delif` ([Management pins](#management-pins)) | a fibre trial: `odi log \| grep br0` for the re-add line and its uptime, the ping gap around it, `odi probe`'s `pin br0 port` line |
| The management pins keep the stick reachable in bridge mode on a Calix line, and their RTDRV layouts ([Management pins](#management-pins)) | `odi probe`'s `pin` lines next to `diag l2-table get mac-ucast vid 4009 mac-address <br0's MAC>` and `diag rg get acl-filter entry <n>`; then a debug image's fibre trial with and without `odi-debug/no-l2pin` and `odi-debug/no-arp-copy`, the router's static ARP entry removed, the router's own ARP to the PON side watched |
| `odi daemon`'s resident size | `grep -E 'VmRSS\|RssAnon' /proc/$(cat /var/run/odi/daemon.pid)/status` |
| Optics: `/proc/lan_sds/eeprom` carries live DDM, so no RTDRV call is needed | `cat /proc/lan_sds/eeprom` twice, a minute apart, next to `diag pon get transceiver rx-power` |
| `odi daemon` holding user app 5 stops the kernel's `send to user app (5) fail (-1)` lines | `odi show status`'s `sfp app` line counting up; no such line in `odi log` |
| `/proc/lan_sds/eeprom`'s format (`odi show optics` takes raw bytes or a hex dump) | `cat /proc/lan_sds/eeprom`; `odi show optics`' `vendor` and `part` match what the host reads (`DFP-34X-2IY3`) |
| BOSA calibration isn't in `/var/config` | `ls /var/config`; the boot log line `rtkbosa: Use general file` (read `/proc/kmsg` after boot) |
| `sfpapp` isn't needed for the host to read DDM (the kernel's `sfp_main` keeps A2h fresh: [DOM to the host](#dom-to-the-host)) | the host's optical readings with `sfpapp` stopped; on the new image, [Testing on a stick](#snmp-traps-and-the-host-link-drop) |
| `rtk_port_adminEnable_set(0, 0)` takes the SFP host link down as the host sees it | [Testing on a stick](#snmp-traps-and-the-host-link-drop) |
| `omci_app` reaches O5 without `rtk_tr142.ko` and with `-m disable` | on a test boot: `diag gpon get onu-state` |
| TX too long and TX mismatch, raised when `omci_app` restarts in O5, are real bursts out of their grant or only a state the driver keeps until the PON is deactivated ([Events](#events)) | `diag gpon get alarm-status` and `diag gpon get rogue-sd-cnt` (are the counts still climbing?) before and after such an apply; the same after a clean boot with that config |
| What `omci_app` runs through `flash` | `flash` replaced by a logging wrapper on a test image, then a full OMCI provisioning |
| `/proc/power_flag` and `port_range_used_by_ps` semantics | `cat /proc/power_flag /proc/rg/port_range_used_by_ps` |
| `/proc/rg` rate-limit knobs | `ls /proc/rg; cat /proc/rg/<name>` for the BC/unknown-DA/unlearned-SA entries |
| Which `/proc/omci/*` entries `read()` returns data from | `for f in /proc/omci/*; do echo "== $f"; cat $f; done` |
| Management works without `/proc/rtl8686gmac/dev_port_mapping` being re-written after `omci_app` (which also writes it) | `cat /proc/rtl8686gmac/dev_port_mapping` after O5 |
| The kernel emulates `lwl`/`lwr`/`swl`/`swr` (`librtk.so`, `busybox` and uClibc use them) | `cat /proc/cpuinfo`; an unaligned-load test binary built without `-fno-expensive-optimizations` |

## Testing on a stick

This is for someone with a stick and no other context. It checks that `odi`'s
RTDRV layouts read the same values as the vendor's `diag`. Nothing here
changes the stick: `odi probe` and `odi show` only call `getsockopt` and read
files. Don't run any other `odi` command, and don't use `show counters
--clear`.

**Before you start.** Read [AGENTS.md](../AGENTS.md) "Talking to the stick":
one SSH session at a time, wrap every call in `timeout`, give `diag` a full
command line. The stick runs the SSH firmware (stock plus dropbear), which
still has `diag` and `nv`. Build `odi` for the stick:

```sh
make -C fw/odi CC=mips-linux-muslsf-gcc \
  CFLAGS='-Os -march=mips1 -msoft-float -fno-expensive-optimizations' LDFLAGS=-static
```

Copy it to RAM (nothing is written to flash) and check it runs:

```sh
timeout 30 tools/stick-ssh.sh 'cat > /var/tmp/odi; chmod 755 /var/tmp/odi' < fw/odi/odi
timeout 10 tools/stick-ssh.sh '/var/tmp/odi --version'
```

Expected: `odi dev` (or the version the build stamped). A `Segmentation fault` or `Illegal instruction` means
the binary isn't MIPS-I soft-float static; check the build flags.

**Run the probe** and keep its output:

```sh
timeout 30 tools/stick-ssh.sh '/var/tmp/odi probe' > probe.txt
```

Each block looks like this:

```
rtk_vlan_portPvid_get(port 0)  get opt 12434 len 132: ok
    raw   @0x44=00000001
    diag  diag vlan get pvid port 0
    value pvid=1 (@0x44)
```

The first line is the call, its option number and buffer length, and the
result: `ok`, an errno message (the kernel refused the call) or
`RT_ERR 0x<code>` (the SDK refused it). `raw` lists every nonzero 32-bit word of the returned buffer, by byte
offset. `diag` is the vendor command that reads the same thing. `value` is
what `odi` decodes.

**Check each block**: run its `diag` command, one SSH call each, and compare.

| Probe block | Run | Matches when |
|---|---|---|
| `ponStatus_get` | `diag gpon get onu-state` | `state=N` is the same O-state (5 = O5, operation) |
| `alarmStatus_get` (7 blocks) | `diag gpon get alarm-status` | each `status` is 1 exactly where `diag` shows that alarm raised |
| `serialNumber_get` | `diag gpon get serial-number` | the 12 characters are the stick's GPON serial (don't paste it anywhere public) |
| `ponmac_mode_get`, `linkState_get` | — | on a working fibre, `sd=1 sync=1`; with the fibre out, `sd=0` |
| `transceiver_get` types 3–6 | `diag pon get transceiver voltage` (and `bias-current`, `tx-power`, `rx-power`) | the decoded number agrees with `diag` to the last digit shown |
| `transceiver_get` type 2 | `diag pon get transceiver temperature` | **may differ**: the vendor's temperature is made up with `rand()`; check only that `odi`'s value is a plausible 20–70 °C |
| `transceiver_get` types 0, 1 | `diag pon get transceiver vendor-name`, `part-number` | the raw words are the ASCII of the names `diag` prints (`56454e44` = `VEND`) |
| `stat_port_get` (port 0, 2) | `diag mib dump counter port 0` (and `2`) | `ifInOctets` and `ifInUcastPkts` equal `diag`'s, or are a little higher (traffic between the two calls) |
| `portPvid_get` | `diag vlan get pvid port 0` (and `2`) | same PVID |
| `maxPktLenByPort_get` | `diag switch get max-pkt-len port 0` (and `2`) | same length |
| `deviceInfo_get` | — | `shared meters` is a small nonzero count (tens); 0 or a huge number means the offset is wrong. `learning max` is the L2 table's learning maximum (hundreds to a few thousand) |
| `l2_aging_get` | `diag l2-table get aging-time` | same number (`odi` shows it in 0.1 s; `odi show status` divides by 10) |
| `l2_portLimitLearningCnt_get`, `Action_get` | `diag l2-table get limit-learning port 0 count` (and `action`) | same count and action; with no limit the count equals `learning max` |
| `l2_flushLinkDownPortAddrEnable_get` | `diag l2-table get link-down-flush state` | same state |
| `macForceAbilityState_get`, `macForceAbility_get` (port 0) | 2C3: `diag port get mac-force port 0`; the 2IY3's `diag` has no such command | `state` and the words match `diag`'s Force, Speed (0 = 10, 1 = 100, 2 = 1000), Duplex, Link, TX_FC, RX_FC, NWAY columns; on a stock stick `state=0` |
| `shareMeter_get`, `shareMeterMode_get` | `diag meter get entry <N>` | same rate and unit for the meter shown |
| `stormControlEnable_get` | `diag storm-control get broadcast` and the other types | each type's enable bit matches |
| `stormControlPortEnable_get`, `MeterIdx_get` | `diag storm-control get <type> port 0` | same enable state and meter index |
| `rg_initParam_get` | — (run `odi probe` on both banks) | on stock and on `odi`: `igmp_snooping=1 mac_based_tag=1 wan_gpon_mode=1 ivl_multicast=0`, `fwd_vlan cpu=4001 cpu_svlan=4002 proto_block=4000 bind_internet=4005 bind_other=4012`, and no other nonzero word in `raw` |
| `rg_intfInfo_find` | — (run `odi probe` on both banks) | on stock, index 0 is `ip_version=2`, the `ELAN_MAC_ADDR`, `LAN_IP_ADDR`/`LAN_SUBNET`, `ports=0x19 untagged=0x9 vlan=4009 pri=-1 mtu=1500`; on `odi` with the same address the same, except the IPv6 words at @0x38..@0x48 of `raw` (0 on `odi`). With `management.vlan` or `extra_addresses`, one block per address as in [RG init](#rg-init-and-the-lan-interface) |
| U-Boot environment | `nv getenv sw_active`; `nv getenv sw_commit` | the same two values `odi` printed |

**What a mismatch means.** Write down the block, its `raw` line and `diag`'s
output, and report them; don't try to fix it on the stick.

- A `value` that is wrong while the number `diag` shows appears in `raw` at
  another offset: the layout offset is wrong. The `raw` line gives the right
  one.
- `Invalid argument`, `Bad address` or `Operation not supported` on the
  first line: the option number or the buffer length is wrong for this
  kernel.
- `RT_ERR 0x...`: the call reached the SDK but the arguments (port, type, index)
  were rejected; report it with the arguments in the first line.
- Every block `Operation not permitted`: `odi` isn't running as root, or this kernel has
  no RTDRV handler.
- U-Boot environment `not found` or `no CRC match`: the environment partition
  layout differs; `nv getenv` stays the reference.

Then run `odi probe -v`, which prints every word, and `odi show`, `odi show
pon`, `odi show optics` and `odi show counters lan`, and check that they agree
with the probe. When everything matches, the calls can be marked
`verified = 1` in `fw/odi/src/rtdrv.c` and the `[unverified]` tags go away.
Delete `/var/tmp/odi` when done (or reboot: `/var/tmp` is RAM).

### MAC table

The eight `rtk_l2_*` calls are settled from the stock binaries: both sticks'
`librtk.so` agree on options and layouts, both sticks' `diag` issue them, and
both OMCI modules confirm the 0.1 s unit and the learning maximum at
deviceInfo 0x160. What only a stick shows:

1. **Real timing**: `odi set switch.aging 30; odi config apply`, stop traffic
   from one host, and time how long until `diag l2-table get entry address
   valid` no longer lists its MAC (the chip ages in steps, so expect 26–34 s).
2. **What the live OLT sends**: after the OLT provisions the MAC bridge, read
   the `mac table` line of `odi show status`. On a 2C3, `pf_rtk.ko` writes
   the OLT's ageing and limit to the chip; report them, then set
   `switch.enforce_mac_table = true` with a non-default `switch.aging` and
   check that `odi daemon` logs the re-assert within 10 s of a
   re-provisioning. On a 2IY3 the line should not change (`pf_rg.ko` sends
   them to the RG software).

### OMCI options

On the custom firmware, with the PON in O5. Each step applies at a reboot,
which drops the PON session: ask the owner first.

1. `odi show omci` lists the feature options, the `omci_mib.cfg` line count
   and the flash answers; `flash all` prints the same `PORT_REMAPPING`,
   `OMCI_WAN_QOS_QUEUE_NUM`, `OMCI_FAKE_OK` and `HW_CWMP_MANUFACTURER`.
2. `cat /var/config/omci_custom_opt.conf`: the two stock lines
   (`0 00000080 3`, `3 00100000 c`). After `omci_app` starts, `lsmod`
   shows `me_00100000` loaded, as on stock.
3. `odi set omci.mib_cfg '! 277 65280 0x01 0x0ccc 0x0ccc 0x0000 0x0000
   0x8000000f 0x8000 0x01 0x0000 0x00000000 0x0000 0x0000 0x0 0x00ff 0x09
   0x00'` (the first line of the stock file), `odi config apply`: the
   line is at the end of `/var/config/omci_mib.cfg`; after a reboot the PON
   reaches O5
   and the kernel log has no `fail to parse mib cfg`. `odi unset
   omci.mib_cfg` and apply again.
4. **`omci.fake_ok` is unverified**: with the OMCI log on (`omci.log =
   "parsed"`), compare a provisioning with `fake_ok = 1` and `0` and report
   which requests are answered differently.

### Host port speed, duplex and flow control

These **change** the host link: `rtk_port_macForceAbility_set` and
`macForceAbilityState_set` are unverified (layout from both sticks'
`librtk.so`, field order from the 2C3's `diag`). Ask the owner first, and
always under `--confirm`, so a host that loses the link gets the old setting
back at the deadline.

1. Check the gets first (the `macForce` rows of the probe table above).
2. On a host port that can be set to 1000 full with auto-negotiation off:
   ```sh
   odi set host.speed 1000
   odi set host.flow_control off
   odi config apply --confirm 5m
   ```
   Expected: `odi show status` says `host port   forced 1000 Mb/s full
   duplex, pause tx off rx off, link up`; the host still links and SSH works;
   `odi show counters lan` shows no new `dot3InPauseFrames`. Then `odi config
   confirm`, or let it lapse.
3. `odi unset host.speed; odi unset host.flow_control; odi config apply
   --confirm 5m`: `host port   not forced`, the link as before.

Report the `odi show status` lines, the host's view of the link (speed,
duplex, pause), and any step that lost the link.

### Host SerDes modes (SerDes trial)

This one **changes** the stick: it tries `LAN_SDS_MODE` values with an
automatic return to the working mode. The two sticks differ, so each has its
own table and confidence in
[odi-coverage.md](odi-coverage.md#serdes-modes-lan_sds_mode); report results
per stick. Ask the owner first: a mode the host can't link with cuts off
management until the revert.

Forced 2.5G (`LAN_SDS_MODE` 4 on the 2IY3) is **not offered** as a value:
shelved, no 2.5G host, and a forced mode the host doesn't take leaves no
link and no management. `auto` still passes through 4, as stock does.

**You need** a 1G host SFP cage, the stick running the custom firmware, and
SSH working on the current mode (note it: `odi config show | grep sds_mode`,
`cat /proc/lan_sds/lan_sds_cfg`).

**Which values, in order:**

- `mode2`, `mode5` and `mode6` (no evidence on either stick) at the host's 1G
  settings, auto-negotiation on and off, to name them.
- Then `auto` (the default) from a cold boot, once with the host's
  auto-negotiation on and once off: report which mode `odi daemon` logs the
  link in (`host link up in LAN_SDS_MODE <n>`) and when. Stock settles on 1
  with auto-negotiation on and 7 with it off. The search starts 21 s after
  the daemon and passes 1, 3, 4, 7, one every 21 s, so with
  auto-negotiation off expect a link about 84 s after the daemon starts.
  Report every `odi daemon` line about the host link (`odi log`, and in
  the debug image `boot-<n>.log`).

**Each try:**

1. Arm the trial with a deadline long enough to reboot and retry the host
   (here for 2):
   ```sh
   odi set host.sds_mode mode2
   odi config apply --confirm 15m
   reboot
   ```
   Reboot before the deadline: an armed reboot-class trial that expires
   before the reboot just restores the startup config.
2. Set the host port as listed above. The trial boot gets the full 15
   minutes again.
3. Within them, check from the host: link up, at what speed, SSH works; then
   on the stick `cat /proc/lan_sds/lan_sds_cfg`, `odi show status`, and any
   kernel message logged after the mode write (read `/proc/kmsg` briefly in
   the background, [diagnostics.md](diagnostics.md); the dumps have no kernel
   image, so whether it prints one is unknown). Write down the value, the host
   settings (auto-negotiation on or off) and the messages.
4. Then either `odi config confirm` to keep it, or let it lapse. With no link,
   do nothing: at the deadline `odi` restores the old `odi.toml` and reboots.
   A power cycle during the trial reverts at once. Set the host port back to
   its old settings to get management back.

What to report per stick and value: link yes/no and speed at each host
setting, any kernel message naming the mode, and whether traffic flows
(`odi show counters lan` moving).

On a stick still on stock or SSH firmware (the 2C3 today), the same trial is
`flash set LAN_SDS_MODE <value>`, `mib commit` and the `sds_confirm` one-shot
from `stick/rc.local`. Stock `boa` also steps through modes 1, 3, 4 and 7 on
its own every 21 s without a host link, so a value the host can't use
doesn't stay (it never returns to 2, 5 or 6 itself): judge each value within
those 21 s.

### Trial guard and watchdog

This part needs the new firmware on one bank and a working firmware on the
other, and it **reboots the stick** (each reboot returns to the committed
bank, which is the point). Do it with the stick somewhere a lost link doesn't
matter. Wrap every call in `timeout` as above.

**1. What the watchdog does while `watchdog_flag` is 0.** Not known: no
kernel image of this firmware has been read, and the only evidence is the
running `watchdog` kernel thread and stock `rc34` setting the flag to 1
late in boot. The trial guard sets the flag last, after it is armed, so that
a hang before then is the hardware watchdog's, which only holds if a flag of
0 means the thread does not kick. On the **committed** bank (where U-Boot
has not run `en_wdt`), record:

```sh
timeout 10 tools/stick-ssh.sh 'for f in /proc/watchdog/*; do echo "== $f"; cat $f; done'
```

Then arm a trial of the same firmware (`odi system firmware install` with
the current image, or `nv.real setenv sw_tryactive <other bank>`), reboot,
and on the trial boot record the same files, then:

```sh
timeout 10 tools/stick-ssh.sh 'echo 0 > /proc/watchdog/watchdog_flag'
```

and time how long the stick stays reachable (ping it). Report the files
from both boots and the result:

| Result | Means |
|---|---|
| it resets after about `wdg_timeout` and comes back on the committed bank | a flag of 0 stops the kick: hangs before `odi init`'s last step are covered by the hardware watchdog on a trial boot |
| it keeps running | the thread kicks regardless of the flag: only kernel hangs are the watchdog's, and the trial guard is the only cover for userland. The guard still works; the docs above get corrected |

**2. The guard on a healthy trial.** Install a new image with
`odi system firmware install`, reboot into the trial, and within the
timeout:

```sh
timeout 10 tools/stick-ssh.sh 'odi system firmware status; cat /var/run/odi/trial-guard'
```

Expected: `trial       yes`, then `guard       armed` with every health
item `ok` except possibly `omci_app`, `host link` and `host unicast` in the
first seconds (the host link can take up to one pass of the SerDes search;
`host unicast` turns `ok` with the first frame to `br0`, and the SSH
command itself is one), and soon after
`guard       stood down: the boot was healthy`. Then
`odi system firmware install --commit` prints `committed` (and `trial guard
stopped` if it was still armed), and `status` shows `trial       no`.

**3. The guard on a broken trial.** This needs a test image whose userland
is broken on purpose: the same build with the `odi daemon` line left out of
`/etc/inittab` (ask whoever builds images; never use it outside this test).
Install it with `odi system firmware install`, reboot into the trial, and
as soon as SSH answers:

```sh
timeout 10 tools/stick-ssh.sh 'odi system firmware status'
```

Expected: `guard       armed: reboots in N s`, with `daemon missing` in the
health line and every other item `ok` (`host link ok`: with no `odi daemon`
there is no SerDes search, so this needs a host that links in the boot's
mode, 0 with `auto`; if it does not, the line also says `host link down`
and the reason below ends with `no host link (...)`). About 180 s after the trial's
`odi init` started, the stick reboots by itself and comes back on the
committed bank (`cat /proc/cmdline` shows the committed `root=31:<N>`, and
`odi system firmware status` shows `trial       no`). With the console
wired, the reboot is preceded by `odi: trial guard: not healthy after 180 s:
odi daemon not running; rebooting to the committed bank (trial bank N)`.
Report the time from power-on to that reboot.

**4. `odi init` failing on a trial.** Not something to provoke on purpose
(it means a broken config partition or image); the host tests cover it. If
it happens, the stick reboots within 5 s of `odi init`'s last line and the
console shows `odi: trial guard: odi init exited with status 1`.

### Logging, NTP and DNS

Needs the new firmware booted and a host on the management network that can
receive syslog (Grafana Alloy, rsyslog, or `nc -ul 5514` for a quick look).
None of it reboots the stick except check 6. Wrap calls in `timeout` as
above. In the commands, `192.0.2.10` stands for that host and `ntp.example`
for an NTP server the stick can reach: put in your own.

Settled from the binaries (the 2IY3 V1.1.4 and 2C3 V1.0 rootfs dumps, and
the busybox source the image builds), so not tested here:

- **`omci_app` writes with stdio**: `fprintf`, `fputs` and `putchar` on
  stdout and stderr, in both builds. Neither it nor the libraries it loads
  (`libomci_*`, `libpr`, `librtk`) imports `syslog`, `setvbuf` or `fcntl`.
  So its fds 1 and 2 keep the `O_NONBLOCK` odi opens the FIFO with: when
  `odi daemon` is down, a full pipe makes its writes fail with `EAGAIN`
  instead of stalling it. uClibc 0.9.30.3, the stick's libc, line-buffers
  stdout only on a tty. On the FIFO, stdout lines therefore arrive in
  bursts, whenever `omci_app` flushes (it imports `fflush`) or its buffer
  fills; stderr lines arrive at once.
- **`omci_app` can log to a file instead**: its `dup2` sits with the
  log-to-file code in `libomci_mib` (`logFileName`, "Open logfile %s
  fail"), which `omcicli` turns on and which is off by default. With it on,
  the output goes to that file and not to the ring.
- **`reboot` and `poweroff` save the clock first.** BusyBox 1.38.0's applets
  signal init. Init then runs the `::shutdown:` lines in order, waiting for
  each, before it sends SIGTERM to anything
  (`run_shutdown_and_kill_processes`, init/init.c). So `odi clock save`
  runs while the config partition is mounted and `odi daemon` is still up,
  then `sync`, then `umount -a -r`.

Only a stick can show these, and why:

- **The `/proc/kmsg` line format** (check 1). The kernel images (k0/k1) are
  not in the dumps, so whether `CONFIG_PRINTK_TIME` adds `[   12.345678]`
  to each line is unknown. `log_parse_kmsg` takes lines with and without
  it (unit-tested), so check 1 only reports which.
- **How often `omci_app` flushes stdout** (check 2). That depends on where
  its code calls `fflush`, which takes a disassembly to find; on a stick
  the timing shows it at once.
- **Kernel time keeping and the network**: `adjtime` slewing on this
  kernel, real NTP servers and syslog collectors (checks 3 to 5), and a
  JFFS2 write finishing during shutdown (check 6).

**1. The ring.** `odi log -n 30` replaces stock `logread`. Expected: the
kernel's boot lines (`kern.*`, uptime in brackets), `odi init`'s lines
(`daemon.info odi: odi init: ...`), `odi daemon: started`, dropbear's lines
for your login. `dmesg | tail` still shows the kernel's lines. Then

```
timeout 20 odi log -f &
logger -t probe hello
```

shows `user.notice probe: hello` within a second (busybox `logger` sends to
`/dev/log`). `ls -l /var/run/odi/log`:
16384 + 32 bytes. Report anything in `odi log` that looks garbled or cut.

**2. `omci_app` output.** `odi log | grep omci_app` shows what it printed
(registration, MIB, OLT messages) with its pid. Then `ls -l
/proc/$(pidof omci_app)/fd/1`: `pipe:[...]` (the FIFO). Report whether its
lines come one by one or in bursts (buffered stdout, see above) and whether
the PON still reaches O5 as before.

**3. Remote syslog.**

```
odi set log.targets 192.0.2.10:5514
odi config apply
logger -t probe to-the-collector
```

On the host the line arrives as `<13>1 2026-... <hostname> probe <pid> - -
to-the-collector`, or with `-` as the time and `[timeQuality ...]` before
NTP synced. A collector that parses RFC 5424 shows hostname, app and pid in
their own fields. `odi set log.format rfc3164` and apply: `<13>Dec 16
10:00:00 <hostname> probe[<pid>]: ...`. Report the collector's view of one
line of each. Pull the stick's fibre and plug it back: two `gpon` lines with
`[gpon@1187710599 state="O1" prev="O5"]` and back.

**4. NTP.**

```
odi set ntp.servers ntp.example
odi config apply
sleep 10; odi show time
```

Expected: `state synced`, the server with its address, `offset ... s,
stepped`, `last sync` a few seconds ago, and `date -u` right to the second.
`odi log | grep ntp` has `first sync: clock stepped by ...`. Leave it for an
hour and run `odi show time` again: the offset now small and `slewed`, the
next sync in under 30 min. Report both outputs. Then set
`ntp.servers 192.0.2.99` (no NTP server there) and apply: within a few
minutes `error no reply (N failed rounds)` and the retry interval growing;
the clock keeps its time.

**5. DNS.** `odi show dns` lists `management.dns`, or the gateway. `odi show
dns ntp.example`: an address within 3 s (`nx.invalid`: `NXDOMAIN`).
`cat /etc/resolv.conf` lists the same resolvers, and `nslookup ntp.example`
works. With a host name in `log.targets` the line in check 3 still arrives.

**6. Fake-hwclock.** After check 4 the clock is synced. Run `reboot` (busybox
reboot runs `odi clock save` at shutdown) and after the boot:

```
cat /var/config/odi.clock; date -u; odi show time; odi log | head -20
```

Expected: `odi.clock` holds the time of the reboot in seconds,
`date -u` is that time plus the boot (not 1970), `odi show time` says
`restored, not synced` until NTP answers, `odi init: clock restored to ...`
is among the first lines, and lines from before the sync are marked `~` in
`odi log` and carry `-` as the time at the collector. Then power-cycle the
stick (no orderly shutdown): the clock comes back to the last save (the
reboot, or the daily save), which is older; NTP corrects it.

### SNMP, traps and the host link drop

This needs the new firmware running, a machine on the management network
with net-snmp (`snmpwalk`, `snmptrapd`; the router itself, or a PC behind
it), and for step 4 a moment where losing the internet connection is fine
(ask the user first). `10.0.2.1` is the stick's management address and
`10.0.2.2` the machine with net-snmp below; use your own. Copy
[`fw/odi/mib/ODI-MIB.txt`](../fw/odi/mib/ODI-MIB.txt) to that machine.

**1. Enable the agent** (community and receiver are examples):

```sh
timeout 10 tools/stick-ssh.sh 'odi set snmp.enable true; odi set snmp.community s3cret;
  odi set snmp.trap_receivers 10.0.2.2; odi set snmp.rx_power_low -28; odi config apply'
```

On `10.0.2.2`, start a trap receiver (it prints every trap):

```sh
printf 'disableAuthorization yes\n' > trapd.conf
snmptrapd -f -Lo -C -c trapd.conf -M +. -m +ODI-MIB udp:162
```

**2. Walk it:**

```sh
snmpwalk -v2c -c s3cret -M +. -m +ODI-MIB 10.0.2.1 .1.3.6.1
```

Expected: about 41 lines, `SNMPv2-MIB::sysDescr.0 = STRING: DFP-34X-2IY3
GPON ONU stick, ...`, `ODI-MIB::odiGponState.0 = INTEGER: o5Operation(5)`,
every alarm `false(2)`, and the optics close to `odi show optics` (RX power
in 0.01 dBm: `-2000` is -20.00 dBm). Compare `odiGponState`,
`odiGponAlarm*` and `odiOptics*` with `odi show pon` and `odi show optics`
(they come from the same calls, so a mismatch is a bug, not a layout
problem). `snmpbulkwalk` with the same arguments must print the same
objects. A wrong community (`-c x`) gets `Timeout`.

**3. DOM to the host.** On the host (a MikroTik: `/interface ethernet
monitor sfp1`; Linux: `ethtool -m <ifname>`), read the stick's optical
readings twice, a minute apart, with the fibre in. Expected: RX and TX power
present and close to `odiOpticsRxPower`/`odiOpticsTxPower`, and the values
move a little between reads (they are live). On the new image `sfpapp` is
not running (`/proc/lan_sds/sfp_app` is 1, as stock), so this shows the
kernel keeps A2h fresh by itself. If the host shows nothing or values that
never change, report `cat /proc/lan_sds/sfp_app; cat /proc/lan_sds/eeprom`
next to the host's output.

**4. Pull the fibre** for about 30 seconds, then put it back. Expected on
the trap receiver, within a second or two of pulling it: `odiGponDown`
(`odiGponState` not `o5Operation`), `odiAlarmRaised` with `odiEventAlarm =
los(1)` (perhaps `lof` too) and `odiRxPowerLow`; after putting it back and
ranging: `odiAlarmCleared`, `odiRxPowerNormal`, `odiGponUp`. On the stick,
`cat /proc/kmsg` in the background (see
[diagnostics](diagnostics.md)) shows the same events as lines like
`GPON down: the ONU is in O1, not O5 [gponDown@1187710599 state="1" since="0"]`.
Report what arrived and how many seconds after the pull.

**5. The host link drop.** Only with someone at the router, and the user's
OK: this cuts the internet connection and management for as long as the
fibre is out.

```sh
timeout 10 tools/stick-ssh.sh 'odi set pon.link_drop.enable true; odi config apply'
```

Pull the fibre. Expected: `odiHostLinkDown` on the trap receiver, and about
10 s after the pull the **host's** SFP port goes link-down (the router shows
the port down, not only without traffic). Put the fibre back: once the ONU
is in O5 (and at least 30 s after the drop) the link comes up again and
`odiHostLinkRestored` arrives about 5 s later. Report whether the host saw
the link go down, and how long each step took. If the host's port stays up
with no traffic, `rtk_port_adminEnable_set` doesn't drop the SerDes on this
chip: turn the feature off again (`odi set pon.link_drop.enable false; odi
config apply`) and report it. A power cycle with the fibre out always gives
the link back (the drop needs O5 first).

**6. A receiver by name.** Use a name your resolver answers for the
machine running `snmptrapd` (`nms.lan` here), plus one that does not exist:

```sh
timeout 20 tools/stick-ssh.sh 'odi set snmp.trap_receivers nms.lan nx.invalid;
  odi config apply; sleep 5; odi log -n 20'
```

Expected: one `trapReceiver` warning, `trap receiver nx.invalid does not
resolve (no such name)`, and none for `nms.lan`. Briefly pull the fibre:
`odiGponDown` reaches `snmptrapd` as in step 4. Report the log lines and
whether the trap arrived. Set the receiver back to its address afterwards.

### PON stall recovery and /metrics

**/metrics.** On the stick:

```sh
timeout 10 tools/stick-ssh.sh 'odi set metrics.enable true; odi config apply'
```

From the management machine: `curl -s http://10.0.2.1:9100/metrics`.
Expected: `odi_gpon_state 5`, every `odi_gpon_alarm` 0, and the optics
matching `odi show optics` in base units (RX power in dBm, bias in
amperes). `curl -s -o /dev/null -w '%{http_code}' -X POST
http://10.0.2.1:9100/metrics` prints 405. Report the scrape and
`grep VmRSS /proc/$(cat /var/run/odi/daemon.pid)/status` before and after
enabling it.

**PON stall recovery.** A stuck O2..O4 can't be made on demand (it needs
an OLT that won't finish ranging), so this checks what can be checked.
It is off by default; turn it on with `odi set pon.recovery.enable true;
odi config apply`. `odi show pon` must then show `recovery   idle; 0
actions since odi daemon started` in O5. If a stick is ever seen stuck in O2..O4 for minutes,
don't power-cycle it: wait for `pon.recovery.stall` (300 s), then report
`odi show pon` and the `ponRecovery` lines of `odi log`; whether the
ONU reached O5 after the `omci_app` restart, after the PON reset, or not
at all is the evidence for the unverified PON reset.

### Extra management addresses

Needs the new firmware and SSH on the management address, from a host in
the router's LAN (with an address free there, e.g. `<router-lan>.250/24`).

**1. Set.** `odi set management.extra_addresses <router-lan>.250/24; odi
config apply --confirm 5m`. Expected: `ip addr show br0` lists the address
with the label `br0:0`. Then `odi config confirm`, `odi config save`
and reboot: RG learns the address at boot only ([RG
init](#rg-init-and-the-lan-interface)). Expected after the reboot: `odi
probe` shows an `rtk_rg_intfInfo_find` block for it, and the router's LAN
reaches it (`ping`, SSH to it). Whether it already answers before the
reboot is worth noting.

**2. Roll back.** `odi unset management.extra_addresses; odi config apply
--confirm 2m`, then do not confirm. Expected: the address is gone at once,
then back on `br0:0` after the rollback, and no other address on `br0`
changed.

**3. Management VLAN.** With `management.vlan` set, repeat step 1. Expected:
the extra address stays on the untagged `br0:0` while the main address is
on `br0.<vid>`.

### Safe mode and backup

Needs the new firmware and the console or SSH on the default address; the
safe-mode part reboots the stick three times.

**1. Backup.** `odi system backup > /var/tmp/b; head -3 /var/tmp/b; tail -1
/var/tmp/b; ls -l /var/tmp/b`: `odi-backup 1`, a `created` line, `file
odi.toml ...`, an `end` line, mode `-rw-------`. Copy it off the stick
(`ssh root@stick odi system backup > stick.odibk`) and keep it.

**2. Restore.** `odi set log.level err; odi config apply; odi system
restore --force /var/tmp/b`: `odi.toml replaced`, `log.level` back,
`saved to /var/config/odi.toml`. `rm /var/tmp/b`.

**3. Safe mode.** With the console attached, power-cycle the stick three
times, each within a minute of power-on (before the daemon has run 120 s).
`cat /var/config/odi.boots` before each: 1, 2, 3. The fourth boot prints
`SAFE MODE: 3 boots in a row were not healthy` on the console; then
`odi show system` says SAFE MODE, `pidof omci_app` prints nothing, SSH
works on 192.168.1.1 with the baked key, and a trap receiver or syslog
server set up in `odi.toml` gets `odiSafeMode`. Then `odi system safe-mode
off; reboot`: a normal boot, the PON back in O5. Report each step.

## Decisions

Settled by the owner:

1. **OLT firmware management is refused.** OMCI software download always fails
   (`fwu_starter.sh` refuses), and the `nv` shim refuses the OLT's bank
   activate and commit. Only `odi system firmware install` changes banks.
2. **Squashfs block size: 128 KiB** ([Image size](#image-size)).
3. **`diag` is not shipped**, not even as a debug tool. `odi probe` and
   `odi show` cover what it was used for.
4. **The `ttyS0` console is a root shell with no password.** Physical access
   to the serial pins already means full control.
5. **If the config partition fails to mount, never format it.** Boot on the
   built-in defaults with SSH up, and report it.
6. **`identity.mac` and `mac_key` are editable in v1, guarded.** Only through
   `config apply --confirm <time>`, both together; `config apply` without
   `--confirm` refuses them. In the trial boot, if `omci_app` stops (its
   `mac_check` failed) or the confirm times out, the previous startup config
   comes back and the stick reboots.
7. **First SSH access**: `authorized_keys` are baked into the image at build
   time, and keys from `odi.toml` are added to them. Key-only, never
   passwords, and ed25519 only: dropbear is built without RSA, DSS, ECDSA and
   the finite-field DH groups, which saves about 20 KiB of image and leaves
   key exchange to curve25519 and the post-quantum hybrids mlkem768x25519 and
   sntrup761x25519. `fw/build-image.sh` and `ssh.authorized_keys` refuse other
   key types.
8. **Testing is done by others.** This repository only builds; someone else
   runs things on a real stick, so [Testing on a stick](#testing-on-a-stick)
   must be enough on its own.
9. **Built images are never published.** The repository ships the sources and
   the build script only.
10. **The SNMP enterprise number is 1187710599**, an unregistered private
    number, not an IANA Private Enterprise Number: a random value far above
    the assigned range, so a collision is practically impossible. No IANA
    registration. It is the first pick, 3335194247, with the top bit cleared:
    net-snmp's MIB parser sign-extends sub-identifiers of 2^31 and over,
    so net-snmp tools could not resolve ODI-MIB names
    ([SNMP and events](#snmp-and-events)).
11. **The host link drop stays off by default**, with a 10 s grace and a
    30 s hold-down when enabled ([Host link drop](#host-link-drop)).

Settled by the coordinator (technical):

12. **`host.sds_mode` defaults to `auto`** (owner: it has worked on every
    host they tried; replaces the earlier fixed `sgmii-mac` default). Any
    change needs `--confirm <time>`. `odi import` turns any stock
    `LAN_SDS_MODE` 0..7 into `auto`: stock `boa` searches whatever it holds
    (the 2IY3 holds 0). `auto` is `boa`'s search exactly (owner): the same
    order, interval, link check, register write and port flap.
13. **SerDes modes 2, 5 and 6 stay `mode2`, `mode5`, `mode6`** until a stick
    shows what they do; forced 2.5G (4) is not offered (lockout risk).
14. **A live `management.*` change replaces the RG LAN interfaces** (owner).
    `odi init` adds one per management address; `odi config apply` of
    those keys deletes them and adds the new set inside the `--confirm`
    window, so a set that cuts off management rolls back by itself.
15. **Storm control covers the LAN and PON ports only.**
16. **`odi system firmware install` takes only images built here, with no
    override.** An image without a valid manifest for this device is refused
    before anything is written, so a 2C3 image, a truncated file or a stock
    backup never reaches the flash ([Firmware upgrade](#firmware-upgrade)).
    The way back to stock is the older odi firmware (from before manifests)
    or the bootloader.
17. **`odi init` makes stock's two laser pin writes, and no other GPIO
    write.** After `startELan` succeeds, both sticks' stock `/bin/startup`
    (run from `rc32`, once `omci_app` is up) runs
    `diag debug gpio set pin 0 databit 0`, then `pin 13` (2IY3 `startup`
    402cb8 and 402cdc, 2C3 402fa0 and 402fe8). That `diag` command checks
    pin < 72 and value < 2 and makes one call,
    `rtk_gpio_databit_set(pin, value)` (opt 12920, 20 bytes; pin at 0,
    value at 12; the two sticks' `librtk.so` wrappers are identical). Pins
    13 and 0 are the laser's TX disable and TX power (`insert_europa.sh`:
    `TXDIS_PIN=13 TXPWR_PIN=0`). Their power-on state is not in the dumps,
    so the image makes the same two calls at the same point rather than
    rely on it. A failed write is critical: a `CRIT:` line in the init
    log, `KERN_CRIT` in the kernel log, and an init failure for the trial
    guard. `startup`'s other laser write, register `0x22090`, needs
    `LASER_POLARITY_TYPE` 1, and its default is 0 on both sticks
    (`configd`, no XML sets it), so stock does not make it either.

Settled by the owner (PON health):

18. **PON stall recovery is off by default** until a stick has tried it.
    `pon.recovery.stall` is 300 s, and the PON reset is stock `boa`'s:
    deActivate, an OMCI MIB reset, activate from O1, with the MIB reset
    sent to `omci_app`'s queue the way `omcicli` sends it, not by running
    `omcicli` ([PON stall recovery](#pon-stall-recovery)).
19. **`/metrics` listens on port 9100** (`metrics.port`), Prometheus'
    usual node port ([Prometheus /metrics](#prometheus-metrics)).

Settled for the trial guard, logging and time:

20. **A trial whose `odi init` fails, for any reason, is not kept**: the
    guard reboots to the committed bank ([The trial guard](#the-trial-guard)).
21. **Keeping a bank stays a deliberate `odi system firmware install
    --commit`**: a healthy trial is never committed on its own.
22. **odi's SD-IDs are `<name>@1187710599`** (`[gponDown@1187710599 ...]`,
    `[ntp@1187710599 ...]`): RFC 5424 6.3.2 reserves an SD-ID without an
    `@` for names IANA registers (`timeQuality`, `meta`), so a private one
    takes the form `name@<private enterprise number>`, and 1187710599 is
    odi's enterprise number (decision 10, the ODI-MIB's root): the trap and
    the log line name an event in the same space.
23. **NTP is off until a server is set**: `ntp.servers` is empty by
    default. No public pool is baked in; the clock is the fake-hwclock until
    the owner names a server ([Logging and time](#logging-and-time)).
24. **Syslog goes over UDP only**, no TCP (RFC 6587): the log ring already
    covers a receiver that is away for a while, and TCP would need a send
    queue per target and connection handling in RAM.
25. **Safe mode takes `[log]` and `[snmp]` from `odi.toml`**, when they are
    valid, and nothing else ([Safe mode](#safe-mode)): without them the
    safe-mode alarm could not reach anyone.
26. **`omci_app` stays off in safe mode**: the identity is in `odi.toml`, so
    on the defaults it could not register, and it would be one more thing
    that can crash.
27. **Safe mode starts after `system.safe_mode.boots` unhealthy boots in a
    row**, 3 by default; 0 turns it off (the boots are still counted and
    shown). The count is read from `odi.toml` at boot; when that file does
    not parse, the default 3 holds, not 0, so a broken config cannot switch
    safe mode off ([Safe mode](#safe-mode)).
28. **`odi init` makes stock's unknown IPv4 multicast flood writes.** Last
    in its switch setup, the 2IY3's stock `startup` runs `diag l2-table set
    lookup-miss port 2 ip-mcast action flood-in-vlan`, then `port 0`
    (402f34, 402f48). Its `diag` maps that to
    `rtk_l2_portLookupMissAction_set(port, 0, 0)`: type 0 is ip-mcast,
    action 0 is forward, which floods in the VLAN (opt 10832, 516 bytes;
    port at 0x34, type at 0x3c, action at 0x40; the two sticks' wrappers
    are identical). `odi init` makes the same two calls after the laser
    pins. Without them, whatever RG or OMCI set for unknown IPv4 multicast
    stays, and traffic that relies on flooding (IPv4 multicast without
    snooping) could stop at the bridge. `librtk.so`'s own copy of the
    switch init sets forward too, but the kernel's init is not in the dumps.
    The 2C3's `startup` does something different (port 2 only, forward or
    drop from its IGMP snooping setting), so the write is the 2IY3's. A
    failed write is an init failure.

Settled by the owner (stock behaviour kept):

29. **`odi init` makes stock's PON LED spec write, with no key.** On both
    sticks stock `startup` calls `startPON` right after `startDaemon` and
    before the laser pins (2IY3 402c98, 2C3 402f70); it reads
    `PON_LED_SPEC` and calls `rtk_pon_led_SpecType_set(value)` (2IY3
    401a44, 2C3 402bc0; opt 13719, 12 bytes, type at 0; the two sticks'
    wrappers are identical). `PON_LED_SPEC` is MIB id 806, default 0 in
    both sticks' `configd` key table, and neither image's default XML sets
    it, so stock writes 0. The chip's PON LED and alarm outputs may be
    wired to SFP pins such as LOS, so `odi init` makes the same write at
    the same point, after `omci_app`, just before the laser pins.
    `pon.led_spec` stays not offered. Stock prints a failure and carries
    on; in `odi init` it is an init failure.
30. **The OLT sees stock's software version, never odi's.** `odi system
    firmware install` leaves U-Boot's `sw_version0/1` alone, and the
    `flash` shim answers a `0` or unset one (stock `chk_swver.sh` fills
    both when both are `0`) with stock 2IY3's `V1.1.4-250620`, a constant
    in `odi`, not the image's `/etc/version`. The ISP's OLT already
    accepted stock's string; a new one could trip the OLT's version checks
    or upgrade pushes. `omci.sw_version` overrides it when an ISP needs a
    specific one.

Settled by the owner (trial guard):

31. **A trial is healthy only with the host link up within the guard
    window.** The guard's health also requires the host link, read as the
    daemon's SerDes search reads it (port 0 up AND the second read of
    `0x021a78` == `0x111`, stock boa's check). A trial that never links to the host is rolled back at
    `system.trial_timeout` with `no host link (<what the read saw>)` as
    the reason ([The trial guard](#the-trial-guard)).
32. **A trial is healthy only once `br0` has received a unicast frame to
    its own MAC within the guard window**, in addition to the five
    checks above. A frame counts only if the kernel delivered it to this
    host (`PACKET_HOST` on an `AF_PACKET` socket bound to `br0`) and its
    destination is `br0`'s current MAC; broadcasts, multicasts and frames
    to a port's MAC don't. It proves a path from the host to the IP
    stack, which a link alone does not: with a port MAC that differs from
    `br0`'s, the 2.6.30 bridge never delivers the host's unicast to
    `br0`, and the stick is unreachable with the link up. The tester sends
    traffic during the window (a ping is enough); a trial with no host
    sending rolls back with `no unicast to br0 (link up, <n> other
    frames)` ([The trial guard](#the-trial-guard)).

## Building

[fw/README.md](../fw/README.md) describes the build: `fw/build.sh` builds
BusyBox, dropbear and `odi` with the RLX toolchain, and `fw/build-image.sh`
assembles the keep set from the owner's dumped stock rootfs (no vendor files
are committed) and packs it with `-comp lzma -b 131072 -all-root -no-xattrs`,
reproducibly. [first-flash.md](first-flash.md) takes an image from a backup
to a committed bank on a stick. Built images stay with whoever
built them: they are never published or committed ([Decisions](#decisions)).
The version is `fw/VERSION` (semver, bumped by hand) plus the commit, as in
`0.1.0+g411080a1b2c3` ([fw/README.md, Versioning](../fw/README.md#versioning)).
`make -C fw/odi test` builds `odi` against a fake backend and runs the unit
and CLI tests under ASan and UBSan on the host; `tests/boot.sh` runs `odi
init`, `odi daemon`, the `flash` shim, `odi import` and `odi system firmware`
on a fake root with fake MTD files; `tests/lognet.sh` runs the daemon against
fake NTP, DNS and syslog servers (`tests/fakenet.py`) and checks the lines
that reach the collector.
