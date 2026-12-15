# Custom firmware for the 2IY3 (design)

A replacement userland for the DFP-34X-2IY3: the stock kernel and the Realtek
pieces the PON needs, and nothing else. One TOML file holds the whole
configuration, a small CLI (`odi`) edits and applies it, SSH is key-only, and
there is no web UI, telnet, DHCP server, PPP or router code. The stick is
always a bridge.

This page is the design. It describes how the stock firmware boots and reaches
the hardware, what the new image keeps, the new boot sequence, the config model
and CLI, and the assumptions that still need a live stick
([Verify on a stick](#verify-on-a-stick)). Everything here was read from the
stock `V1.1.4-250620` rootfs (strings, ELF headers, MIPS disassembly) and from
read-only output of a running stick.

## Summary

| | Stock | New |
|---|---|---|
| Rootfs image (LZMA squashfs) | 2,538,400 bytes, 33 KB free | about 1.05 MB, 1.5 MB free ([sizes](#image-size)) |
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
5. **rc32** `startup &` (a thin wrapper over `libmib`): PON LED spec
   (`rtk_pon_led_SpecType_set`), IGMP/MLD snooping, DHCP server, then the LAN
   bridge: `brctl addbr br0`, MAC from `ELAN_MAC_ADDR`, `stp off`, `setfd`,
   `setageing`, `brctl addif br0 eth0.2`,
   `echo 0 eth0.2 > /proc/rtl8686gmac/dev_port_mapping`; `Init_rg_api` again;
   `Init_RG_ELan` (`rtk_rg_lanInterface_add` with the LAN IP, mask, MAC, MTU
   1500 and port mask); `ifconfig br0 <ip> netmask <mask> mtu <mtu>`; writes
   `/var/passwd` from `SUPER_NAME`/`USER_NAME`; `startDaemon`, `startPON`,
   `startWan`, `startRest`; `diag port set phy-force-power-down port all state
   disable`; RG ACLs; `0` into `/proc/power_flag`;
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
| `rtk_gpon_serialNumber_get(&sn)` | get | 12517 | caller's struct | buffer passed straight through |
| `rtk_gpon_flowCounter_get(flow, type, &c)` | get | 12549 | 24 | flow @0 |
| `rtk_ponmac_linkState_get(mode, &sd, &sync)` | get | 11323 | 100 | mode @0x40, sd @0x44, sync @0x48 |
| `rtk_ponmac_serdesCdr_reset()` | set | 11325 | 100 | none |
| `rtk_ponmac_transceiver_get(type, &data)` | get | 11321 | 100 | type @0x24, 24 raw bytes @0x28 |
| `rtk_stat_port_get(port, idx, &u64)` | get | 11822 | 376 | port @0, counter index @0x20, value @0x10 (big-endian u64) |
| `rtk_stat_port_reset(port)` | set | 11821 | 376 | port @0 |
| `rtk_rate_shareMeter_set(idx, rate, ifg)` | set | 12729 | 64 | rate @4, ifg @8, idx @0x1c |
| `rtk_rate_shareMeterMode_set(idx, mode)` | set | 12732 | 64 | idx @0x1c, mode @0x34 (0 = bit, 1 = packet) |
| `rtk_rate_stormControlPortEnable_set(port, type, en)` | set | 12726 | 64 | port @0, enable @0xc, type @0x18 |
| `rtk_rate_stormControlMeterIdx_set(port, type, idx)` | set | 12725 | 64 | port @0, type @0x18, idx @0x1c |
| `rtk_rate_portIgrBandwidthCtrlRate_set(port, rate)` | set | 12718 | 64 | port @0, rate @4 |
| `rtk_rate_portEgrBandwidthCtrlRate_set(port, rate)` | set | 12720 | 64 | port @0, rate @4 |
| `rtk_vlan_portPvid_get(port, &pvid)` | get | 12434 | 132 | port @0x34, pvid @0x44 |
| `rtk_vlan_portPvid_set(port, pvid)` | set | 12438 | 132 | port @0x34, pvid @0x44 |
| `rtk_l2_portLookupMissAction_set(port, type, action)` | set | 10832 | 516 | port @0x34, type @0x3c, action @0x40 |
| `rtk_switch_maxPktLenLinkSpeed_set(speed, len)` | set | 12124 | 656 | @0x248, @0x24c |
| `rtk_pon_led_SpecType_set(type)` | set | 13719 | 12 | type @0 |
| `rtk_rg_initParam_get/set` | get | 13218 / 13219 | 156 | replayed, see below |
| `rtk_rg_lanInterface_add` | get | 13220 | 76 | interface index returned @0x48 |
| `rtk_rg_intfInfo_find` | get | 13235 | 396 | index @0x188 |

Enumerations read from `diag`'s parser:

- Storm-control type: 0 unknown unicast, 1 unknown multicast, 2 multicast,
  3 broadcast, 4 DHCP, 5 ARP, 6 IGMP/MLD.
- Transceiver data type: 0 vendor name, 1 part number, 2 temperature,
  3 voltage, 4 bias current, 5 TX power, 6 RX power. The 24 bytes are raw
  SFF-8472 words (`_get_data_by_type` turns the first two bytes into °C, V, mA,
  dBm).
- Port counter index 0–68: `ifInOctets`, `ifInUcastPkts`, `ifInMulticastPkts`,
  `ifInBroadcastPkts`, `ifInDiscards`, `ifOutOctets`, `ifOutDiscards`,
  `ifOutUcastPkts`, `ifOutMulticastPkts`, `ifOutBroadcastPkts`,
  `dot1dPortDelayExceedDiscards`, `dot1dTpPortInDiscards`, … in the order of
  `diag`'s `diagStr_mibName` table.

The offsets come from tracing which stack slots each wrapper fills before the
call and reads after it. They're the same for every caller, but they are only
proven when a call returns the value `diag` shows for the same thing
([Verify](#verify-on-a-stick)).

Cheap `/proc` interfaces already exposing state (one `open`/`read` each):

| Path | Use |
|---|---|
| `/proc/lan_sds/lan_sds_cfg` | host SerDes mode (read and write) |
| `/proc/lan_sds/eeprom`, `dump_eeprom` | the SFP EEPROM/DDM the stick presents to the host; candidate source for optics readings |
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

`odi` makes the same calls directly: a static binary of about 100 KB, no shared
libraries, one syscall per value.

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
| `bin/busybox` + applet links | 330,816 | shell, `mount`, `mdev`, `insmod`, `ifconfig`, `vconfig` … |
| `bin/omcicli` | 20,936 | debugging only, never used by `odi` for routine work |
| `bin/nv` | 15,572 | U-Boot environment (banks); wrapped, see [OMCI hazards](#omci-hazards) |
| `bin/brctl`, `bin/flash_eraseall` | 27,212 | bridge setup, upgrades |
| `etc/omci_mib.cfg`, `etc/omci_custom_opt.conf`, `etc/version`, `etc/buildtime` | ~8 KB | `omci_app` reads them |
| new: `bin/odi` | ~120 KB | CLI, init helper, daemon, `flash` shim |
| new: `bin/dropbearmulti` | ~400 KB | key-only SSH ([ssh-firmware.md](ssh-firmware.md)) |

## What is dropped

Everything else, about 7.5 MB uncompressed. The largest items:

| Dropped | Size | Note |
|---|---|---|
| `bin/diag` | 1,933,684 | replaced by direct calls; optionally shipped as a debug tool (+205 KB in the image) |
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
| Keep set + `diag` | 1,257,472 | | |

Partition: 2,572,288 bytes. The new image leaves about 1.5 MB free at 256 KiB
blocks.

**Use 128 KiB blocks.** Squashfs 4.0 as in mainline 2.6.30 allocates one data
block and three fragment blocks of cache at mount time and keeps them for the
life of the mount, so its fixed cost is four blocks: 1 MiB at the stock
256 KiB, 512 KiB at 128 KiB, and 4 MiB with the 1 MiB blocks that
[tools/build-rootfs.sh](../tools/build-rootfs.sh) and the SSH firmware
currently use. Smaller blocks also mean less to decompress per page fault. The
128 KiB image still leaves 1.47 MB free. Realtek's LZMA squashfs may differ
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
| `odi` daemon, `dropbear` (static musl) | | tens of KB each |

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

So `/etc/scripts/flash` becomes a link to `odi`, which answers `get` from the
current config in the exact `KEY=value` form the vendor script prints, answers
an unknown key with the vendor's failure output, records `set` in a runtime
file (and logs it) without touching the startup config, and refuses `default`.
Nothing writes to flash behind `odi`'s back, and nothing stays resident for it.

`odi import` reads `lastgood_hs.xml` and `lastgood.xml` once (on first boot, or
by hand) and writes `odi.toml`: identity, MAC + `MAC_KEY`, VLAN, OLT mode,
`LAN_SDS_MODE`, management IP. The XML files stay where they are, so the stock
bank still boots with its own settings.

What bypassing loses, and how it's covered:

| Stock behaviour lost | Covered by |
|---|---|
| `checkomci`'s `OMCI_OLT_MODE` → `OMCI_SW_VER1/2` table | `odi` renders the same table (`omci.olt_mode`), overridable per key |
| `Init_rg_api`: RG init params | replay the 156-byte struct read from a stock boot with `rtk_rg_initParam_get` |
| `Init_rg_api`: storm control (last shared meter at 1000 pps, packet mode, unknown unicast, unknown multicast and broadcast on ports 0–2) | `switch.storm_control` |
| `Init_RG_ELan`: RG LAN interface | `rtk_rg_lanInterface_add`, struct read back from a stock boot with `rtk_rg_intfInfo_find` |
| `startup`'s bridge, port mapping, `/proc` writes | `odi init` (below) |
| `pondetect`'s CDR reset | `odi` daemon |
| Fiber Reset (replug 5–6 times → factory defaults) | gone, deliberately |

## New boot sequence

`inittab` runs `/etc/init.d/rcS`, which is a short shell script calling
`odi init <stage>`; nothing of the stock `rc*` survives. In order:

1. **Base system.** Mount `proc`, `sysfs`, `ramfs` on `/var`, `tmpfs` on `/dev`,
   `mdev -s`, create the `/var` directories, `lo` up, `nas0` up. Sysctls for a
   bridge: `ip_forward=0`, IPv6 disabled on all interfaces.
2. **Config partition.** Mount `/dev/mtdblock3` (`config`, found by name in
   `/proc/mtd`) as JFFS2 on `/var/config`. If it fails, **don't format it**
   (it holds the stick's identity and `MAC_KEY`): continue on defaults with SSH
   up and report it.
3. **Config.** `odi init config`: if the kernel command line has `rst2dfl=1`,
   move `odi.toml` aside. Load `odi.toml`, or import the stock XML if there's no
   `odi.toml`, or fall back to built-in defaults. If an `apply --confirm` from
   the previous boot is still unconfirmed and its deadline has passed, restore
   the saved previous config first ([CLI](#cli)). Validate, render the `flash`
   shim's answers into `/var/run/odi/`, and write `/var/passwd`
   (`root:*:0:0::/:/bin/sh`: no password logins).
4. **Host SerDes.** Write `host.sds_mode` to `/proc/lan_sds/lan_sds_cfg`.
   Don't start `sfpapp` (see [Verify](#verify-on-a-stick) for `sfp_app`).
5. **Banks.** If U-Boot's `sw_version0` and `sw_version1` are both `0`, set them
   to `/etc/version` (`omci_app`'s software-image ME reports them).
6. **RG and OMCI driver.** `rtk_rg_initParam_set` (replayed struct);
   `/proc/rg/layer2LookupMissFlood2CPU=1`, `port_range_used_by_ps`,
   `proc_to_pipe=1`; `insmod omcidrv.ko`; `insmod pf_rg.ko`.
7. **Management.** `brctl addbr br0`; MAC from `identity.mac`; STP off,
   forward delay 0; `brctl addif br0 eth0.2`;
   `echo 0 eth0.2 > /proc/rtl8686gmac/dev_port_mapping`;
   `rtk_rg_lanInterface_add`; address `management.address` on `br0`, or on a
   `br0.<vid>` VLAN interface if `management.vlan` is set; `0` into
   `/proc/power_flag`.
8. **Switch.** Storm control, IP multicast lookup-miss flooding on ports 0 and
   2, frame size, PON LED spec: direct calls.
9. **OMCI.** Copy `omci_mib.cfg` and `omci_custom_opt.conf` to `/var/config`
   only if they differ (the stock copy rewrites JFFS2 on every boot), then start
   `omci_app` with arguments rendered from the config (`-t bridge` always;
   `-m disable` unless TR-069 over OMCI is wanted).
10. **Daemon.** `odi daemon &`: PON link watch with the CDR reset, storm-control
    re-assertion after OMCI provisioning (the Calix case,
    [calix-axos.md](calix-axos.md)), the `apply --confirm` timer, restarting
    `omci_app` if it dies.
11. **Watchdog.** `echo 1 > /proc/watchdog/watchdog_flag`, as stock.
12. **SSH.** `dropbear` with the host key in `/var/config` (generated on first
    boot), keys from `ssh.authorized_keys` plus the ones baked into the image.
13. **Console.** `inittab` respawns a shell on `ttyS0`.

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
- **reboot**: read only during boot.

```toml
[identity]                 # omci restart unless noted
gpon_sn = "VVVVxxxxxxxx"   # GPON_SN -> omci_app -s
ploam_password = ""        # GPON_PLOAM_PASSWD -> -p
loid = ""                  # LOID -> -l
loid_password = ""         # LOID_PASSWD -> -w
vendor_id = "VVVV"         # PON_VENDOR_ID (flash get)
hw_serial = ""             # HW_SERIAL_NO (flash get)
onu_model = ""             # GPON_ONU_MODEL
hw_version = ""            # HW_HWVER
vendor_product_code = 0    # OMCI_VENDOR_PRODUCT_CODE
mac = "auto"               # ELAN_MAC_ADDR; "auto" = the stick's own (reboot)
mac_key = "auto"           # MAC_KEY; must match mac

[omci]
olt_mode = "generic"       # generic|huawei|zte|custom -> sw versions, OMCC version
sw_version = ["", ""]      # OMCI_SW_VER1/2; empty = from olt_mode
omcc_version = 0           # OMCC_VER; 0 = from olt_mode (0x80, 0x86, 0xa0)
tm_option = 2              # OMCI_TM_OPT
custom = { bdp = 136, rdp = 0, mcast = 0, me = 36928 }   # -cb -cr -cmc -cme
veip_slot = 0              # -slot_veip (0 = omit)
mac_filter_mc = false      # -pon_mac_filter_mc
wan_qos_queues = 0         # OMCI_WAN_QOS_QUEUE_NUM (0 = not set)
tr069 = false              # -m enable_wq + rtk_tr142.ko (not shipped in v1)
log = "off"                # off|raw|parsed|both -> -f; log_mask
debug = "off"              # -d
allow_olt_upgrade = false  # see OMCI hazards

[vlan]                     # omci restart
mode = "auto"              # auto|transparent|pvid -> -iot_vt/-iot_vm
vid = 0                    # -iot_vid (pvid mode)
priority = 0               # -iot_pri

[host]
sds_mode = "1000base-x"    # reboot + confirm; 1000base-x|sgmii-mac|hsgmii|2500base-x|sgmii-force

[management]               # live + confirm
address = "192.168.1.1/24"
vlan = 0                   # 0 = untagged on br0
gateway = ""               # optional, for NTP/syslog

[ssh]                      # live
port = 22
authorized_keys = []

[switch]                   # live
storm_control = { broadcast = 1000, unknown_unicast = 1000, unknown_multicast = 1000, multicast = 0, unit = "pps", ports = ["lan", "pon"] }
enforce_storm_control = false   # re-assert after OMCI changes it (Calix)
max_frame = 1536           # rtk_switch_maxPktLen*
mcast_lookup_miss = "flood"     # ports 0 and 2

[pon]
cdr_reset = true           # live; odi daemon
led_spec = 0               # PON_LED_SPEC (reboot)

[system]
watchdog = true            # reboot
console = "shell"          # shell|off (reboot)
```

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
| `identity.mac`, `mac_key` | `ELAN_MAC_ADDR`, `MAC_KEY` | `flash get`; `br0` MAC | reboot + confirm | read-only |
| `omci.olt_mode` | `OMCI_OLT_MODE` | sw version + OMCC tables | omci | yes |
| `omci.sw_version` | `OMCI_SW_VER1/2` | `flash get` | omci | yes |
| `omci.omcc_version` | `OMCC_VER` | `flash get` | omci | yes |
| `omci.tm_option` | `OMCI_TM_OPT` | `flash get` | omci | yes |
| `omci.custom.*` | `OMCI_CUSTOM_BDP/RDP/MCAST/ME` | `-cb -cr -cmc -cme` | omci | yes |
| `omci.veip_slot` | `OMCI_VEIP_SLOT_ID` | `-slot_veip` | omci | yes |
| `omci.mac_filter_mc` | `igmp_gpon.conf` `gponMacFilterMc` | `-pon_mac_filter_mc` | omci | yes |
| `omci.wan_qos_queues` | `OMCI_WAN_QOS_QUEUE_NUM` | `flash get` | omci | no |
| `omci.port_remapping` | `PORT_REMAPPING` | `flash get` | omci | no |
| `omci.fake_ok` | `OMCI_FAKE_OK` | `flash get` | omci | no |
| `omci.tr069` | `DUAL_MGMT_MODE` | `-m`, `rtk_tr142.ko` | omci | no |
| `omci.log`, `log_mask`, `debug` | `OMCI_LOGFILE(_MASK)`, `OMCI_DBGLVL` | `-f`, `-d` | omci | yes |
| `vlan.mode`, `vid`, `priority` | `VLAN_CFG_TYPE`, `VLAN_MANU_MODE`, `VLAN_MANU_TAG_VID/PRI` | `-iot_*` | omci | yes |
| `host.sds_mode` | `LAN_SDS_MODE` | `/proc/lan_sds/lan_sds_cfg` | reboot + confirm | yes |
| `management.address` | `LAN_IP_ADDR`, `LAN_SUBNET` | `br0` + `rtk_rg_lanInterface_add` | live + confirm | yes |
| `management.vlan` | `LAN_VLAN_ID1` | `br0.<vid>` | live + confirm | yes |
| `switch.storm_control` | (`Init_rg_api` defaults) | shared meter + storm control calls | live | yes |
| `switch.enforce_storm_control` | (`rc.local` loop today) | `odi daemon` | live | yes |
| `switch.max_frame` | `MTU` | `rtk_switch_maxPktLen*` | live | yes |
| `switch.mcast_lookup_miss` | (`startup`) | `rtk_l2_portLookupMissAction_set` | live | no |
| `switch.learning_limit`, `aging` | `BR_AGEING_TIME` | `rtk_l2_*LimitLearning*`, `rtk_l2_aging_set` | live | no |
| `switch.rate_limit.{ingress,egress}` | — | `rtk_rate_port{Igr,Egr}BandwidthCtrlRate_set` | live | no |
| `rg.*` rate limits | — | `/proc/rg/*` | live | no |
| `pon.cdr_reset` | (`pondetect`) | `odi daemon` | live | yes |
| `pon.led_spec` | `PON_LED_SPEC` | `rtk_pon_led_SpecType_set` | reboot | no |
| `loop_detect.*` | `LBD_*` | `rldp_drv.ko` isn't in the image | — | no |
| `system.watchdog` | (`rc34`) | `/proc/watchdog/watchdog_flag` | reboot | yes |
| `ssh.*` | — | dropbear | live | yes |
| `PON_MODE`, `PON_DETECT_ENABLE`, `FIBER_MODE` | | always GPON, detection off | — | fixed |
| `DEVICE_TYPE` | | always bridge | — | fixed |

Not exposed at all: everything WAN, DHCP, DNS, PPP, NAT, firewall, Wi-Fi, VoIP,
TR-069 ACS, web users, EPON.

## CLI

```
odi show [status|identity|pon|optics|counters [lan|pon] [--clear]|omci|config [startup|applied|pending]]
odi set <path> <value>       # edits pending
odi unset <path>             # back to default
odi diff [startup|applied]   # pending vs.
odi apply [--confirm <time>] # pending -> applied; live knobs now, omci knobs restart omci_app
odi confirm                  # keep what the last apply --confirm did
odi rollback                 # undo the last apply now
odi save                     # applied -> startup (odi.toml)
odi import [--from-stock]    # odi.toml from lastgood*.xml
odi upgrade <image> <md5>    # write the inactive bank and arm a trial boot
odi bank [commit|status]
```

`show` never execs anything. `status` is `ponStatus_get`, alarms, SerDes mode,
optics and the management address in one screen; `counters` reads the port MIB
with `rtk_stat_port_get`; `omci` reads `/proc/omci/*` and, only with
`--detail`, runs `omcicli`.

`apply --confirm <time>` saves the current applied and startup configs as the
rollback point, applies, and starts a timer in `odi daemon`. Without
`odi confirm` before it runs out, `odi` restores the rollback point. For a
reboot-class change it also writes the new startup config with a marker; the
next boot runs it, and if it isn't confirmed in time, `odi` restores the old
file and reboots. `odi` requires `--confirm` (default 5 minutes) whenever the
change could cut off management, which covers the lockout traps in
[AGENTS.md](../AGENTS.md#lockout-traps):

| Trap | Guard |
|---|---|
| VLAN filtering enabled while port 0's PVID is 0 | `odi` never enables VLAN filtering on its own; `vlan.mode=pvid` with `vid=0` fails validation |
| A `LAN_SDS_MODE` the host can't link with | `host.sds_mode` is reboot + confirm: the old mode comes back on the following boot if nobody confirms (replaces `sds_confirm` in `rc.local`) |
| `ELAN_MAC_ADDR` without a matching `MAC_KEY` | `identity.mac` and `mac_key` are imported, read-only in v1; when editing is allowed they must change together, under confirm, and `odi daemon` rolls back as soon as `omci_app` logs `mac_check fail` |
| Management address or VLAN | live + confirm |

## OMCI hazards

`omci_app` can change things outside its own process when the OLT asks:

- **Software download**: it writes the image to `/tmp/img.tar` and runs
  `/etc/scripts/fwu_starter.sh`, which runs the `fwu.sh` inside it. With
  `omci.allow_olt_upgrade = false` (default) the new image ships a
  `fwu_starter.sh` that logs and fails, so the OLT sees a failed download.
- **Activate / commit image**: it runs `/bin/nv setenv` on `sw_active`,
  `sw_commit`, `sw_tryactive` and reboots. An OLT commit would make the stock
  bank permanent. The real `nv` moves to `/bin/nv.real`; `/bin/nv` is `odi`,
  which passes `getenv` through and refuses those writes unless `odi` itself
  is upgrading.
- **MIB reset to defaults**: the hsq plugin runs `flash default cs|hs`; the shim
  refuses it.
- **Reboot**: `omci_app` reboots on the OLT's request and writes
  `/proc/load_reboot`. That's legitimate and stays.

## Firmware upgrade

`odi upgrade` does what [tools/flash-inactive-bank.sh](../tools/flash-inactive-bank.sh)
does, without the script: the image is streamed over SSH straight to the
inactive bank's rootfs MTD (no copy in RAM), verified against the padded MD5,
the running kernel is copied to the inactive kernel partition and verified,
and `sw_tryactive` is set. After the reboot, `odi bank commit` sets `sw_commit`
once the new bank is working; a power cycle before that returns to the old
bank. The config is shared, so both banks must accept the same `odi.toml`: the
schema only grows, and unknown keys are kept and reported, not rejected.

## Verify on a stick

Each assumption, and the read-only command that settles it. Run them over SSH
on the current firmware (stock bank where noted).

| Assumption | Command |
|---|---|
| The watchdog runs from a kernel thread once `watchdog_flag=1`, with nothing to feed from userland | `cat /proc/watchdog/watchdog_flag /proc/watchdog/kick_wdg_time /proc/watchdog/wdg_timeout; ps \| grep -i wdg` |
| How much RAM the dropped daemons really use | `for p in $(pidof configd systemd boa udhcpd dnsmasq spppd sfpapp pondetect inetd omci_app); do grep -E 'Name\|VmRSS\|VmData' /proc/$p/status; done` |
| Squashfs block cache share of the slab (1 MiB SSH image vs 256 KiB stock) | `grep -E 'MemFree\|Slab\|SUnreclaim' /proc/meminfo; cat /proc/slabinfo` on each bank |
| RTDRV sockopt layouts above | a static test tool calling `ponStatus_get`, `portPvid_get`, `stat_port_get`, `transceiver_get`, compared with `diag gpon get onu-state`, `diag vlan get pvid port 0`, `diag mib dump counter port 0`, `diag pon get transceiver rx-power` |
| RG init parameters and LAN interface can be captured and replayed | the test tool's `rtk_rg_initParam_get` and `rtk_rg_intfInfo_find` dumps on the stock bank, compared across two boots |
| Optics: `/proc/lan_sds/eeprom` carries live DDM, so no RTDRV call is needed | `cat /proc/lan_sds/eeprom` twice, a minute apart, next to `diag pon get transceiver rx-power` |
| BOSA calibration isn't in `/var/config` | `ls /var/config`; the boot log line `rtkbosa: Use general file` (read `/proc/kmsg` after boot) |
| `sfpapp` and `sfp_app=1` aren't needed for the host to read DDM | `cat /proc/lan_sds/sfp_app`; the host's optical readings with `sfpapp` stopped |
| `omci_app` reaches O5 without `rtk_tr142.ko` and with `-m disable` | on a test boot: `diag gpon get onu-state` |
| `omci_app` can be restarted without a reboot | how the web UI does it: `ps` before and after applying the GPON form |
| What `omci_app` runs through `flash` | `flash` replaced by a logging wrapper on a test image, then a full OMCI provisioning |
| `/proc/power_flag` and `port_range_used_by_ps` semantics | `cat /proc/power_flag /proc/rg/port_range_used_by_ps` |
| `/proc/rg` rate-limit knobs | `ls /proc/rg; cat /proc/rg/<name>` for the BC/unknown-DA/unlearned-SA entries |
| Which `/proc/omci/*` entries `read()` returns data from | `for f in /proc/omci/*; do echo "== $f"; cat $f; done` |
| Management works without `/proc/rtl8686gmac/dev_port_mapping` being re-written after `omci_app` (which also writes it) | `cat /proc/rtl8686gmac/dev_port_mapping` after O5 |
| The kernel emulates `lwl`/`lwr`/`swl`/`swr` (`librtk.so`, `busybox` and uClibc use them) | `cat /proc/cpuinfo`; an unaligned-load test binary built without `-fno-expensive-optimizations` |

## Building

Not part of this design: the build reuses [tools/dropbear/](../tools/dropbear/)
(toolchain, musl patch) for `odi`, assembles the keep set from a dumped stock
rootfs (no vendor files are committed), and packs it with
`-comp lzma -b 131072 -all-root -no-xattrs`.
