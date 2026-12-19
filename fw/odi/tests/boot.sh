#!/bin/sh
# Boot-path tests: odi init, odi daemon, the flash shim, odi import and
# odi system firmware, with odi-host (fake backend) on a fake root.
# usage: sh tests/boot.sh ./odi-host
set -u

ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
T=$(mktemp -d "${TMPDIR:-.}/odi-boot.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
R=$T/root
export ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_LOG="$T/log" ODI_NO_TIMER=1
export ODI_BAKED_KEYS="$T/baked_keys" ODI_FAKE_ROOT="$R" ODI_DEVLOG="$T/devlog"
fails=0 n=0

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "FAIL: $*" >&2; }
run() {
	want=$1; shift
	# each init here follows a boot that was healthy, unless a test counts
	# boots (safe mode): KEEP_BOOTS=1
	[ "$1" != init ] || [ -n "${KEEP_BOOTS:-}" ] || rm -f "$ODI_CONFIG_DIR/odi.boots"
	"$ODI" "$@" >"$T/out" 2>&1 </dev/null
	rc=$?
	if [ "$rc" = "$want" ]; then ok; else bad "odi $* -> rc $rc, want $want"; cat "$T/out" >&2; fi
}
# has/lacks on a file that is not there fail: a missing file proves nothing
has() { if [ ! -e "$2" ]; then bad "no file $2 (has $1)"; elif grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
lacks() { if [ ! -e "$2" ]; then bad "no file $2 (lacks $1)"; elif grep -q -- "$1" "$2"; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
exists() { if [ -e "$1" ]; then ok; else bad "missing $1"; fi; }
absent() { if [ -e "$1" ]; then bad "should not exist: $1"; else ok; fi; }
same() { if cmp -s "$1" "$2"; then ok; else bad "$1 differs from $2"; fi; }
# reboot: RAM (the run directory) is gone, the log starts empty, the clock
# is back to where it starts (the host's, in these tests)
reboot() { rm -rf "${T:?}/run" "$R/fake/clock" "$R/proc/mounts"; : >"$T/log"; }

# The 2IY3 flash layout (sizes scaled down: 16 KiB kernels, 64 KiB rootfs).
mkdir -p "$R/proc" "$R/etc" "$R/dev" "$T/cfg"
# the image's patched ME 171 and rate-limiter libraries and pf_rg (extvlan.h)
mkdir -p "$R/lib/odi" && echo patched >"$R/lib/odi/mib_ExtVlanTagOperCfgData.so" &&
	echo patched >"$R/lib/odi/mib_Dot1RateLimiter.so" && echo patched >"$R/lib/odi/pf_rg.ko"
cat >"$R/proc/mtd" <<'EOF'
dev:    size   erasesize  name
mtd0: 00040000 00001000 "boot"
mtd1: 00000400 00001000 "env"
mtd3: 00100000 00001000 "config"
mtd4: 00004000 00001000 "k0"
mtd5: 00010000 00001000 "r0"
mtd6: 00004000 00001000 "k1"
mtd7: 00010000 00001000 "r1"
EOF
echo "console=ttyS0,57600 root=31:5 rootfstype=squashfs" >"$R/proc/cmdline"
echo "V2.0.0-odi" >"$R/etc/version"
printf 'mib v1\n' >"$R/etc/omci_mib.cfg"
printf 'opt v1\n' >"$R/etc/omci_custom_opt.conf"
head -c 16384 /dev/urandom >"$R/dev/mtd4"
head -c 16384 /dev/zero | tr '\0' '\377' >"$R/dev/mtd6"
head -c 65536 /dev/zero >"$R/dev/mtd5"
head -c 65536 /dev/zero >"$R/dev/mtd7"

# -- config partition does not mount: never formatted, defaults, SSH up
FAKE_MOUNT_FAIL=1 run 1 init
has 'mount /dev/mtdblock3 jffs2 on' "$T/log"
has 'NOT formatting it' "$T/out"
has 'no odi.toml: built-in defaults' "$T/out"
exists "$T/run/config-unmounted"
exists "$T/run/applied.toml"
has 'run /bin/dropbearkey -t ed25519 -f ' "$T/log"
has 'omci_app not started: identity.gpon_sn is not set' "$T/out"
has 'bridge br0 eth0.2 mac kernel' "$T/log"
has 'mgmt 192.168.1.1/24' "$T/log"
has '^rg rtk_rg_lanInterface_add @0=00000002 @4=00e04c86 @8=70010000 @c=c0a80101 ' "$T/log"
lacks 'flash_eraseall\|mkfs\|erase' "$T/log"
run 0 set identity.gpon_sn ABCD12345678
run 1 config apply
has 'config partition is not mounted: reboot keys' "$T/out"
rm "$T/run/pending.toml"
run 1 config save
has 'config partition is not mounted' "$T/out"
absent "$T/cfg/odi.toml"

# -- first boot after stock: the stock XML is imported into odi.toml
reboot
cat >"$T/cfg/lastgood_hs.xml" <<'EOF'
<Config_Information_File_8671>
<Dir Name="HW_MIB_TABLE">
	<Value Name="GPON_SN" Value="WXYZ00000001"/>
	<Value Name="ELAN_MAC_ADDR" Value="02aabbccdd01"/>
	<Value Name="MAC_KEY" Value="00112233445566778899aabbccddeeff"/>
	<Value Name="LAN_SDS_MODE" Value="1"/>
</Dir>
</Config_Information_File_8671>
EOF
cat >"$T/cfg/lastgood.xml" <<'EOF'
<Config_Information_File_8671>
<Dir Name="MIB_TABLE">
	<Value Name="GPON_PLOAM_PASSWD" Value="0a1b2c"/>
	<Value Name="LOID" Value="us&amp;r1"/>
	<Value Name="OMCI_OLT_MODE" Value="1"/>
	<Value Name="VLAN_CFG_TYPE" Value="1"/>
	<Value Name="VLAN_MANU_MODE" Value="1"/>
	<Value Name="VLAN_MANU_TAG_VID" Value="100"/>
	<Value Name="VLAN_MANU_TAG_PRI" Value="0"/>
</Dir>
</Config_Information_File_8671>
EOF
run 0 init
has 'imported 10 stock settings' "$T/out"
has 'gpon_sn = "WXYZ00000001"' "$T/cfg/odi.toml"
has 'mac = "02:aa:bb:cc:dd:01"' "$T/cfg/odi.toml"
# stock omci_app reads GPON_PLOAM_PASSWD as hex: odi's 20 digits
has 'ploam_password = "0a1b2c00000000000000"' "$T/cfg/odi.toml"
has 'loid = "us&r1"' "$T/cfg/odi.toml"
has 'sds_mode = "auto"' "$T/cfg/odi.toml"
has 'olt_mode = "huawei"' "$T/cfg/odi.toml"
has 'mode = "pvid"' "$T/cfg/odi.toml"
absent "$T/run/config-unmounted"
# auto boots in 0, what stock 2IY3's runlansds.sh writes (its
# LAN_SDS_MODE); boa's search then takes over (odi daemon)
has 'write /proc/lan_sds/lan_sds_cfg 0' "$T/log"
# stock runlansds.sh: sfp_app 1 right after the SerDes mode
order=$(grep 'write /proc/lan_sds/' "$T/log" | tr '\n' ,)
if [ "$order" = "write /proc/lan_sds/lan_sds_cfg 0,write /proc/lan_sds/sfp_app 1," ]; then ok; else bad "lan_sds writes: $order"; fi
has 'write /proc/rg/proc_to_pipe 1' "$T/log"
has 'insmod /lib/modules/omcidrv.ko' "$T/log"
has 'insmod /lib/modules/pf_rg.ko' "$T/log"
has 'bridge br0 eth0.2 mac 02:aa:bb:cc:dd:01' "$T/log"
# br0's MAC on eth0.2 before it joins br0 (Linux 2.6.30's bridge receives
# unicast only for a port's own MAC)
has "eth0.2's MAC 02:aa:bb:cc:dd:01 (br0's, so the bridge receives unicast to it)" "$T/out"
order=$(grep -E '^(setmac|bridge) ' "$T/log" | tr '\n' ,)
if [ "$order" = "setmac eth0.2 02:aa:bb:cc:dd:01,bridge br0 eth0.2 mac 02:aa:bb:cc:dd:01," ]; then ok; else bad "port MAC order: $order"; fi
# RG, byte for byte as stock's Init_rg_api, Init_RG_ELan and
# RTK_RG_gatewayService_add build them (boot.c), for the factory-default
# management address: word 0 0x70000000, VLANs 4001 4002 4000 4005 4012;
# a v4+v6 interface with br0's MAC, 192.168.1.1/24, ports 0x19 (port 0
# and the CPU port 3 untagged), VLAN 4009, priority -1, MTU 1500, index -1 in; DNS and NTP
rg_init='rg rtk_rg_initParam_set @0=70000000 @4=00000fa1 @8=00000fa2 @c=00000fa0 @10=00000fa5 @14=00000fac'
rg_lan='rg rtk_rg_lanInterface_add @0=00000002 @4=02aabbcc @8=dd010000 @c=c0a80101 @10=ffffff00 @28=00000019 @2c=00000009 @30=00000fa9 @38=ffffffff @3c=000005dc @48=ffffffff'
rg_dns='rg rtk_rg_gatewayServicePortRegister_add @0=00000001 @4=00350000 @8=00000001'
rg_ntp='rg rtk_rg_gatewayServicePortRegister_add @0=00000001 @4=007b0000 @8=00000001'
# Init_rg_api's control-packet ACLs that odi adds (boot.c), each
# action QoS (3), weight 400: priority 7 (qos 0x80) or share meter 14
# (qos 0x20); ports 0x1 LAN, 0x4 PON, 0x8 CPU
a='rg rtk_rg_aclFilterAndQos_add'
q7='@154=00000003 @158=00000080 @160=00000007'
qm='@154=00000003 @158=00000020 @160=0e000000'
arp='@4=00000089 @c=00000190 @10=00000001 @34=00000806'
acl_me="$a $arp @68=000002aa @6c=bbccdd01 @118=0000ffff @11c=ffffffff @124=0000ffff $q7"
acl_bc="$a $arp @68=0000ffff @6c=ffffffff @118=0000ffff @11c=ffffffff @124=0000ffff $q7"
acl_dhcp="$a @0=00000040 @4=00008401 @c=00000190 @10=00000005 @c4=00430044 @10c=00010000 $q7"
d6='@0=00000080 @4=00018009 @c=00000190 @10=00000005 @34=000086dd'
acl_6c="@c0=02230223 @c4=02220222 @10c=00000001"
acl_6s="@c0=02220222 @c4=02230223 @10c=00000001"
acl_sn="$a @0=00000190 @4=00000001 @c=00000190 @10=00000004 @f4=0000ff02 @100=0001ff00 @10c=00000001 @140=ffffffff @144=ffffffff @148=ffffffff @14c=ff000000 $q7"
acl_all="$a @0=00000190 @4=00000001 @c=00000190 @10=00000004 @f4=0000ff02 @104=00010000 @10c=00000001 @140=ffffffff @144=ffffffff @148=ffffffff @14c=ffffffff $q7"
acl_pd="$a @4=00000009 @c=00000190 @10=00000005 @34=00008863 @124=0000ffff $q7"
acl_ps="$a @0=000000c0 @4=00000009 @c=00000190 @10=00000005 @34=00008864 @124=0000ffff $q7"
acl_cpu="$a @4=00000009 @c=00000190 @10=00000008 @34=00000806 @124=0000ffff $q7"
acls="$acl_me,$acl_bc,$acl_dhcp,set 13253 len 12,rg rtk_rg_shareMeter_set 14 80 1,$a $d6 $acl_6c $qm,$a $d6 $acl_6s $qm,$a $d6 $acl_6c $q7,$a $d6 $acl_6s $q7,$acl_sn,$acl_all,$acl_pd,$acl_ps,$acl_cpu"
# the management trap: LAN port (0x1) and br0's MAC (0x80) -> trap to
# the protocol stack (4), weight 500, after the gateway service ports
rg_trap="$a @4=00000081 @c=000001f4 @10=00000001 @68=000002aa @6c=bbccdd01 @118=0000ffff @11c=ffffffff @154=00000004"
# the pins' ARP copy: LAN port (0x1) and ethertype (0x8) 0x0806 -> trap
# to the protocol stack (4), weight 500, after the address
rg_arp="$a @4=00000009 @c=000001f4 @10=00000001 @34=00000806 @124=0000ffff @154=00000004"
has "^$rg_init\$" "$T/log"
has "^$rg_lan\$" "$T/log"
has "^$rg_trap\$" "$T/log"
has 'management trap: LAN port -> 02:aa:bb:cc:dd:01 to the CPU (action 4)' "$T/out"
has 'RG LAN interface 0: 192.168.1.1/24, vlan 4009, untagged on the host port' "$T/out"
# stock's order: flood2CPU, initParam_set, port range, proc_to_pipe,
# storm control, the ACLs (the meter before the DHCPv6 ones), omcidrv,
# pf_rg; then br0, dev_port_mapping, the LAN interface, the gateway
# service ports, the management trap, the address, the ARP copy
order=$(grep -E '^(write /proc/rg/|rg |set 1272[5-9] |set 12732 |set 13253 |insmod |bridge |write /proc/rtl8686gmac|mgmt )' "$T/log" |
	sed 's/^set 127[23][0-9] .*/storm/; s/^mgmt .*/mgmt/' | uniq | tr '\n' ,)
want="write /proc/rg/layer2LookupMissFlood2CPU 1,$rg_init,write /proc/rg/port_range_used_by_ps 10000 12000,write /proc/rg/proc_to_pipe 1,storm,$acls,insmod /lib/modules/omcidrv.ko,insmod /lib/modules/pf_rg.ko,bridge br0 eth0.2 mac 02:aa:bb:cc:dd:01,write /proc/rtl8686gmac/dev_port_mapping 0 eth0.2,$rg_lan,$rg_dns,$rg_ntp,$rg_trap,mgmt,$rg_arp,"
if [ "$order" = "$want" ]; then ok; else bad "RG order: $order"; fi
has 'omci_restart /bin/omci_app -s WXYZ00000001 .* -p 0a1b2c00000000000000 -l us&r1 .*-iot_vid 100 ' "$T/log"
has 'omci_app started' "$T/out"
has 'done, 0 failures' "$T/out"
# stock startup's laser pin writes: TX power (0), then TX disable (13),
# both cleared, after omci_app starts (boot.c)
order=$(grep -n 'omci_restart\|gpio pin' "$T/log" | cut -d: -f2- | sed 's/^omci_restart .*/omci/' | tr '\n' ,)
if [ "$order" = "omci,gpio pin 0 databit 0,gpio pin 13 databit 0," ]; then ok; else bad "laser pins: $order"; fi
# stock startup's PON LED spec (startPON): once, stock's value 0 in the
# 12-byte buffer (opt 13719), after omci_app and just before the pins
order=$(grep 'omci_restart\|set 13719\|pon led\|gpio pin 0' "$T/log" | sed 's/^omci_restart .*/omci/' | tr '\n' ,)
if [ "$order" = "omci,set 13719 len 12,pon led buf 00000000 00000000 00000000,gpio pin 0 databit 0," ]; then ok; else bad "PON LED: $order"; fi
# stock startup's unknown IPv4 multicast flood: PON, then LAN, type
# ip-mcast (0), action forward (0), after the laser pins
order=$(grep 'gpio pin\|lookup-miss' "$T/log" | tr '\n' ,)
if [ "$order" = "gpio pin 0 databit 0,gpio pin 13 databit 0,lookup-miss port 2 type 0 action 0,lookup-miss port 0 type 0 action 0," ]; then ok; else bad "lookup-miss: $order"; fi
same "$R/etc/omci_mib.cfg" "$T/cfg/omci_mib.cfg"
has '^0 00000080 3$' "$T/cfg/omci_custom_opt.conf"
has '^3 00100000 c$' "$T/cfg/omci_custom_opt.conf"
has 'write /proc/watchdog/watchdog_flag 1' "$T/log"
# MAC table: RG owns the switch's learning, ageing and flush; with no
# learning limit odi makes no MAC table call
lacks 'set 13239 len 12\|set 1082[0-9] len 516' "$T/log"
# the next boot does not import again, and the host key is kept
cp "$T/cfg/odi.toml" "$T/before"
: >"$T/cfg/dropbear_ed25519_host_key"
reboot
run 0 set system.watchdog false
run 0 set switch.learning_limit 64
run 0 config apply --confirm 5m
run 0 config confirm
run 0 config save
reboot
run 0 init
lacks 'imported' "$T/out"
has 'learning limit 64 on lan, then drop' "$T/out"
lacks 'dropbearkey' "$T/log"
# (a debug build sets the flag early on every boot, before the config is
# read: tests/debug.sh; the watchdog step itself is still skipped)
if [ "${ODI_DEBUG_BUILD:-}" = 1 ]; then
	lacks 'odi init: watchdog' "$T/out"
else
	lacks 'watchdog_flag' "$T/log"
fi

# -- omci files: a DEBUG_MODE copy is kept, others follow the image
printf 'mib v2\n' >"$R/etc/omci_mib.cfg"
printf 'opt v1\n# DEBUG_MODE=1\n' >"$T/cfg/omci_custom_opt.conf"
reboot
run 0 init
same "$R/etc/omci_mib.cfg" "$T/cfg/omci_mib.cfg"
has 'DEBUG_MODE=1' "$T/cfg/omci_custom_opt.conf"
has 'DEBUG_MODE set: kept' "$T/out"
# omci.feature_options and omci.mib_cfg: written at boot, not on apply
# (what omci_app reads before the reboot stays what this boot runs)
rm "$T/cfg/omci_custom_opt.conf"
run 0 set omci.feature_options 'rdp:00000020=2'
run 0 set omci.mib_cfg '! 277 65280 0x01' '277 65281 0x02'
run 0 config apply
has 'omci_app: takes effect at the next boot' "$T/out"
absent "$T/cfg/omci_custom_opt.conf"
has '^mib v2$' "$T/cfg/omci_mib.cfg"
lacks '277 6528' "$T/cfg/omci_mib.cfg"
run 0 config save
rm "$T/cfg/omci_mib.cfg"
reboot
run 0 init
has '^277 65281 0x02$' "$T/cfg/omci_mib.cfg"
has '^1 00000020 2$' "$T/cfg/omci_custom_opt.conf"
run 0 show omci
has 'features *rdp:00000020=2' "$T/out"
has 'mib cfg *2 lines added' "$T/out"

# -- the fake-hwclock: restored before anything starts, saved on reboots
reboot
rm -f "$T/cfg/odi.clock"
run 0 init
has 'no saved time' "$T/out"
lacks 'clock step' "$T/log"
has 'state=unsynced' "$T/run/time"
run 0 clock save
absent "$T/cfg/odi.clock"  # a 1970 clock is never saved
future=$(($(date +%s) + 86400))
echo "$future" >"$T/cfg/odi.clock"
reboot
run 0 init
has 'clock restored to' "$T/out"
has 'clock step ' "$T/log"
# after the config partition, before the config and omci_app
if awk '/odi init: config partition/{p=NR} /odi init: clock$/{c=NR} /odi init: config$/{k=NR}
	/omci_app started/{o=NR} END{exit !(p && p<c && c<k && k<o)}' "$T/out"; then ok; else
	bad "clock restore out of order"; cat "$T/out" >&2; fi
if awk '/clock step/{c=NR} /omci_restart/{o=NR} END{exit !(c && c<o)}' "$T/log"; then ok; else
	bad "clock step after omci_app"; fi
has 'state=restored' "$T/run/time"
run 0 show time
has 'restored, not synced' "$T/out"
# odi init's lines go to the kernel log too, for odi daemon
has '^<6>odi init: clock$' "$T/run/dev-kmsg"
has '^<6>odi init: done, 0 failures' "$T/run/dev-kmsg"
# the shutdown hook saves it (it moved on since the restore)
sleep 1
run 0 clock save
saved=$(cat "$T/cfg/odi.clock")
if [ "$saved" -gt "$future" ]; then ok; else bad "odi.clock $saved, not past $future"; fi
echo junk >"$T/cfg/odi.clock"
reboot
run 0 init
has 'no saved time' "$T/out"
echo "$future" >"$T/cfg/odi.clock"
reboot
FAKE_CLOCK_FAIL=1 run 1 init
has 'setting the clock to .* failed' "$T/out"
has '^<3>odi init:   setting the clock' "$T/run/dev-kmsg"
has 'state=unsynced' "$T/run/time"

# -- leftovers from the last boot are cleared
mkdir -p "$T/run"
echo 'OMCI_FAKE_OK=0' >"$T/run/flash-set"
run 0 set omci.tm_option 1
exists "$T/run/pending.toml"
reboot
mkdir -p "$T/run"
echo 'OMCI_FAKE_OK=0' >"$T/run/flash-set"
run 0 init
absent "$T/run/pending.toml"
absent "$T/run/flash-set"

# -- rst2dfl=1: odi.toml moved aside (not deleted), defaults, no re-import
cp "$T/cfg/odi.toml" "$T/saved"
echo "console=ttyS0,57600 root=31:5 rst2dfl=1" >"$R/proc/cmdline"
reboot
run 1 init
has 'rst2dfl=1: odi.toml moved' "$T/out"
same "$T/saved" "$T/cfg/odi.toml.rst2dfl"
absent "$T/cfg/odi.toml"
lacks 'imported' "$T/out"
has 'no odi.toml: built-in defaults' "$T/out"
echo "console=ttyS0,57600 root=31:5" >"$R/proc/cmdline"
mv "$T/cfg/odi.toml.rst2dfl" "$T/cfg/odi.toml"

# -- a broken odi.toml: defaults, SSH up
cp "$T/cfg/odi.toml" "$T/saved"
echo 'this is = = not toml' >"$T/cfg/odi.toml"
reboot
run 1 init
has 'running on built-in defaults' "$T/out"
has 'mgmt 192.168.1.1/24' "$T/log"
cp "$T/saved" "$T/cfg/odi.toml"

# -- an unconfirmed --confirm across two boots: the previous startup returns
reboot
run 0 init
cp "$T/cfg/odi.toml" "$T/prev"
run 0 set host.sds_mode 1000base-x
run 0 config apply --confirm 5m
reboot
run 0 init
has 'trial boot' "$T/out"
has 'write /proc/lan_sds/lan_sds_cfg 1' "$T/log"
# power-cycled without a confirm: restored before anything is applied
reboot
run 0 init
has 'startup config restored' "$T/out"
same "$T/cfg/odi.toml" "$T/prev"
lacks '^reboot' "$T/log"
has 'write /proc/lan_sds/lan_sds_cfg 0' "$T/log"
lacks 'lan_sds_cfg 1' "$T/log"

# -- odi sshd
ODI_SSHD_DRYRUN=1 run 0 sshd
has "^/bin/dropbear -F -E -s -p 22 -r $T/cfg/dropbear_ed25519_host_key\$" "$T/out"

# -- the flash shim (omci_app's `flash get`)
ln -s "$ODI" "$T/flash"
fl() { "$T/flash" "$@" >"$T/out" 2>&1; echo $? >"$T/rc"; }
fl get GPON_SN
has '^GPON_SN=WXYZ00000001$' "$T/out"
fl get PON_VENDOR_ID
has '^PON_VENDOR_ID=WXYZ$' "$T/out"
fl get ELAN_MAC_ADDR
has '^ELAN_MAC_ADDR=02aabbccdd01$' "$T/out"
fl get MAC_KEY
has '^MAC_KEY=00112233445566778899aabbccddeeff$' "$T/out"
fl get OMCC_VER
has '^OMCC_VER=134$' "$T/out"
fl get OMCI_SW_VER2
has '^OMCI_SW_VER2=V1R007C00S001$' "$T/out"
fl get NO_SUCH_KEY
has '^\[ERR\] entry(NO_SUCH_KEY) get failed$' "$T/out"
has '^0$' "$T/rc"
fl set OMCI_FAKE_OK 0
has '^OMCI_FAKE_OK=0$' "$T/out"
fl get OMCI_FAKE_OK
has '^OMCI_FAKE_OK=0$' "$T/out"
fl set OMCI_FAKE_OK 1
fl get OMCI_FAKE_OK
has '^OMCI_FAKE_OK=1$' "$T/out"
fl default cs
has '^1$' "$T/rc"
has 'refused' "$T/out"
fl all
if [ "$(wc -l <"$T/out")" = 16 ]; then ok; else bad "flash all: $(wc -l <"$T/out") lines"; fi
has '^PORT_REMAPPING=00,01,00,00$' "$T/out"
run 0 flash get HW_HWVER
has '^HW_HWVER=RTL960x$' "$T/out"
# generic mode: versions from the U-Boot env; the unset one is stock
# 2IY3's version, not the image's /etc/version (V2.0.0-odi here)
# (reboot-class: the shim answers what this boot runs until the reboot)
run 0 set omci.olt_mode generic
run 0 config apply
fl get OMCI_SW_VER1
has '^OMCI_SW_VER1=V1R007C00S001$' "$T/out"
reboot
run 0 init
fl get OMCI_SW_VER1
has '^OMCI_SW_VER1=V1$' "$T/out"
fl get OMCI_SW_VER2
has '^OMCI_SW_VER2=V1.1.4-250620$' "$T/out"
# bad usage is exit 2, as for odi
fl
has '^2$' "$T/rc"
has '^usage: flash ' "$T/out"
fl set OMCI_FAKE_OK
has '^2$' "$T/rc"
fl set bad-key 1
has '^2$' "$T/rc"

# -- odi import: into the pending config, for review
run 0 set identity.gpon_sn ABCD12345678
run 0 config apply
# (an omci key: written to odi.toml, the startup config, from here on)
run 0 import
has 'imported into the pending config' "$T/out"
run 0 config diff
has 'identity.gpon_sn *"ABCD12345678" -> "WXYZ00000001"' "$T/out"
rm "$T/run/pending.toml"
mv "$T/cfg/lastgood.xml" "$T/cs.xml"
mv "$T/cfg/lastgood_hs.xml" "$T/hs.xml"
run 1 import
has 'no stock settings' "$T/out"
printf '\001\002garbage\n' >"$T/cfg/lastgood.xml"
run 1 import
has 'encrypted?' "$T/out"
rm "$T/cfg/lastgood.xml"

# -- odi daemon
reboot
run 0 init
: >"$T/log"
run 0 daemon --passes 10
has 'odi daemon: started' "$T/out"
has 'odi daemon: stopped' "$T/out"
lacks 'omci_restart\|set \|^rg ' "$T/log"
absent "$T/run/daemon.pid"
# the kernel's messages for user app 5 (stock sfpapp): the daemon takes
# them, so the kernel's send to user app (5) does not fail
run 0 show status
has '^sfp app     registered, nothing from the kernel yet$' "$T/out"
printf '3 3 1\n' >"$R/fake/sfp-app"
run 0 daemon --passes 3
run 0 show status
has '^sfp app     3 messages for stock sfpapp dropped (last command 1)$' "$T/out"
echo err >"$R/fake/sfp-app"
run 0 daemon --passes 2
run 0 show status
has '^sfp app     not registered: ' "$T/out"
rm "$R/fake/sfp-app"
# the management trap gone from RG (OMCI): added again with br0's MAC
# (the fake kernel's); a table that never shows it: 3 tries, then quiet
: >"$T/log"
FAKE_RG_ACL_GONE=1 run 0 daemon --passes 10
has 'management trap is gone from RG' "$T/out"
has "^$a @4=00000081 @c=000001f4 @10=00000001 @68=000000e0 @6c=4c867001 @118=0000ffff @11c=ffffffff @154=00000004\$" "$T/log"
: >"$T/log"
FAKE_RG_ACL_GONE=1 run 0 daemon --passes 60
if [ "$(grep -c '^rg rtk_rg_aclFilterAndQos_add @4=00000081 ' "$T/log")" = 3 ]; then ok; else bad "want 3 trap re-adds"; fi
has 'management trap did not stay after 3 tries; no longer checked' "$T/out"
# and the ARP copy likewise
if [ "$(grep -c "^$rg_arp\$" "$T/log")" = 3 ]; then ok; else bad "want 3 ARP copy re-adds"; fi
has 'the ARP copy did not stay after 3 tries; no longer checked' "$T/out"

# -- the management pins (pin.h): odi init puts br0's MAC static on the
# CPU port (3) in VLAN 4009 and the LAN port's PVID, by VLAN (IVL, flags
# 0x44) and by its FID (0x4, one for both here: FID 0), and the ARP copy
# (an RG ACL: no raw switch ACL, which the 2IY3 refuses with pf_rg
# loaded, as the fake does)
reboot
run 0 init
has "odi init:   management pin: br0's MAC static on the CPU port in VLAN 4009/fid 0, 1/fid 0$" "$T/out"
has 'odi init:   ARP copy: ARP from the LAN port to the protocol stack (RG ACL, weight 500, action 4)$' "$T/out"
has "^$rg_arp\$" "$T/log"
lacks '^acl ' "$T/log"
has '^l2 add vid 4009 fid 0 port 3 flags 0x44$' "$T/log"
has '^l2 add vid 4009 fid 0 port 3 flags 0x4$' "$T/log"
has '^l2 add vid 1 fid 0 port 3 flags 0x44$' "$T/log"
if [ "$(grep -c '^l2 add ' "$T/log")" = 3 ]; then ok; else bad "want 3 L2 adds (the FID entry once)"; fi
has 'done, 0 failures' "$T/out"
absent "$T/run/arp-copy-fails"
# odi show and odi probe show them (the fake's RG table has the ARP copy
# at index 1)
run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 4 of 4 in VLAN 4009 and 1 (LAN PVID), ARP copy RG ACL 1 ok (unverified)$' "$T/out"
run 0 probe
has '^pin l2 vlan 4009 ivl 4009: ok (port=3 flags=0x44 index=' "$T/out"
has '^pin l2 vlan 1 fid 0: ok (port=3 flags=0x4 index=' "$T/out"
has '^pin arp rg-acl 1: ok (ports=0x1 ethertype=0x806 action=4)$' "$T/out"
# and the switch ACL entries in use: RG's alone (the fake's 0..3, 94, 95)
has '^acl 94 template=0 ports=0x4 ' "$T/out"
lacks '^acl [0-9]* template=0 ports=0x1 ' "$T/out"
has '^acl entries in use: 6 of 96 read$' "$T/out"
# the daemon: all there, nothing added
: >"$T/log"
run 0 daemon --passes 10
lacks '^l2 add\|^acl \|^rg \|^bridge ' "$T/log"
lacks 'management pin\|ARP copy\|eth0.2' "$T/out"
# the ARP copy's add fails in odi init: a warning, not a failure; show
# status counts it, the daemon adds it (its count stays)
reboot
# the last ACL add: the control-packet ones, the trap, the ARP copy
last=$(($(printf "%s\n" "$acls" | tr "," "\n" | grep -c "^rg rtk_rg_aclFilterAndQos_add") + 2))
FAKE_RG_FAIL=rtk_rg_aclFilterAndQos_add@$last run 0 init
has 'odi init:   ARP copy: rtk_rg_aclFilterAndQos_add failed: RT_ERR 0x1003$' "$T/out"
has 'odi init:   ARP copy: warning: not added; odi daemon retries it (not counted as a failure)$' "$T/out"
has 'done, 0 failures' "$T/out"
has '^1$' "$T/run/arp-copy-fails"
FAKE_ARP_GONE=1 run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 4 of 4 in VLAN 4009 and 1 (LAN PVID), ARP copy missing (1 failed add) (unverified)$' "$T/out"
FAKE_ARP_GONE=1 run 0 probe
has '^pin arp: missing (1 failed adds)$' "$T/out"
# the daemon's add fails too: counted, said at the 2nd and 4th failure
# only (the 3rd is quiet)
: >"$T/log"
FAKE_ARP_GONE=1 FAKE_RG_FAIL=rtk_rg_aclFilterAndQos_add run 0 daemon --passes 30
if [ "$(grep -c "^$rg_arp\$" "$T/log")" = 3 ]; then ok; else bad "want 3 ARP copy tries"; fi
if [ "$(grep -c 'odi daemon: ARP copy: rtk_rg_aclFilterAndQos_add failed' "$T/out")" = 2 ]; then ok; else bad "want 2 ARP copy failure lines"; fi
has '^4$' "$T/run/arp-copy-fails"
# then it works: added, found from then on
: >"$T/log"
FAKE_ARP_GONE=1 run 0 daemon --passes 30
if [ "$(grep -c "^$rg_arp\$" "$T/log")" = 1 ]; then ok; else bad "want 1 ARP copy add"; fi
has 'the ARP copy RG ACL was gone; added again' "$T/out"
run 0 show status
has '^mgmt pins   .*, ARP copy RG ACL 1 ok (4 failed adds) (unverified)$' "$T/out"
reboot
run 0 init
# OMCI moves the LAN port's PVID while the daemon runs: pinned there
# within 2 s
: >"$T/log"
ODI_DAEMON_TICK_MS=20 "$ODI" daemon --passes 150 >"$T/out" 2>&1 </dev/null &
dpid=$!
i=0
while ! grep -q 'odi daemon: started' "$T/out" 2>/dev/null && [ $i -lt 100 ]; do
	sleep 0.05
	i=$((i + 1))
done
sleep 0.3
mkdir -p "$R/fake" && echo 66 >"$R/fake/lan_pvid"
wait $dpid
has "odi daemon: the LAN port's PVID changed 1 -> 66 (OMCI?): pinning br0's MAC there" "$T/out"
has '^l2 add vid 66 fid 0 port 3 flags 0x44$' "$T/log"
has 'management pin: 1 L2 entry for br0.s MAC added (VLAN 4009/fid 0, 66/fid 0)' "$T/out"
run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 4 of 4 in VLAN 4009 and 66 (LAN PVID), ARP copy RG ACL 1 ok' "$T/out"
# the entries and the ARP copy gone: added again within 10 s
: >"$T/log"
FAKE_PIN_GONE=1 FAKE_ARP_GONE=1 run 0 daemon --passes 10
has '^l2 add vid 4009 fid 0 port 3 flags 0x44$' "$T/log"
has '^l2 add vid 66 fid 0 port 3 flags 0x44$' "$T/log"
has "^$rg_arp\$" "$T/log"
has 'the ARP copy RG ACL was gone; added again' "$T/out"
FAKE_PIN_GONE=1 FAKE_ARP_GONE=1 run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 0 of 4 in VLAN 4009 and 66 (LAN PVID), ARP copy missing (unverified)$' "$T/out"
rm -f "$R/fake/lan_pvid"
# vlan.mode pvid: the PON's VLAN (vlan.vid) is pf_rg's; the LAN PVID
# moving there gets no pin
run 0 set vlan.mode pvid
run 0 set vlan.vid 66
run 0 config apply
reboot
run 0 init
: >"$T/log"
ODI_DAEMON_TICK_MS=20 "$ODI" daemon --passes 150 >"$T/out" 2>&1 </dev/null &
dpid=$!
i=0
while ! grep -q 'odi daemon: started' "$T/out" 2>/dev/null && [ $i -lt 100 ]; do
	sleep 0.05
	i=$((i + 1))
done
sleep 0.3
echo 66 >"$R/fake/lan_pvid"
wait $dpid
has "odi daemon: the LAN port's PVID changed 1 -> 66 (OMCI?): the PON's VLAN (vlan.vid): not pinned there$" "$T/out"
lacks '^l2 add vid 66 ' "$T/log"
run 0 show status
lacks '^mgmt pins   .* and 66 ' "$T/out"
rm -f "$R/fake/lan_pvid"
run 0 set vlan.mode auto
run 0 unset vlan.vid
run 0 config apply
reboot
run 0 init
# -- vlan.mode pvid (extvlan.h): the patched ME 171 library is
# bind-mounted over the stock one before omci_app starts, in pvid mode
# only; any other mode unmounts it. vlan.* applies at the next boot:
# apply restarts nothing and mounts nothing
EV=/lib/omci/mib_ExtVlanTagOperCfgData.so EVP=/lib/odi/mib_ExtVlanTagOperCfgData.so
evorder() { grep "^bind $EVP \|^umount $EV\$\|^omci_restart " "$T/log" | cut -d' ' -f1 | tr '\n' ,; }
# the patched rate limiter (extvlan.h), in every mode: before omci_app
RL=/lib/omci/mib_Dot1RateLimiter.so RLP=/lib/odi/mib_Dot1RateLimiter.so
rlorder() { grep "^bind $RLP \|^omci_restart " "$T/log" | cut -d' ' -f1 | tr '\n' ,; }
run 0 set vlan.mode auto
run 0 unset vlan.vid
run 0 config apply
reboot
run 0 show status
has '^rate-limit  CIR (stock; 0 kbps when the OLT sets only PIR)$' "$T/out"
run 0 init
lacks "^bind $EVP \|^umount " "$T/log"
if [ "$(rlorder)" = "bind,omci_restart," ]; then ok; else bad "auto boot, rate limiter: $(rlorder)"; fi
has "^bind $RLP on $RL\$" "$T/log"
has "^odi init:   omci rate limiter: $RLP mounted over $RL: the OLT.s rate limits use max(CIR,PIR)$" "$T/out"
has 'done, 0 failures' "$T/out"
run 0 show status
has '^ext-vlan    attach: on (stock)$' "$T/out"
has '^rate-limit  max(CIR,PIR) (patched)$' "$T/out"
lacks '^reboot ' "$T/out"
run 0 probe
has '^omci ext-vlan attach: on (stock)$' "$T/out"
has '^omci rate-limiter: max(CIR,PIR) (patched)$' "$T/out"
# not in the image: said, and a failure; omci_app still starts
mv "$R$RLP" "$T/rlp"
reboot
run 1 init
has "^odi init:   omci rate limiter: $RLP is not in the image: the OLT.s rate limits use CIR alone (0 kbps when it sets only PIR)$" "$T/out"
has '^omci_restart ' "$T/log"
mv "$T/rlp" "$R$RLP"
# a mount that fails: said, and a failure
reboot
FAKE_BIND_FAIL=1 run 1 init
has "^odi init:   omci rate limiter: mounting $RLP over $RL: " "$T/out"
# the patched pf_rg.ko (extvlan.h), in every mode: mounted over the stock
# module before its insmod, which then loads the patched copy
RG=/lib/modules/pf_rg.ko RGP=/lib/odi/pf_rg.ko
rgorder() { grep "^bind $RGP \|^insmod $RG\$" "$T/log" | cut -d' ' -f1 | tr '\n' ,; }
reboot
run 0 show status
has '^pf_rg       stock (VLAN untag sets not written)$' "$T/out"
run 0 init
if [ "$(rgorder)" = "bind,insmod," ]; then ok; else bad "pf_rg order: $(rgorder)"; fi
has "^bind $RGP on $RG\$" "$T/log"
has "^odi init:   pf_rg: $RGP mounted over $RG: VLAN untag sets as the OLT.s rules ask$" "$T/out"
has 'done, 0 failures' "$T/out"
run 0 show status
has '^pf_rg       untag-write patch loaded$' "$T/out"
run 0 probe
has '^pf_rg: untag-write patch loaded$' "$T/out"
# not in the image: said, and a failure; the stock module still loads
mv "$R$RGP" "$T/rgp"
reboot
run 1 init
has "^odi init:   pf_rg: $RGP is not in the image: VLANs keep the untag set RG had " "$T/out"
has "^insmod $RG\$" "$T/log"
mv "$T/rgp" "$R$RGP"
# a mount that fails: said, and a failure
reboot
FAKE_BIND_FAIL=1 run 1 init
has "^odi init:   pf_rg: mounting $RGP over $RG: " "$T/out"
has "^insmod $RG\$" "$T/log"
reboot
run 0 init
# a switch with fewer than the RTL9602C's 16 shared meters: storm control
# is refused, said once, and counted as one failure; no meter is touched
reboot
: >"$T/log"
FAKE_METERS=8 run 1 init
has '^  storm control needs 16 shared meters, the switch reports 8$' "$T/out"
has 'done, 1 failure$' "$T/out"
lacks '^set 1272[5-9] \|^set 12732 ' "$T/log"
reboot
run 0 init
reboot
run 0 init
run 0 set vlan.mode pvid
run 0 set vlan.vid 66
: >"$T/log"
run 0 config apply
lacks '^bind \|^umount \|^omci_restart ' "$T/log"
lacks 'omci_app restarted' "$T/out"
has '^  omci_app: takes effect at the next boot$' "$T/out"
has '^startup config written; reboot to use it$' "$T/out"
has 'mode = "pvid"' "$T/cfg/odi.toml"
run 0 show status
has '^reboot      needed for: vlan.mode vlan.vid $' "$T/out"
has '^vlan        auto: ' "$T/out"
has '^ext-vlan    attach: on (stock)$' "$T/out"
run 0 config diff
has '^reboot      needed for: vlan.mode vlan.vid $' "$T/out"
# the boot mounts it before omci_app starts, with the new arguments
reboot
run 0 init
if [ "$(evorder)" = "bind,omci_restart," ]; then ok; else bad "pvid boot: $(evorder)"; fi
if [ "$(rlorder)" = "bind,omci_restart," ]; then ok; else bad "pvid boot, rate limiter: $(rlorder)"; fi
has "^bind $EVP on $EV\$" "$T/log"
has "odi init:   vlan.mode pvid: $EVP mounted over $EV" "$T/out"
has '^omci_restart .* -iot_vid 66 ' "$T/log"
has 'done, 0 failures' "$T/out"
run 0 show status
has '^ext-vlan    attach: off (2C3 behaviour, pvid mode)$' "$T/out"
lacks '^reboot ' "$T/out"
run 0 probe
has '^omci ext-vlan attach: off (2C3 behaviour, pvid mode)$' "$T/out"
# omci.debug too waits for the next boot: no live restart
: >"$T/log"
run 0 set omci.debug dbg
run 0 config apply
lacks '^omci_restart ' "$T/log"
lacks 'omci_app restarted' "$T/out"
run 0 show status
has '^reboot      needed for: omci.debug $' "$T/out"
reboot
run 0 init
has '^omci_restart .* -d dbg ' "$T/log"
run 0 unset omci.debug
run 0 config apply
# back to auto: the apply unmounts nothing; the boot has no mount
run 0 set vlan.mode auto
run 0 unset vlan.vid
: >"$T/log"
run 0 config apply
lacks '^bind \|^umount \|^omci_restart ' "$T/log"
reboot
run 0 init
if [ "$(evorder)" = "omci_restart," ]; then ok; else bad "auto boot: $(evorder)"; fi
if [ "$(rlorder)" = "bind,omci_restart," ]; then ok; else bad "auto boot, rate limiter: $(rlorder)"; fi
run 0 show status
has '^ext-vlan    attach: on (stock)$' "$T/out"
# at boot: a failure; status says what pvid mode wants
run 0 set vlan.mode pvid
run 0 set vlan.vid 66
run 0 config apply
reboot
FAKE_BIND_FAIL=1 run 1 init
has "odi init:   vlan.mode pvid: mounting $EVP over $EV: " "$T/out"
run 0 show status
has '^ext-vlan    attach: on (stock); vlan.mode pvid wants it off from omci_app.s next start$' "$T/out"
# no patched copy in the image: init says so and counts a failure
mv "$R$EVP" "$T/evp"
reboot
run 1 init
has "odi init:   vlan.mode pvid: $EVP is not in the image: the OLT.s ME 171 stays attached and the manual PVID has no effect$" "$T/out"
lacks "^bind $EVP " "$T/log"
mv "$T/evp" "$R$EVP"
run 0 set vlan.mode auto
run 0 unset vlan.vid
run 0 config apply
run 0 config save
reboot
run 0 init

# -- the OLT's VLAN rules (l2hint.h): in O5 the daemon reads
# /proc/omci/l2 (pf_rg prints it into the kernel log) at 15, 45 and
# 120 s, then every 600 s, keeps the upstream rules for the LAN port
# and says a change; show status and probe give one line. It changes
# nothing.
# pf_rg's layout, as a stick printed it (Calix, 2026-12-18): a "=" line
# before and after "Index: N", a "#" line after a service's last rule,
# then "End."; $L2_FIRST is the first rule's index (128)
l2rules() { # <rule for the LAN port: "<cvid|-> <ponvid> [<Ctag VID action>]">...
	{
		sep='<4>==========================================\n'
		i=${L2_FIRST:-128}
		printf '<4>======== OMCI L2 Service Rule ============\n'
		printf '<4>Application ID: 0, uniMask: 1, dsCf=129 usCf[0]=%d ' "$i"
		printf 'usCf[1]=4294967295 \n'
		for r in "$@"; do
			printf '%b<4>Index: %d\n%b' "$sep" "$i" "$sep"
			printf '<4>      direction: Upstream\n'
			cv=${r%% *} pv=${r#* } act=Assign
			case $pv in *' '*) act=${pv#* } pv=${pv%% *} ;; esac
			cbit=0
			if [ "$cv" != - ]; then
				printf '<4>         TagVID: %s\n' "$cv"
				cbit=1
			fi
			printf '<4>          S Bit: 0\n<4>          C Bit: %d\n' "$cbit"
			printf '<4>            UNI: 0\n<4>Upstream action: \n<4>Stag action: Transparent\n'
			printf '<4>Ctag action: Tagging\n<4>Ctag VID action: %s\n' "$act"
			printf '<4>Ctag VID: %s\n' "$pv"
			printf '<4>Ctag PRI action: Assign\n<4>Ctag PRI: 0\n<4>SID action: ASSIGN to SID\n'
			printf '<4>Assign ID: 0\n<4>Classf PRI action: Follow switch core\n<4>CF PRI: 0\n'
			printf '<4>DSCP remarking action: DISABLE\n<4>Drop action: DISABLE\n'
			printf '<4>logging action: DISABLE\n'
			i=$((i + 2))
		done
		# not the LAN port's upstream: a downstream rule, another UNI's
		# rule, and an internal-VID assign
		printf '%b<4>Index: 129\n%b' "$sep" "$sep"
		printf '<4>      direction: Downstream\n<4>         TagVID: 66\n<4>         TagPri: 0\n'
		printf '<4>          S Bit: 0\n<4>          C Bit: 1\n'
		printf '<4>Downstream action: \n<4>Stag action: Transparent\n<4>Ctag VID action: Assign\n'
		printf '<4>Ctag VID: 10\n<4>UNI action: Forward\n<4>UNI ports: 0,3\n'
		printf '<4>DSCP remarking action: DISABLE\n<4>###################################\n'
		printf '<4>Application ID: 1, uniMask: 8, dsCf=131 usCf[0]=200 \n'
		printf '%b<4>Index: 200\n%b' "$sep" "$sep"
		printf '<4>      direction: Upstream\n<4>         TagVID: 30\n'
		printf '<4>Upstream action: \n<4>Ctag VID action: Assign\n<4>Ctag VID: 99\n'
		printf '<4>###################################\n'
		printf '<4>Application ID: 2, uniMask: 1, dsCf=135 usCf[0]=202 \n'
		printf '%b<4>Index: 202\n%b' "$sep" "$sep"
		printf '<4>      direction: Downstream\n'
		printf '<4>Downstream action: \n<4>Ctag VID action: Assign from internal VID\n'
		printf '<4>Ctag VID: 98\n'
		printf '<4>###################################\n'
		printf '<4>=======================================End.\n'
	} >"$R/fake/omci-l2"
}
mkdir -p "$R/fake"
run 0 show status
has '^vlan        auto: OLT rules not read yet (odi daemon reads /proc/omci/l2 in O5)$' "$T/out"
# a single translation: C-VID 10 on the LAN -> 66 on the PON
l2rules '10 66'
: >"$T/log"
FAKE_PON=1 run 0 daemon --passes 20
lacks 'read /proc/omci/l2' "$T/log"
run 0 daemon --passes 20
if [ "$(grep -c '^read /proc/omci/l2$' "$T/log")" = 1 ]; then ok; else bad "want 1 read of /proc/omci/l2"; fi
has '^odi daemon: vlan auto: OLT expects C-VID 10 on LAN (rule 128 -> PON 66); untagged router possible: vlan.mode pvid, vlan.vid 66$' "$T/out"
lacks '^omci_restart\|^bind \|^umount ' "$T/log"
run 0 show status
has '^vlan        auto: OLT expects C-VID 10 on LAN (rule 128 -> PON 66); untagged router possible: vlan.mode pvid, vlan.vid 66$' "$T/out"
run 0 probe
has '^vlan: OLT expects C-VID 10 on LAN (rule 128 -> PON 66); untagged router possible: vlan.mode pvid, vlan.vid 66$' "$T/out"
# several rules for the LAN port: listed, no suggestion
l2rules '10 66' '20 77'
run 0 daemon --passes 20
has '^odi daemon: vlan auto: OLT has 2 upstream rules for the LAN port: C-VID 10 -> PON 66 (rule 128), C-VID 20 -> PON 77 (rule 130)$' "$T/out"
run 0 show status
has '^vlan        auto: OLT has 2 upstream rules for the LAN port: C-VID 10 -> PON 66 (rule 128), C-VID 20 -> PON 77 (rule 130)$' "$T/out"
lacks 'untagged router possible' "$T/out"
# the VID of every action that sets one: the copies and the internal VID
# too; Transparent sends the frame's own
l2rules '10 66 Copy from 1st tag' '20 77 Copy from 2nd tag' '- 88 Assign from internal VID' \
	'30 0 Transparent'
run 0 daemon --passes 20
has '^odi daemon: vlan auto: OLT has 4 upstream rules for the LAN port: C-VID 10 -> PON 66 (rule 128), C-VID 20 -> PON 77 (rule 130), untagged -> PON 88 (rule 132), C-VID 30 -> PON as is (rule 134)$' "$T/out"
# untagged on the LAN already: no suggestion
l2rules '- 66'
run 0 daemon --passes 20
run 0 show status
has '^vlan        auto: OLT expects untagged on LAN (rule 128 -> PON 66)$' "$T/out"
lacks 'untagged router possible' "$T/out"
# no rule for the LAN port
l2rules
run 0 daemon --passes 20
has '^odi daemon: vlan auto: no upstream OLT rule for the LAN port$' "$T/out"
run 0 show status
has '^vlan        auto: no upstream OLT rule for the LAN port$' "$T/out"
# the same rules again, later: read again, not said again
: >"$T/log"
run 0 daemon --passes 50
if [ "$(grep -c '^read /proc/omci/l2$' "$T/log")" = 2 ]; then ok; else bad "want 2 reads in 50 s"; fi
lacks 'odi daemon: vlan auto:' "$T/out"
# vlan.mode pvid: the rule omci_app's manual rewrite leaves, as a stick
# printed it (untagged on UNI 0 -> VID 66, rule 255), and what is not it;
# vlan.* is the booted config's
run 0 set vlan.mode pvid
run 0 set vlan.vid 66
run 0 config apply
reboot
run 0 init
L2_FIRST=255 l2rules '- 66'
run 0 daemon --passes 20
has '^odi daemon: vlan pvid: upstream untagged UNI 0 -> VID 66 (rule 255)$' "$T/out"
run 0 show status
has '^vlan        pvid: upstream untagged UNI 0 -> VID 66 (rule 255)$' "$T/out"
run 0 probe
has '^vlan: upstream untagged UNI 0 -> VID 66 (rule 255)$' "$T/out"
L2_FIRST=255 l2rules '10 66'
run 0 daemon --passes 20
has '^odi daemon: vlan pvid: upstream C-VID 10 UNI 0 -> VID 66 (rule 255); not the manual PVID rule: want untagged -> VID 66$' "$T/out"
l2rules
run 0 daemon --passes 20
has '^odi daemon: vlan pvid: no upstream rule for the LAN port; want untagged -> VID 66$' "$T/out"
run 0 set vlan.mode auto
run 0 unset vlan.vid
run 0 config apply
reboot
run 0 init
rm -f "$R/fake/omci-l2" "$T/run/omci-l2-rules"

# -- /proc/lan_sds/eeprom gives a read nothing back on a stick; the page
# goes to the kernel log, which odi daemon keeps for show optics
# (l2hint.h): the level and stamp cut, every line in order
python3 -I -c '
a = bytearray(96)
a[0] = 3
a[20:36] = b"ODI".ljust(16)
a[40:56] = b"DFP-34X-2IY3".ljust(16)
for o in range(0, 96, 16):
    print("<4>[   12.345678] %04x: %s" % (o, " ".join("%02x" % b for b in a[o:o + 16])))
' >"$R/fake/eeprom-kmsg"
reboot
run 0 show optics
has '^part          (/proc/lan_sds/eeprom empty; odi daemon has not read the kernel log.s copy yet)$' "$T/out"
: >"$T/log"
run 0 daemon --passes 10
if [ "$(grep -c '^read /proc/lan_sds/eeprom$' "$T/log")" = 1 ]; then ok; else bad "want 1 read of /proc/lan_sds/eeprom"; fi
has '^0000: 03 00 ' "$T/run/lan-sds-eeprom"
lacks '<4>\|12.345678' "$T/run/lan-sds-eeprom"
run 0 show optics
has '^vendor        ODI$' "$T/out"
has '^part          DFP-34X-2IY3$' "$T/out"
# a page the parser can't read: said
printf '<4>garbage\n' >"$R/fake/eeprom-kmsg"
reboot
run 0 daemon --passes 10
run 0 show optics
has '^part          (/proc/lan_sds/eeprom empty; the kernel log.s copy: format not recognised)$' "$T/out"
rm -f "$R/fake/eeprom-kmsg"

# -- br0's port (pin.h): omci_app's mib_EthUni runs `brctl delif br0
# eth0.2` when the OLT sets the PPTP UNI to bridged, which leaves br0
# with no port. The daemon checks every pass (1 s) and adds it back,
# with br0's MAC, and says when (uptime) and how often (show status).
reboot
run 0 init
run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 4 of 4 ' "$T/out"
absent "$T/run/br0-readds"
run 0 probe
has '^pin br0 port eth0.2: ok (brport=yes promisc=yes flags=0x1103, re-added 0 times)$' "$T/out"
# what omci_app wrote to RG, when RG has the file: absent here, as on
# the 2IY3; another error is unreadable
has '^pin hybrid_pptp_portmask: absent$' "$T/out"
mkdir -p "$R/proc/rg"
ln -s hybrid_pptp_portmask "$R/proc/rg/hybrid_pptp_portmask" # ELOOP
run 0 probe
has '^pin hybrid_pptp_portmask: unreadable (' "$T/out"
rm -f "$R/proc/rg/hybrid_pptp_portmask"
mkdir -p "$R/proc/rg" "$R/fake"
echo 5 >"$R/proc/rg/hybrid_pptp_portmask"
run 0 probe
has '^pin hybrid_pptp_portmask: 5$' "$T/out"
rm -rf "$R/proc/rg"
# gone before the daemon's first pass: added back at once
: >"$R/fake/brport-gone"
run 0 show status
has '^mgmt pins   br0 port eth0.2 missing, L2 4 of 4 ' "$T/out"
: >"$T/log"
run 0 daemon --passes 1
has '^bridge br0 eth0.2 mac 00:e0:4c:86:70:01$' "$T/log"
lacks '^setmac ' "$T/log"
has '^odi daemon: uptime [0-9]*\.[0-9][0-9] s: eth0.2 had left br0 (OMCI set the UNI to bridged?); added it back (1 since boot): eth0.2 brport=yes promisc=yes$' "$T/out"
absent "$R/fake/brport-gone"
has '^1$' "$T/run/br0-readds"
run 0 show status
has '^mgmt pins   br0 port eth0.2 ok (re-added 1 time), L2 4 of 4 ' "$T/out"
# there: nothing done
: >"$T/log"
run 0 daemon --passes 5
lacks '^bridge \|^setmac ' "$T/log"
lacks 'eth0.2' "$T/out"
# eth0.2's MAC is no longer br0's: set back before the add, or br0
# would stop receiving unicast (boot.c)
mkdir -p "$R/sys/class/net/eth0.2"
echo 02:00:00:00:00:99 >"$R/sys/class/net/eth0.2/address"
: >"$R/fake/brport-gone"
: >"$T/log"
run 0 daemon --passes 1
has "^odi daemon: eth0.2's MAC 02:00:00:00:00:99 is not br0's (00:e0:4c:86:70:01): set to br0's$" "$T/out"
has '^setmac eth0.2 00:e0:4c:86:70:01$' "$T/log"
if grep -n '^setmac eth0.2\|^bridge br0 eth0.2' "$T/log" | head -1 | grep -q setmac; then ok; else bad "eth0.2's MAC is set before the add"; cat "$T/log" >&2; fi
has '(2 since boot): eth0.2 brport=yes promisc=yes$' "$T/out"
rm -rf "${R:?}/sys"
# the add fails: said at the 1st, 2nd and 4th failure, show status says
# the port is missing
: >"$R/fake/brport-gone"
: >"$T/log"
FAKE_ADDIF_FAIL=1 run 0 daemon --passes 4
if [ "$(grep -c '^bridge br0 eth0.2 ' "$T/log")" = 4 ]; then ok; else bad "want 4 tries"; cat "$T/log" >&2; fi
if [ "$(grep -c 'eth0.2 is not a port of br0 and could not be added back: add the port: Invalid argument' "$T/out")" = 3 ]; then ok; else bad "want 3 failure lines"; cat "$T/out" >&2; fi
has '(4 failed tries)$' "$T/out"
run 0 show status
has '^mgmt pins   br0 port eth0.2 missing (re-added 2 times), L2 4 of 4 ' "$T/out"
# back, but not promiscuous: said
: >"$T/log"
FAKE_NOPROMISC=1 run 0 daemon --passes 1
has '(3 since boot): eth0.2 brport=yes promisc=no$' "$T/out"
has '^odi daemon: eth0.2 is back in br0 but not promiscuous (flags 0x1003)$' "$T/out"
# omci_app's delif while the daemon runs: added back within a pass
: >"$T/log"
ODI_DAEMON_TICK_MS=20 "$ODI" daemon --passes 100 >"$T/out" 2>&1 </dev/null &
dpid=$!
i=0
while ! grep -q 'odi daemon: started' "$T/out" 2>/dev/null && [ $i -lt 100 ]; do
	sleep 0.05
	i=$((i + 1))
done
sleep 0.3
: >"$R/fake/brport-gone"
wait $dpid
has 'eth0.2 had left br0 (OMCI set the UNI to bridged?); added it back (4 since boot): eth0.2 brport=yes promisc=yes$' "$T/out"
absent "$R/fake/brport-gone"
if [ "$(grep -c '^bridge br0 eth0.2 ' "$T/log")" = 1 ]; then ok; else bad "want 1 re-add"; cat "$T/log" >&2; fi
# signal without sync: CDR reset every 2 s, logged once per episode
FAKE_NOSYNC=1 run 0 daemon --passes 4
has 'resetting the SerDes CDR' "$T/out"
if [ "$(grep -c 'set 11325 len' "$T/log")" = 2 ]; then ok; else bad "want 2 CDR resets"; cat "$T/log" >&2; fi
if [ "$(grep -c 'resetting' "$T/out")" = 1 ]; then ok; else bad "CDR reset logged more than once"; fi
run 0 set pon.cdr_reset false
run 0 config apply
: >"$T/log"
FAKE_NOSYNC=1 run 0 daemon --passes 4
lacks 'set ' "$T/log"
# omci_app gone: restarted after two checks (10 s)
: >"$T/log"
FAKE_OMCI=0 run 0 daemon --passes 9
lacks 'omci_restart' "$T/log"
FAKE_OMCI=0 run 0 daemon --passes 10
has 'omci_app is not running' "$T/out"
has 'omci_restart /bin/omci_app -s ABCD12345678 ' "$T/log"
if [ "$(grep -c omci_restart "$T/log")" = 1 ]; then ok; else bad "want one restart"; fi
# at most once a minute
: >"$T/log"
FAKE_OMCI=0 run 0 daemon --passes 40
if [ "$(grep -c omci_restart "$T/log")" = 1 ]; then ok; else bad "restarted more than once a minute"; fi
# a reboot-class apply waits for the reboot: a restart (supervision, PON
# stall recovery) runs omci_app as this boot started it (booted.toml),
# not from applied.toml; the flash shim and show answer the same
run 0 set identity.gpon_sn WXYZ00000009
run 0 set vlan.mode pvid
run 0 set vlan.vid 66
run 0 config apply
has 'gpon_sn = "WXYZ00000009"' "$T/run/applied.toml"
: >"$T/log"
FAKE_OMCI=0 run 0 daemon --passes 10
has 'omci_restart /bin/omci_app -s ABCD12345678 .*-iot_vt 0 ' "$T/log"
lacks 'WXYZ00000009' "$T/log"
lacks '^bind ' "$T/log"
fl get GPON_SN
has '^GPON_SN=ABCD12345678$' "$T/out"
run 0 show omci
has ' -s ABCD12345678 ' "$T/out"
run 0 show status
has '^reboot      needed for: identity.gpon_sn vlan.mode vlan.vid $' "$T/out"
# from the next boot on, the new values
reboot
run 0 init
has 'omci_restart /bin/omci_app -s WXYZ00000009 .*-iot_vid 66 ' "$T/log"
fl get GPON_SN
has '^GPON_SN=WXYZ00000009$' "$T/out"
run 0 show status
lacks '^reboot ' "$T/out"
run 0 set identity.gpon_sn ABCD12345678
run 0 set vlan.mode auto
run 0 unset vlan.vid
run 0 config apply
reboot
run 0 init
# storm control re-asserted when OMCI turned it off
: >"$T/log"
FAKE_STORM_OFF=1 run 0 daemon --passes 10
lacks 'storm-control' "$T/out"
run 0 set switch.enforce_storm_control true
run 0 config apply
: >"$T/log"
FAKE_STORM_OFF=1 run 0 daemon --passes 10
has '6 storm-control settings changed' "$T/out"
has 'set 12729 len 64' "$T/log"
# ... and when OMCI moved a port's meter index or changed the meter's
# rate (Calix: 0 kbps), not only the enables (the fake also reads
# multicast on for lan and pon, which odi leaves off: 2 more)
: >"$T/log"
FAKE_STORM_IDX=5 run 0 daemon --passes 10
has '8 storm-control settings changed' "$T/out"
has 'set 12725 len 64' "$T/log"
: >"$T/log"
FAKE_METER_RATE=0 run 0 daemon --passes 10
has '3 storm-control settings changed' "$T/out"
has 'set 12729 len 64' "$T/log"
# RG's learning limit re-asserted when OMCI changed it (the fake's RG
# reads none, or $FAKE_L2_LIMIT)
run 0 set switch.learning_limit 32
run 0 config apply --confirm 5m
run 0 config confirm
: >"$T/log"
run 0 daemon --passes 10
lacks 'learning limit' "$T/out"
run 0 set switch.enforce_mac_table true
run 0 config apply
: >"$T/log"
run 0 daemon --passes 10
has "RG's learning limit on lan changed (OMCI?); re-asserting" "$T/out"
has 'set 13239 len 12' "$T/log"
lacks 'set 1082[0-9] len 516' "$T/log"
: >"$T/log"
FAKE_L2_LIMIT=32 run 0 daemon --passes 10
lacks 'learning limit' "$T/out"
lacks 'set 13239 len 12' "$T/log"
run 0 unset switch.enforce_mac_table
run 0 unset switch.learning_limit
run 0 config apply --confirm 5m
run 0 config confirm
# host.sds_mode = auto (the default): stock boa's host SerDes search
# (2IY3 boa 40bff4..40c334). Every 21 s while there is no host link (the
# daemon's clock: 2 s a pass here), the next of 1, 3, 4, 7; 1 comes with
# the register write 0x021808 = 0x70e0. A host link is the port link and
# the SerDes status register (0x021a78, read twice, the second read
# decides) at 0x111. Nothing for a fixed mode or while the link is up.
# $FAKE_SDS_SEQ has one letter a register read, so two a check.
mkdir -p "$T/auto"
printf '[host]\nsds_mode = "sgmii-mac"\n' >"$T/auto/odi.toml"
export ODI_CONFIG_DIR="$T/auto" ODI_RUN_DIR="$T/auto/run"
sds() {
	rm -rf "${T:?}/auto/run"
	: >"$T/log"
	run 0 daemon --passes "$1"
}
steps() { grep -o 'lan_sds_cfg [0-9]' "$T/log" | tr -d '\n'; }
FAKE_HOST_DOWN=1 sds 70
lacks 'lan_sds_cfg' "$T/log"
lacks 'reg get' "$T/log"
: >"$T/auto/odi.toml"
sds 70
lacks 'lan_sds_cfg' "$T/log"
has 'host link up in LAN_SDS_MODE 0' "$T/out"
FAKE_HOST_DOWN=1 sds 70
has 'no host link in LAN_SDS_MODE 0 (port down): LAN_SDS_MODE 1' "$T/out"
has 'no host link in LAN_SDS_MODE 3 (port down): LAN_SDS_MODE 4' "$T/out"
if [ "$(steps)" = "lan_sds_cfg 1lan_sds_cfg 3lan_sds_cfg 4" ]; then ok; else bad "auto order"; cat "$T/log" >&2; fi
if [ "$(grep -c 'reg set 0xbb021808 0x000070e0' "$T/log")" = 1 ]; then ok; else bad "one 0x021808 write"; fi
# the full cycle wraps: 7, then 1 again
FAKE_HOST_DOWN=1 sds 110
if [ "$(steps)" = "lan_sds_cfg 1lan_sds_cfg 3lan_sds_cfg 4lan_sds_cfg 7lan_sds_cfg 1" ]; then ok; else bad "auto wrap"; cat "$T/log" >&2; fi
# the port says up but the SerDes status register is not 0x111: no host
# link, as boa's sfp_port_linkstatus_get; read twice a check
FAKE_SDS_SEQ=d sds 24
if [ "$(grep -c 'reg get 0xbb021a78' "$T/log")" = 2 ]; then ok; else bad "two register reads"; cat "$T/log" >&2; fi
has 'no host link in LAN_SDS_MODE 0 (port up, SerDes status 0x00000000): LAN_SDS_MODE 1' "$T/out"
# only the second read counts: a latched down in the first is not
FAKE_SDS_SEQ='du' sds 24
has 'host link up in LAN_SDS_MODE 0' "$T/out"
lacks 'lan_sds_cfg' "$T/log"
# 0x111 at the next check: up, in the mode it stepped to
FAKE_SDS_SEQ=dddu sds 46
has 'host link up in LAN_SDS_MODE 1' "$T/out"
# the link appears after the second step: the search stops there, for
# good (an AN mode is not re-checked while the port stays up)
FAKE_PORT_SEQ=ddu sds 200
has 'host link up in LAN_SDS_MODE 3' "$T/out"
if [ "$(steps)" = "lan_sds_cfg 1lan_sds_cfg 3" ]; then ok; else bad "search stops on link"; cat "$T/log" >&2; fi
lacks 'set 11439' "$T/log"
# the port links only once boa's 0x021808 write is made (with mode 1):
# up in 1, and the search stays there
FAKE_PORT_NEEDS_FIBER_REG=1 sds 200
has 'host link up in LAN_SDS_MODE 1' "$T/out"
if [ "$(steps)" = "lan_sds_cfg 1" ]; then ok; else bad "fibre write links"; cat "$T/log" >&2; fi
# linked in a forced mode (4 or 7), boa re-checks every 21 s: a SerDes
# that goes down there is no host link, and the search goes on
FAKE_SDS_SEQ=dddddddduuuudd sds 134
has 'host link up in LAN_SDS_MODE 7' "$T/out"
has 'host link down in LAN_SDS_MODE 7 (port up, SerDes status 0x00000000)' "$T/out"
has 'no host link in LAN_SDS_MODE 7 (port up, SerDes status 0x00000000): LAN_SDS_MODE 1' "$T/out"
# linked, then the SerDes goes down while the port stays up: boa turns
# port 0 off and on, once 61 s have passed since the last such check
FAKE_SDS_SEQ=uudd sds 64
has 'host link up in LAN_SDS_MODE 0' "$T/out"
has 'SerDes status 0x00000000: port 0 off and on' "$T/out"
if [ "$(grep -c 'set 11439 len 260' "$T/log")" = 2 ]; then ok; else bad "one port flap"; cat "$T/log" >&2; fi
# an established link that drops: the search starts over at 1
FAKE_PORT_SEQ=uud sds 46
has 'host link lost in LAN_SDS_MODE 0' "$T/out"
has 'no host link in LAN_SDS_MODE 0 (port down): LAN_SDS_MODE 1' "$T/out"
# a register read that fails: not linked, as boa (its diag leaves no
# 0x00000111 to compare); said once, then every 30th in a row
FAKE_REG_FAIL=1 sds 70
has 'the SerDes status register read failed (1 in a row)' "$T/out"
lacks 'failed (2 in a row)' "$T/out"
has 'no host link in LAN_SDS_MODE 0 (port up, SerDes status unreadable): LAN_SDS_MODE 1' "$T/out"
lacks 'host link up' "$T/out"
# rtk_port_link_get that fails: no host link, as boa's "Link Down return
# err", and the search steps; never a silent pass
FAKE_LINK_FAIL=1 sds 70
has 'rtk_port_link_get failed (1 in a row)' "$T/out"
has 'no host link in LAN_SDS_MODE 0 (port unreadable): LAN_SDS_MODE 1' "$T/out"
if [ "$(steps)" = "lan_sds_cfg 1lan_sds_cfg 3lan_sds_cfg 4" ]; then ok; else bad "steps on a failed read"; cat "$T/log" >&2; fi
export ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run"
# a --confirm deadline is the daemon's job: it rolls back
run 0 set management.address 10.0.3.1/24
run 0 config apply --confirm 1m
sed 's/^deadline=.*/deadline=1/' "$T/run/confirm" >"$T/c" && mv "$T/c" "$T/run/confirm"
: >"$T/log"
run 0 daemon --passes 5
has 'rolling back' "$T/out"
has 'mgmt 192.168.1.1/24' "$T/log"
absent "$T/run/confirm"
# a MAC trial: omci_app's exit is the confirm's business, not a restart
run 0 set identity.mac 02:11:22:33:44:55
run 0 set identity.mac_key 0123456789abcdef
run 0 config apply --confirm 5m
reboot
run 0 init
has 'trial boot' "$T/out"
: >"$T/log"
FAKE_OMCI=0 run 0 daemon --passes 20
has 'mac_check fail' "$T/out"
sed '/mac_check fail/q' "$T/out" >"$T/before"
lacks 'omci_app is not running' "$T/before"
has '^reboot' "$T/log"
# events: coldStart and the fake's raised SD alarm, in the daemon's log
reboot
run 0 init
: >"$T/log"
run 0 daemon --passes 3
has 'odi daemon started \[coldStart@1187710599\]' "$T/out"
has 'GPON alarm SD raised \[alarmRaised@1187710599 alarm="SD"\]' "$T/out"
if [ "$(grep -c 'alarmRaised' "$T/out")" = 1 ]; then ok; else bad "alarm reported more than once"; fi
lacks 'SNMP agent' "$T/out"
# the agent: needs a community; opens its socket when enabled
run 0 set snmp.enable true
run 1 config apply
has 'snmp.enable needs snmp.community' "$T/out"
run 0 set snmp.community c0mm
run 0 set snmp.port 39161
run 0 config apply
run 0 daemon --passes 2
has 'SNMP agent on udp port 39161' "$T/out"
# link drop on, but O5 never seen since start: the host link stays up
run 0 set pon.link_drop.enable true
run 0 config apply
: >"$T/log"
FAKE_PON=1 run 0 daemon --passes 5
lacks 'set 11439' "$T/log"
lacks 'host link' "$T/out"
lacks 'gponDown' "$T/out"
# PON stall recovery: no action before pon.recovery.stall (60 s at
# least), the state for `odi show pon`, gone when the daemon stops
run 0 show pon
has '^recovery    (odi daemon not running)' "$T/out"
run 0 set pon.recovery.enable true
run 0 config apply
: >"$T/log"
FAKE_PON=3 run 0 daemon --passes 10
lacks 'set 1252[09]\|omci_restart\|omci_send' "$T/log"
lacks 'PON stuck' "$T/out"
absent "$T/run/pon-recovery"
# /metrics: off by default; opens its port when enabled
lacks '/metrics' "$T/out"
run 0 set metrics.enable true
run 0 set metrics.port 39191
run 0 config apply
run 0 daemon --passes 2
has '/metrics on tcp port 39191' "$T/out"

# one daemon at a time
reboot
mkdir -p "$T/run"
sleep 30 &
echo $! >"$T/run/daemon.pid"
run 1 daemon --passes 1
has 'already running' "$T/out"
kill $! 2>/dev/null
wait 2>/dev/null
rm -f "$T/run/daemon.pid"

# -- odi system firmware
run 0 system firmware status
has '^running     bank 0 (mtd4 kernel, mtd5 rootfs)$' "$T/out"
has '^sw_commit   0$' "$T/out"
head -c 40000 /dev/urandom >"$T/img"
md5=$( (cat "$T/img"; head -c 25536 /dev/zero | tr '\0' '\377') | md5sum | cut -d' ' -f1)
# the build's sidecar manifest (fw/scripts/assemble-rootfs.sh writes it)
manifest() { # <file> [<sed script>]
	sed "${2:-}" >"$1" <<EOF
# odi image manifest
device = "dfp-34x-2iy3"
version = "v1.2-3-gabcdef0"
commit = "0123456789abcdef0123456789abcdef01234567"
build_time = 1765000000
payload_sha256 = "$(printf '%064d' 0)"
image_size = 40000
image_sha256 = "$(sha256sum <"$T/img" | cut -d' ' -f1)"
partition_size = 65536
padded_md5 = "$md5"
EOF
}
manifest "$T/img.manifest"
run 1 system firmware install "$T/img"
has 'manifest' "$T/out"
run 1 system firmware install --manifest "$T/none.manifest" "$T/img"
has 'invalid manifest: .*none.manifest: No such file' "$T/out"
# malformed, incomplete, another device, another partition size: nothing written
cp "$R/dev/mtd7" "$T/mtd7.before"
manifest "$T/m1" 's/^commit = .*/commit = "xyz"/'
run 1 system firmware install --manifest "$T/m1" "$T/img"
has 'invalid manifest: .*malformed' "$T/out"
manifest "$T/m2" '/^padded_md5/d'
run 1 system firmware install --manifest "$T/m2" "$T/img"
has 'invalid manifest: .*no padded_md5' "$T/out"
manifest "$T/m3" 's/^device = .*/device = "dfp-34x-2c3"/'
run 1 system firmware install --manifest "$T/m3" "$T/img"
has 'the image is for a dfp-34x-2c3, this is a dfp-34x-2iy3; nothing written' "$T/out"
manifest "$T/m4" 's/^partition_size = .*/partition_size = 2572288/'
run 1 system firmware install --manifest "$T/m4" "$T/img"
has 'built for a 2572288-byte partition; mtd7 has 65536 bytes; nothing written' "$T/out"
same "$T/mtd7.before" "$R/dev/mtd7"
lacks 'nv.real' "$T/log"
# keys a newer build adds are ignored
manifest "$T/m5" 's/^# odi image manifest$/signature = "later"/'
FAKE_TRYACTIVE=1 run 1 system firmware install --manifest "$T/m5" "$T/img"
has 'already armed' "$T/out"
# a wrong md5: bank 1 written but not armed
manifest "$T/m6" 's/^padded_md5 = .*/padded_md5 = "00000000000000000000000000000000"/'
run 1 system firmware install --manifest "$T/m6" "$T/img"
has 'rootfs verify failed' "$T/out"
has 'boot settings untouched' "$T/out"
lacks 'nv.real' "$T/log"
# not the image the manifest describes
head -c 30000 "$T/img" >"$T/short"
run 1 system firmware install --manifest "$T/img.manifest" "$T/short"
has 'read 30000 bytes, the manifest says 40000' "$T/out"
has 'boot settings untouched' "$T/out"
# too large
head -c 70000 /dev/zero >"$T/big"
manifest "$T/m7" 's/^image_size = .*/image_size = 60000/'
run 1 system firmware install --manifest "$T/m7" "$T/big"
has 'larger than the partition' "$T/out"
# a trial already armed (by us, or by the OLT before odi): refused
FAKE_TRYACTIVE=1 run 1 system firmware install --manifest "$T/img.manifest" "$T/img"
has 'already armed' "$T/out"
# stdin, as in `ssh root@stick odi system firmware install --manifest M < img`
: >"$T/log"
if "$ODI" system firmware install --manifest "$T/img.manifest" <"$T/img" >"$T/out" 2>&1; then ok
else bad "firmware install failed"; cat "$T/out" >&2; fi
has '^image v1.2-3-gabcdef0 (commit 0123456789ab), built 2025-12-06 05:46:40 UTC, for dfp-34x-2iy3$' "$T/out"
has 'writing bank 1 (mtd6 kernel, mtd7 rootfs)' "$T/out"
has "md5 $md5 (want $md5)" "$T/out"
has 'armed: the next boot tries bank 1' "$T/out"
has '^run /bin/nv.real setenv sw_tryactive 1$' "$T/log"
same "$R/dev/mtd4" "$R/dev/mtd6"
if head -c 40000 "$R/dev/mtd7" | cmp -s - "$T/img"; then ok; else bad "rootfs not written"; fi
if [ "$(tail -c 25536 "$R/dev/mtd7" | tr -d '\377' | wc -c)" = 0 ]; then ok; else bad "tail not erased"; fi
# odi version: the image's own manifest
sed -n '1,6p' "$T/img.manifest" >"$T/etc-manifest"
ODI_MANIFEST="$T/etc-manifest" run 0 version
has '^image       v1.2-3-gabcdef0$' "$T/out"
has '^commit      0123456789abcdef0123456789abcdef01234567$' "$T/out"
has '^built       2025-12-06 05:46:40 UTC$' "$T/out"
has '^device      dfp-34x-2iy3$' "$T/out"
ODI_MANIFEST="$T/none" run 1 version
has '^image       no valid manifest' "$T/out"
# commit: nothing to do on the committed bank; after the trial boot, commit it
run 0 system firmware install --commit
has 'already committed' "$T/out"
echo "root=31:7" >"$R/proc/cmdline"
: >"$T/log"
run 0 system firmware install --commit
has '^run /bin/nv.real setenv sw_commit 1$' "$T/log"
FAKE_RUN_RC=1 run 1 system firmware install --commit
has 'failed' "$T/out"
# the OLT's own bank changes go nowhere
ln -s "$ODI" "$T/nv"
"$T/nv" setenv sw_tryactive 0 >"$T/out" 2>&1
if [ $? = 1 ]; then ok; else bad "nv setenv sw_tryactive not refused"; fi

# -- boot-loop safe mode: three boots in a row that were not healthy
echo "root=31:5" >"$R/proc/cmdline"
reboot
rm -f "$T/cfg/odi.boots" "$T/run/safe-mode"
printf '[identity]\ngpon_sn = "ABCD12345678"\n[management]\naddress = "10.9.9.9/24"\n[log]\ntargets = ["192.0.2.7"]\n' >"$T/cfg/odi.toml"
for _ in 1 2 3; do
	reboot
	KEEP_BOOTS=1 run 0 init
	lacks 'SAFE MODE' "$T/out"
done
has '^3$' "$T/cfg/odi.boots"
reboot
: >"$T/log"
KEEP_BOOTS=1 run 0 init
has 'SAFE MODE: 3 boots in a row were not healthy' "$T/out"
has 'SAFE MODE: omci_app not started' "$T/out"
# safe mode loads the stock pf_rg.ko
lacks '^bind /lib/odi/pf_rg.ko ' "$T/log"
has '^insmod /lib/modules/pf_rg.ko$' "$T/log"
has 'taken from odi.toml' "$T/out"
lacks 'omci_restart' "$T/log"
has '^4$' "$T/cfg/odi.boots"
has '3 boots in a row' "$T/run/safe-mode"
has '<2>odi init:   SAFE MODE: 3 boots' "$T/run/dev-kmsg"
lacks '10.9.9.9' "$T/run/applied.toml"
has 'RG LAN interface 0: 192.168.1.1/24, vlan 4009, untagged' "$T/out"
has '^rg rtk_rg_initParam_set @0=70000000 ' "$T/log"
has '192.0.2.7' "$T/run/applied.toml"
lacks 'ABCD12345678' "$T/run/applied.toml"
has '10.9.9.9' "$T/cfg/odi.toml"
run 0 show system
has '^mode        SAFE MODE: 3 boots' "$T/out"
has '^stock base  V2.0.0-odi$' "$T/out"
lacks '^firmware ' "$T/out"
run 0 show status
has '^SAFE MODE   3 boots' "$T/out"
# the config commands edit odi.toml; apply is refused
run 0 set management.address 10.9.9.10/24
run 1 config apply
has 'SAFE MODE' "$T/out"
run 0 config save
has 'SAFE MODE: used once safe mode is off' "$T/out"
has 'address = "10.9.9.10/24"' "$T/cfg/odi.toml"
has 'gpon_sn = "ABCD12345678"' "$T/cfg/odi.toml"
absent "$T/run/pending.toml"
# the daemon: the trap's log line; a healthy boot in safe mode keeps the count
mkdir -p "$R/proc/net"
printf '  sl  local_address rem_address   st\n   0: 00000000:0016 00000000:0000 0A 0\n' >"$R/proc/net/tcp"
ODI_SAFE_HEALTHY_S=0 run 0 daemon --passes 6
has 'SAFE MODE: 3 boots in a row were not healthy.*\[safeMode@1187710599 boots="4"\]' "$T/out"
has '^4$' "$T/cfg/odi.boots"
# off: the next boot is a normal one
run 0 system safe-mode off
has 'next boot uses odi.toml' "$T/out"
has '^0$' "$T/cfg/odi.boots"
reboot
: >"$T/log"
KEEP_BOOTS=1 run 0 init
lacks 'SAFE MODE' "$T/out"
has 'omci_restart' "$T/log"
has 'address = "10.9.9.10/24"' "$T/run/applied.toml"
# a healthy boot clears the count
ODI_SAFE_HEALTHY_S=0 run 0 daemon --passes 6
has 'boot healthy: the boot-loop count is cleared' "$T/out"
has '^0$' "$T/cfg/odi.boots"
# not healthy yet (nothing on the SSH port): the count stays
reboot
KEEP_BOOTS=1 run 0 init
rm "$R/proc/net/tcp"
ODI_SAFE_HEALTHY_S=0 run 0 daemon --passes 6
has '^1$' "$T/cfg/odi.boots"

# -- system.safe_mode.boots = 0: counted, shown, never safe mode
printf '[identity]\ngpon_sn = "ABCD12345678"\n[system.safe_mode]\nboots = 0\n' >"$T/cfg/odi.toml"
rm -f "$T/cfg/odi.boots"
for _ in 1 2 3 4 5; do
	reboot
	KEEP_BOOTS=1 run 0 init
	lacks 'SAFE MODE' "$T/out"
done
has '^5$' "$T/cfg/odi.boots"
run 0 show system
has '^boots       5 in a row not healthy yet (safe mode off: system.safe_mode.boots = 0)$' "$T/out"
# a file that does not parse: the default 3, not 0
printf '[system.safe_mode]\nboots = 0\n[[[\n' >"$T/cfg/odi.toml"
reboot
KEEP_BOOTS=1 run 0 init
has 'arrays of tables are not supported' "$T/out"
has 'SAFE MODE: 5 boots in a row' "$T/out"
run 0 show system
has '(safe mode after 3)$' "$T/out"
run 0 system safe-mode off
printf '[identity]\ngpon_sn = "ABCD12345678"\n' >"$T/cfg/odi.toml"

# -- odi system backup / restore
reboot
run 0 init
printf '<Config>\n<Value Name="ELAN_MAC_ADDR" Value="00e04c867001"/>\n</Config>\n' >"$T/cfg/lastgood_hs.xml"
FAKE_CLOCK_FIXED=1797408000 run 0 system backup "$T/bk"
has 'backup written to' "$T/out"
has '^created 2026-12-16T08:00:00Z odi ' "$T/bk"
has '^odi-backup 1$' "$T/bk"
has '^file odi.toml ' "$T/bk"
has '^file dropbear_ed25519_host_key ' "$T/bk"
has '^file lastgood_hs.xml ' "$T/bk"
has '^end [0-9a-f]\{32\}$' "$T/bk"
if [ "$(stat -c %a "$T/bk")" = 600 ]; then ok; else bad "backup not mode 600"; fi
# the same clock: the same bytes (the created line and the end checksum too)
if FAKE_CLOCK_FIXED=1797408000 "$ODI" system backup >"$T/bk2" 2>"$T/out" &&
	cmp -s "$T/bk" "$T/bk2"; then ok
else bad "backup on stdout differs"; fi
# the same files: nothing to change
run 0 system restore --force "$T/bk"
has 'odi.toml *the same' "$T/out"
# a live change, undone by the restore (and saved)
run 0 set log.level err
run 0 config apply
run 0 config save
has 'level = "err"' "$T/cfg/odi.toml"
run 0 system restore --force "$T/bk"
has 'odi.toml *replaced' "$T/out"
has 'log.level' "$T/out"
lacks 'level = "err"' "$T/cfg/odi.toml"
lacks 'level = "err"' "$T/run/applied.toml"
absent "$T/run/restore"
# stdin needs --force; a damaged backup restores nothing
if "$ODI" system restore <"$T/bk" >"$T/out" 2>&1; then bad "restore from stdin without --force"
else ok; fi
has 'add --force' "$T/out"
sed 's/ABCD12345678/ABCD12345679/' "$T/bk" >"$T/bad"
cp "$T/cfg/odi.toml" "$T/before.toml"
run 1 system restore --force "$T/bad"
has 'checksum' "$T/out"
has 'nothing restored' "$T/out"
same "$T/cfg/odi.toml" "$T/before.toml"
# a backup that moves management or the MAC goes through --confirm
printf '[identity]\ngpon_sn = "ABCD12345678"\nmac = "02:00:00:00:00:01"\nmac_key = "%064d"\n[management]\naddress = "10.1.1.1/24"\n' 0 >"$T/cfg/odi.toml"
run 0 system backup "$T/bk3"
cp "$T/before.toml" "$T/cfg/odi.toml"
run 1 system restore --force "$T/bk3"
has 'restore it with --confirm' "$T/out"
has 'identity.mac' "$T/out"
same "$T/cfg/odi.toml" "$T/before.toml"
run 0 system restore --force --confirm 5m "$T/bk3"
has 'odi config confirm' "$T/out"
has '10.1.1.1' "$T/run/applied.toml"
run 0 config rollback

# -- an odi.toml from an older odi: keys it no longer has are ignored and
# kept, and a management.vlan RG keeps runs untagged this boot; the rest
# of the file (the address) still runs, and init leaves the file alone
reboot
printf '[identity]\ngpon_sn = "ABCD12345678"\nmac = "02:00:00:00:00:01"\nmac_key = "%064d"\n[management]\naddress = "10.1.1.1/24"\nvlan = 4001\n[switch]\naging = 600\nlearning_limit = 64\nlearning_limit_action = "drop"\nflush_on_link_down = "off"\n' 0 >"$T/cfg/odi.toml"
cp "$T/cfg/odi.toml" "$T/stale"
run 0 init
has 'odi.toml: unknown key switch.aging, ignored (kept in the file)' "$T/out"
has 'odi.toml: unknown key switch.learning_limit_action, ignored' "$T/out"
has 'odi.toml: unknown key switch.flush_on_link_down, ignored' "$T/out"
has 'odi.toml: management.vlan 4001 is RG.s CPU VLAN; management runs untagged this boot' "$T/out"
lacks 'running on built-in defaults' "$T/out"
has 'mgmt 10.1.1.1/24 vlan 0 ' "$T/log"
has 'RG LAN interface 0: 10.1.1.1/24, vlan 4009, untagged' "$T/out"
has 'learning limit 64 on lan, then drop' "$T/out"
same "$T/stale" "$T/cfg/odi.toml"
run 0 config show
has '# switch.aging = 600' "$T/out"
# what runs is untagged: an apply and save from it drops the VLAN from
# odi.toml and keeps the unknown keys
run 0 set pon.cdr_reset false
run 0 config apply
run 0 config save
lacks 'vlan = 4001' "$T/cfg/odi.toml"
has '^aging = 600' "$T/cfg/odi.toml"
has '^address = "10.1.1.1/24"' "$T/cfg/odi.toml"
run 0 set management.vlan 4001
run 1 config apply --confirm 5m
has 'management.vlan 4001 is RG.s CPU VLAN' "$T/out"
run 0 unset management.vlan

# -- management.vlan: the interface on that VLAN, tagged on the host port;
# each extra address an untagged subnet on 4009. RG answers the second
# extra address with the first one's interface (the same MAC, ports and
# VLAN: lanInterface_add adds it as another subnet), so 1 is recorded once
reboot
printf '[identity]\ngpon_sn = "ABCD12345678"\nmac = "02:00:00:00:00:01"\nmac_key = "%064d"\n[management]\naddress = "10.1.1.1/24"\nvlan = 100\nextra_addresses = ["192.168.100.1/24", "172.16.0.1/12"]\n' 0 >"$T/cfg/odi.toml"
run 0 init
has 'mgmt 10.1.1.1/24 vlan 100' "$T/log"
order=$(grep '^rg rtk_rg_lanInterface_add' "$T/log" | tr '\n' ,)
want="rg rtk_rg_lanInterface_add @0=00000002 @4=02000000 @8=00010000 @c=0a010101 @10=ffffff00 @28=00000019 @30=00000064 @38=ffffffff @3c=000005dc @48=ffffffff,"
want="${want}rg rtk_rg_lanInterface_add @0=00000002 @4=02000000 @8=00010000 @c=c0a86401 @10=ffffff00 @28=00000019 @2c=00000009 @30=00000fa9 @38=ffffffff @3c=000005dc @48=ffffffff,"
want="${want}rg rtk_rg_lanInterface_add @0=00000002 @4=02000000 @8=00010000 @c=ac100001 @10=fff00000 @28=00000019 @2c=00000009 @30=00000fa9 @38=ffffffff @3c=000005dc @48=ffffffff,"
if [ "$order" = "$want" ]; then ok; else bad "RG LAN interfaces: $order"; fi
has 'RG LAN interface 0: 10.1.1.1/24, vlan 100, tagged on the host port' "$T/out"
has 'RG LAN interface 1: 192.168.100.1/24, vlan 4009, untagged' "$T/out"
has 'RG LAN interface 1: 172.16.0.1/12, vlan 4009, untagged on the host port, another subnet' "$T/out"

# -- a live management.* apply replaces the RG LAN interfaces: it deletes
# the ones init recorded, adds the new set in init's order with br0's MAC,
# and records it; the confirm deadline and a rollback put the old set back
# rg_seq: the RG LAN calls in $T/log as "del <idx>" and "add <ip> <vlan>"
rg_seq() {
	sed -n -e 's/^rg rtk_rg_interface_del /del /p' \
		-e 's/^rg rtk_rg_lanInterface_add .*@c=\([0-9a-f]*\) .*@30=\([0-9a-f]*\) .*/add \1 \2/p' \
		"$T/log" | tr '\n' ,
}
rg_is() { if [ "$(rg_seq)" = "$1" ]; then ok; else bad "$2: $(rg_seq)"; fi; }
recorded() { if [ "$(tr '\n' , <"$T/run/rg-lan")" = "$1" ]; then ok; else bad "rg-lan: $(tr '\n' , <"$T/run/rg-lan")"; fi; }
old_set='add 0a010101 00000064,add c0a86401 00000fa9,add ac100001 00000fa9,'
recorded '0,1,'
mkdir -p "$R/sys/class/net/br0"
echo 02:00:00:00:00:01 >"$R/sys/class/net/br0/address"
run 0 set management.address 10.1.2.1/24
run 0 set management.extra_addresses 192.168.100.1/24
: >"$T/log"
run 0 config apply --confirm 5m
rg_is 'del 0,del 1,add 0a010201 00000064,add c0a86401 00000fa9,' 'live apply'
has '^rg rtk_rg_lanInterface_add @0=00000002 @4=02000000 @8=00010000 @c=0a010201 ' "$T/log"
has 'RG LAN interface 1 deleted' "$T/out"
has 'RG LAN interface 0: 10.1.2.1/24, vlan 100, tagged on the host port' "$T/out"
lacks 'Todo' "$T/out"
lacks 'rtk_rg_interface_del .* failed' "$T/out"
recorded '0,1,'
: >"$T/log"
run 0 config rollback
rg_is "del 0,del 1,$old_set" 'rollback'
recorded '0,1,'
# the deadline: the daemon's rollback goes the same way
run 0 set management.address 10.1.2.1/24
run 0 set management.extra_addresses 192.168.100.1/24
run 0 config apply --confirm 1m
sed 's/^deadline=.*/deadline=1/' "$T/run/confirm" >"$T/c" && mv "$T/c" "$T/run/confirm"
: >"$T/log"
run 0 daemon --passes 5
has 'rolling back' "$T/out"
rg_is "del 0,del 1,$old_set" 'deadline rollback'
recorded '0,1,'
# management.gateway alone leaves RG alone
run 0 set management.gateway 10.1.1.254
: >"$T/log"
run 0 config apply
rg_is '' 'gateway only'
run 0 unset management.gateway
run 0 config apply
# an add that fails mid-way: the rest are still added and recorded, the
# apply fails and rolls back at once, which deletes them and adds the
# old set again
run 0 set management.address 10.1.3.1/24
: >"$T/log"
FAKE_RG_FAIL=rtk_rg_lanInterface_add@2 run 1 config apply --confirm 5m
has 'rtk_rg_lanInterface_add 192.168.100.1/24 vlan 4009 failed: RT_ERR' "$T/out"
has 'rolling back' "$T/out"
rg_is "del 0,del 1,add 0a010301 00000064,add c0a86401 00000fa9,add ac100001 00000fa9,del 0,del 1,$old_set" 'failed add'
recorded '0,1,'
has 'address = "10.1.1.1/24"' "$T/run/applied.toml"
absent "$T/run/confirm"
# the management pins hang on br0's MAC, not its address: the apply and
# its rollback leave the L2 entries and the ARP copy ACL as they were
lacks '^l2 add \|^acl \|^rg rtk_rg_aclFilterAndQos_' "$T/log"
run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 4 of 4 in VLAN 4009 and 1 (LAN PVID), ARP copy RG ACL 1 ok' "$T/out"
# a delete that fails: that interface stays recorded, to be deleted next
# time; the rollback deletes it and the ones added
: >"$T/log"
FAKE_RG_FAIL=rtk_rg_interface_del@1 run 1 config apply --confirm 5m
has 'rtk_rg_interface_del 0 failed: RT_ERR' "$T/out"
rg_is "del 0,del 1,add 0a010301 00000064,add c0a86401 00000fa9,add ac100001 00000fa9,del 0,del 1,$old_set" 'failed delete'
recorded '0,1,'
rm -rf "${R:?}/sys"

# -- a failing RG call is reported, the rest still runs, init exits 1
for call in rtk_rg_initParam_set rtk_rg_aclFilterAndQos_add rtk_rg_shareMeter_set rtk_rg_lanInterface_add rtk_rg_gatewayServicePortRegister_add; do
	reboot
	FAKE_RG_FAIL=$call run 1 init
	has "$call.* failed: RT_ERR" "$T/out"
	has 'insmod /lib/modules/pf_rg.ko' "$T/log"
	has 'mgmt 10.1.1.1/24' "$T/log"
	has 'omci_app started' "$T/out"
done
rm -f "$T/cfg/odi.toml"

# -- a laser pin write that fails is critical: console, kernel log, exit 1
reboot
FAKE_GPIO_FAIL=1 run 1 init
has 'CRIT: rtk_gpio_databit_set pin 0' "$T/out"
has 'CRIT: rtk_gpio_databit_set pin 13' "$T/out"
has 'write /dev/kmsg <2>odi: rtk_gpio_databit_set pin 13' "$T/log"

# -- a PON LED spec write that fails is logged and counted; the laser
# pins still follow, as in stock (with a serial, so omci_app starts and
# the LED write is the only failure)
reboot
printf '[identity]\ngpon_sn = "ABCD12345678"\n' >"$T/cfg/odi.toml"
FAKE_LED_FAIL=1 run 1 init
has 'omci_app started' "$T/out"
has 'rtk_pon_led_SpecType_set 0 failed: RT_ERR 0x3' "$T/out"
has 'done, 1 failure$' "$T/out"
has 'gpio pin 13 databit 0' "$T/log"
rm -f "$T/cfg/odi.toml"

# -- eth0.2's MAC: identity.mac "auto" takes the stock XML's ELAN_MAC_ADDR
# for eth0.2 as for br0; none known, neither is set; a refused set is
# counted and the bridge still made
reboot
printf '[identity]\ngpon_sn = "ABCD12345678"\n' >"$T/cfg/odi.toml"
printf '<Config_Information_File_8671>\n<Dir Name="HW_MIB_TABLE">\n\t<Value Name="ELAN_MAC_ADDR" Value="02AABBCCDD07"/>\n</Dir>\n</Config_Information_File_8671>\n' >"$T/cfg/lastgood_hs.xml"
run 0 init
order=$(grep -E '^(setmac|bridge) ' "$T/log" | tr '\n' ,)
if [ "$order" = "setmac eth0.2 02:aa:bb:cc:dd:07,bridge br0 eth0.2 mac 02:aa:bb:cc:dd:07," ]; then ok; else bad "port MAC with auto: $order"; fi
reboot
FAKE_SETMAC_FAIL=1 run 1 init
has "eth0.2's MAC: set the MAC: Device or resource busy; failed" "$T/out"
has 'bridge br0 eth0.2 mac 02:aa:bb:cc:dd:07' "$T/log"
has 'mgmt 192.168.1.1/24' "$T/log"
has 'done, 1 failure$' "$T/out"
reboot
rm -f "$T/cfg/lastgood_hs.xml"
run 0 init
lacks '^setmac ' "$T/log"
has 'bridge br0 eth0.2 mac kernel' "$T/log"
rm -f "$T/cfg/odi.toml"

echo "boot: $n checks, $fails failed"
[ "$fails" = 0 ]
