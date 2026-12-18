# DFP-34X-2IY3

The 2IY3 is the DFP-34X variant currently sold, labelled `XPON ONU STICK`,
`1.25/2.5G`. It runs a newer home-gateway style firmware than the 2C3 the rest
of this guide was written on, ships in **router** mode and has **no SSH
server**. This page covers the 2IY3 on its stock firmware (the stock base
yMod is built on): what differs and how to set it up. Everything else in
[stock-firmware.md](stock-firmware.md) applies. To replace the firmware with
yMod, see the [README](../README.md).

| | |
|---|---|
| Label | `DFP-34X-2IY3`, serial `XPONxxxxxxxx` |
| SoC | Realtek RLX core, kernel reports `system type: RTL8672` |
| Firmware | bank 1 `V1.1.4-250620` (running, committed), bank 0 `V1.1.8-240408` |
| Kernel / userland | Linux 2.6.30.9, BusyBox 1.12.4, uClibc 0.9.30.3 |
| Flash | same layout as the 2C3 ([firmware-mod.md](firmware-mod.md)): 240K config, 2 × (1328K kernel + 2512K rootfs) |
| Host interface | runs `SGMII Force`; links at 1G in a MikroTik CCR SFP cage with auto-negotiation left on |

## Defaults

- Management IP `192.168.1.1/24`, web UI on port 80, `admin` / `admin`.
- Telnet on port 23 (same login). **No SSH**: the `V1.1.4` image has no
  dropbear; the `V1.1.8` image in bank 0 has dropbear 0.48 with only
  `ssh-rsa`/DSS, SHA-1 and password login.
- `DEVICE_TYPE=1` (router). It must be changed to bridge, see below.
- **Fiber Reset is enabled**: unplugging and replugging the fibre 5–6 times in
  30 seconds restores factory settings (except LOID and PLOAM password).
- A DHCP server runs on the LAN side; harmless on a link to a router.

Give the router an address in the stick's subnet on the port facing it, and
masquerade towards it so other hosts can reach the stick ([mikrotik.md](mikrotik.md)).

## Telnet: one session, and it sticks

telnetd allows a single session. A connection closed without logging in cleanly
(a port scan, a TCP probe, a script that gives up) holds the slot: every new
connection is accepted and immediately closed until the stick reboots.

Don't probe port 23, and drive the stick through one long-lived session:
[tools/stick-telnet-bridge.py](../tools/stick-telnet-bridge.py) logs in once and
runs commands through it; [tools/stick-nc.py](../tools/stick-nc.py) moves files
with netcat over it (partition dumps, uploads).

```sh
export STICK=10.0.2.1 STICK_ASKPASS=~/.ssh/stick-askpass.sh   # prints the password
python tools/stick-telnet-bridge.py serve &
python tools/stick-telnet-bridge.py run 'cat /proc/cmdline'
python tools/stick-telnet-bridge.py quit
```

After a Fiber Reset or a web-UI factory reset the bridge's session can be reset
on its first command, which then blocks telnet until a reboot. In that state use
[tools/stick-telnet-oneshot.py](../tools/stick-telnet-oneshot.py) instead: it
logs in, runs one command and logs out cleanly each time, and uploads files to
`/var/tmp` with netcat and an MD5 check. Don't log in while the stick is still
booting: wait for ping, then about a minute more.

```sh
python tools/stick-telnet-oneshot.py run 'flash get DEVICE_TYPE'
python tools/stick-telnet-oneshot.py push rootfs.bin tools/flash-inactive-bank.sh
```

The shell is root. `flash` and `mib` live in `/etc/scripts`, which is on the
telnet shell's `PATH` but not on an SSH login's: use `export PATH=$PATH:/etc/scripts`.

## Setup

All of it is `flash set` from the shell, then `mib commit`, a few seconds'
wait and a reboot. Values are placeholders; take them from the ONT label.

```sh
# identity (see stock-firmware.md)
flash set GPON_SN HWTCxxxxxxxx
flash set PON_VENDOR_ID HWTC
flash set HW_SERIAL_NO 48575443xxxxxxxx
flash set HW_CWMP_PRODUCTCLASS <ONT model>
flash set GPON_ONU_MODEL <ONT model>
flash set OUI <first 6 hex digits of the ONT's MAC>

flash set OMCI_OLT_MODE 1        # Huawei OLT, see huawei.md
flash set DEVICE_TYPE 0          # bridge: required

flash set VLAN_CFG_TYPE 1        # manual VLAN, PVID mode
flash set VLAN_MANU_MODE 1
flash set VLAN_MANU_TAG_VID <service vid>
flash set VLAN_MANU_TAG_PRI 0

flash set LAN_IP_ADDR <management ip>   # takes effect at the reboot
mib commit
```

Then web UI → GPON Settings → *Fiber Reset: Disable*, Apply. Applying that
form restarts OMCI, which drops a running WAN session without notice; do it
before bringing the WAN up, or the BNG may refuse new sessions until the stale
one times out.

The router runs its WAN client untagged on the SFP port. The stick answers on
its management IP untagged as well.

For a Calix AXOS OLT, see the untested notes in
[calix-axos.md](calix-axos.md#dfp-34x-2iy3).

### Why bridge mode

`DEVICE_TYPE` is passed to `omci_app` as `-t bridge|router|hybrid`. In router
mode the OLT's service is handed to the stick's own WAN interfaces (`nas0_0`,
a bridged WAN profile on VLAN 41 out of the box) and no hardware path from the
SFP side to the PON is built. The stick reaches O5, the OLT provisions its GEM
ports and VLAN filters, and nothing passes: `diag gpon show counter flow <n>`
stays at zero. In bridge mode OMCI programs the switch directly, as on the 2C3.

### Why PVID and not transparent

In manual transparent mode this firmware is asymmetric: frames the router tags
with the service VLAN go upstream tagged, but the switch strips the tag on the
way down (`diag vlan get vlan-table vid <vid>`: the LAN port is an untagged
member). A WAN client on a VLAN interface never sees the replies. PVID mode
tags upstream and untags downstream, so the router stays untagged both ways.

Neither the ONT's software nor hardware version strings were needed on a
Huawei OLT; identity, OUI and product class were enough.

## Adding key-only SSH

[ssh-firmware.md](ssh-firmware.md) builds a static dropbear for this CPU and
adds it to the stick's own rootfs together with the repo's boot hook, then
flashes it with the usual try-boot and commit.

## SNMP

The firmware has an SNMP settings page (`snmp.asp`) but no SNMP agent. A
MikroTik host reads the stick's optical diagnostics (temperature, TX/RX power)
over the SFP bus and exposes them through its own SNMP.
