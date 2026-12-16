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
has() { if grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
lacks() { if grep -q -- "$1" "$2"; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
exists() { if [ -e "$1" ]; then ok; else bad "missing $1"; fi; }
absent() { if [ -e "$1" ]; then bad "should not exist: $1"; else ok; fi; }
same() { if cmp -s "$1" "$2"; then ok; else bad "$1 differs from $2"; fi; }
# reboot: RAM (the run directory) is gone, the log starts empty, the clock
# is back to where it starts (the host's, in these tests)
reboot() { rm -rf "${T:?}/run" "$R/fake/clock"; : >"$T/log"; }

# The 2IY3 flash layout (sizes scaled down: 16 KiB kernels, 64 KiB rootfs).
mkdir -p "$R/proc" "$R/etc" "$R/dev" "$T/cfg"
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
lacks 'flash_eraseall\|mkfs\|erase' "$T/log"
run 0 set identity.gpon_sn ABCD12345678
run 0 config apply --yes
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
	<Value Name="GPON_PLOAM_PASSWD" Value="pl&amp;m"/>
	<Value Name="LOID" Value="user1"/>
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
has 'ploam_password = "pl&m"' "$T/cfg/odi.toml"
has 'sds_mode = "1000base-x"' "$T/cfg/odi.toml"
has 'olt_mode = "huawei"' "$T/cfg/odi.toml"
has 'mode = "pvid"' "$T/cfg/odi.toml"
absent "$T/run/config-unmounted"
has 'write /proc/lan_sds/lan_sds_cfg 1' "$T/log"
has 'write /proc/rg/proc_to_pipe 1' "$T/log"
has 'insmod /lib/modules/omcidrv.ko' "$T/log"
has 'insmod /lib/modules/pf_rg.ko' "$T/log"
has 'bridge br0 eth0.2 mac 02:aa:bb:cc:dd:01' "$T/log"
has 'omci_restart /bin/omci_app -s WXYZ00000001 .* -p pl&m -l user1 .*-iot_vid 100 ' "$T/log"
has 'omci_app started' "$T/out"
has 'done, 0 failures' "$T/out"
same "$R/etc/omci_mib.cfg" "$T/cfg/omci_mib.cfg"
same "$R/etc/omci_custom_opt.conf" "$T/cfg/omci_custom_opt.conf"
has 'write /proc/watchdog/watchdog_flag 1' "$T/log"
# the next boot does not import again, and the host key is kept
cp "$T/cfg/odi.toml" "$T/before"
: >"$T/cfg/dropbear_ed25519_host_key"
reboot
run 0 set system.watchdog false
run 0 config apply
run 0 config save
reboot
run 0 init
lacks 'imported' "$T/out"
lacks 'dropbearkey' "$T/log"
lacks 'watchdog_flag' "$T/log"

# -- omci files: a DEBUG_MODE copy is kept, others follow the image
printf 'mib v2\n' >"$R/etc/omci_mib.cfg"
printf 'opt v1\n# DEBUG_MODE=1\n' >"$T/cfg/omci_custom_opt.conf"
reboot
run 0 init
same "$R/etc/omci_mib.cfg" "$T/cfg/omci_mib.cfg"
has 'DEBUG_MODE=1' "$T/cfg/omci_custom_opt.conf"
has 'DEBUG_MODE set: kept' "$T/out"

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
run 0 set host.sds_mode sgmii-mac
run 0 config apply --confirm 5m
reboot
run 0 init
has 'trial boot' "$T/out"
has 'write /proc/lan_sds/lan_sds_cfg 3' "$T/log"
# power-cycled without a confirm: restored before anything is applied
reboot
run 0 init
has 'startup config restored' "$T/out"
same "$T/cfg/odi.toml" "$T/prev"
lacks '^reboot' "$T/log"
has 'write /proc/lan_sds/lan_sds_cfg 1' "$T/log"
lacks 'lan_sds_cfg 3' "$T/log"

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
# generic mode: versions from the U-Boot env, /etc/version for the unset one
run 0 set omci.olt_mode generic
run 0 config apply --yes
fl get OMCI_SW_VER1
has '^OMCI_SW_VER1=V1$' "$T/out"
fl get OMCI_SW_VER2
has '^OMCI_SW_VER2=V2.0.0-odi$' "$T/out"

# -- odi import: into the pending config, for review
run 0 set identity.gpon_sn ABCD12345678
run 0 config apply --yes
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
lacks 'omci_restart\|set ' "$T/log"
absent "$T/run/daemon.pid"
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
has 'omci_restart /bin/omci_app -s WXYZ00000001 ' "$T/log"
if [ "$(grep -c omci_restart "$T/log")" = 1 ]; then ok; else bad "want one restart"; fi
# at most once a minute
: >"$T/log"
FAKE_OMCI=0 run 0 daemon --passes 40
if [ "$(grep -c omci_restart "$T/log")" = 1 ]; then ok; else bad "restarted more than once a minute"; fi
# storm control re-asserted when OMCI turned it off
: >"$T/log"
FAKE_STORM_OFF=1 run 0 daemon --passes 10
lacks 'storm-control' "$T/out"
run 0 set switch.enforce_storm_control true
run 0 config apply
: >"$T/log"
FAKE_STORM_OFF=1 run 0 daemon --passes 10
has '6 storm-control enables changed' "$T/out"
has 'set 12729 len 64' "$T/log"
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
run 0 config apply --yes --confirm 5m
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
has 'odi daemon started \[coldStart\]' "$T/out"
has 'GPON alarm SD raised \[alarmRaised alarm="SD"\]' "$T/out"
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
run 1 system firmware install
has 'padded MD5' "$T/out"
run 1 system firmware install --md5 xyz "$T/img"
has 'padded MD5' "$T/out"
# a wrong md5: bank 1 written but not armed
run 1 system firmware install --md5 00000000000000000000000000000000 "$T/img"
has 'rootfs verify failed' "$T/out"
has 'boot settings untouched' "$T/out"
lacks 'nv.real' "$T/log"
# too large
head -c 70000 /dev/zero >"$T/big"
run 1 system firmware install --md5 "$md5" "$T/big"
has 'larger than the partition' "$T/out"
# a trial already armed (by us, or by the OLT before odi): refused
FAKE_TRYACTIVE=1 run 1 system firmware install --md5 "$md5" "$T/img"
has 'already armed' "$T/out"
# stdin, as in `ssh root@stick odi system firmware install --md5 X < img`
: >"$T/log"
if "$ODI" system firmware install --md5 "$md5" <"$T/img" >"$T/out" 2>&1; then ok
else bad "firmware install failed"; cat "$T/out" >&2; fi
has 'writing bank 1 (mtd6 kernel, mtd7 rootfs)' "$T/out"
has "md5 $md5 (want $md5)" "$T/out"
has 'armed: the next boot tries bank 1' "$T/out"
has '^run /bin/nv.real setenv sw_tryactive 1$' "$T/log"
same "$R/dev/mtd4" "$R/dev/mtd6"
if head -c 40000 "$R/dev/mtd7" | cmp -s - "$T/img"; then ok; else bad "rootfs not written"; fi
if [ "$(tail -c 25536 "$R/dev/mtd7" | tr -d '\377' | wc -c)" = 0 ]; then ok; else bad "tail not erased"; fi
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
has 'taken from odi.toml' "$T/out"
lacks 'omci_restart' "$T/log"
has '^4$' "$T/cfg/odi.boots"
has '3 boots in a row' "$T/run/safe-mode"
has '<2>odi init:   SAFE MODE: 3 boots' "$T/run/dev-kmsg"
lacks '10.9.9.9' "$T/run/applied.toml"
has '192.0.2.7' "$T/run/applied.toml"
lacks 'ABCD12345678' "$T/run/applied.toml"
has '10.9.9.9' "$T/cfg/odi.toml"
run 0 show system
has '^mode        SAFE MODE: 3 boots' "$T/out"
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
has 'SAFE MODE: 3 boots in a row were not healthy.*\[safeMode boots="4"\]' "$T/out"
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
KEEP_BOOTS=1 run 1 init
has 'SAFE MODE: 5 boots in a row' "$T/out"
run 0 show system
has '(safe mode after 3)$' "$T/out"
run 0 system safe-mode off
printf '[identity]\ngpon_sn = "ABCD12345678"\n' >"$T/cfg/odi.toml"

# -- odi system backup / restore
reboot
run 0 init
printf '<Config>\n<Value Name="ELAN_MAC_ADDR" Value="00e04c867001"/>\n</Config>\n' >"$T/cfg/lastgood_hs.xml"
run 0 system backup "$T/bk"
has 'backup written to' "$T/out"
has '^odi-backup 1$' "$T/bk"
has '^file odi.toml ' "$T/bk"
has '^file dropbear_ed25519_host_key ' "$T/bk"
has '^file lastgood_hs.xml ' "$T/bk"
has '^end [0-9a-f]\{32\}$' "$T/bk"
if [ "$(stat -c %a "$T/bk")" = 600 ]; then ok; else bad "backup not mode 600"; fi
if "$ODI" system backup >"$T/bk2" 2>"$T/out" && cmp -s "$T/bk" "$T/bk2"; then ok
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

echo "boot: $n checks, $fails failed"
[ "$fails" = 0 ]
