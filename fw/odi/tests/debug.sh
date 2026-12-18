#!/bin/sh
# The debug build's persistent boot log (src/dbg.h), with odi-host (fake
# backend) on a fake root and a fake config partition. With
# ODI_DEBUG_BUILD=1 (make test-debug) the log must be written, numbered,
# capped and rung; otherwise (a normal build) nothing of it may exist.
# usage: sh tests/debug.sh ./odi-host
set -u

ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
T=$(mktemp -d "${TMPDIR:-.}/odi-debug.XXXXXX") || exit 1
R=$T/root
D=$T/cfg/odi-debug
cleanup() {
	[ -f "$T/run/trial-guard" ] && sed -i 's/^state=armed$/state=committed/' "$T/run/trial-guard"
	sleep 0.3
	rm -rf "$T"
}
trap cleanup EXIT
export ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_LOG="$T/log" ODI_NO_TIMER=1
export ODI_BAKED_KEYS="$T/baked_keys" ODI_FAKE_ROOT="$R" ODI_DEVLOG="$T/devlog" ODI_GUARD_TICK_MS=100
fails=0 n=0

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "FAIL: $*" >&2; }
run() {
	want=$1; shift
	[ "$1" != init ] || rm -f "$ODI_CONFIG_DIR/odi.boots"
	timeout 30 "$ODI" "$@" >"$T/out" 2>&1 </dev/null
	rc=$?
	if [ "$rc" = "$want" ]; then ok; else bad "odi $* -> rc $rc, want $want"; cat "$T/out" >&2; fi
}
has() { if grep -q -- "$1" "$2" 2>/dev/null; then ok; else bad "$2 lacks: $1"; cat "$2" >&2 2>/dev/null; fi; }
lacks() { if grep -q -- "$1" "$2" 2>/dev/null; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
exists() { if [ -e "$1" ]; then ok; else bad "missing $1"; fi; }
absent() { if [ -e "$1" ]; then bad "should not exist: $1"; else ok; fi; }
le() { if [ "$1" -le "$2" ]; then ok; else bad "$3: $1 > $2"; fi; }
size() { wc -c <"$1" | tr -d ' '; }
total() { cat "$D"/* 2>/dev/null | wc -c | tr -d ' '; }
# a fresh boot: RAM gone, empty fake log
boot() {
	[ -f "$T/run/trial-guard" ] && sed -i 's/^state=armed$/state=committed/' "$T/run/trial-guard"
	rm -rf "${T:?}/run"
	: >"$T/log"
	mkdir -p "$T/run"
}
wait_reboot() {
	i=0
	while [ $i -lt 50 ]; do
		grep -q '^reboot' "$T/log" && { ok; return; }
		sleep 0.1
		i=$((i + 1))
	done
	bad "the guard never rebooted"
}

mkdir -p "$R/proc/net" "$R/etc" "$T/cfg"
cat >"$R/proc/mtd" <<'EOF'
dev:    size   erasesize  name
mtd1: 00000400 00001000 "env"
mtd3: 0003c000 00001000 "config"
mtd4: 00004000 00001000 "k0"
mtd5: 00010000 00001000 "r0"
mtd6: 00004000 00001000 "k1"
mtd7: 00010000 00001000 "r1"
EOF
echo "console=ttyS0 root=31:5" >"$R/proc/cmdline"
printf 'mib\n' >"$R/etc/omci_mib.cfg"
printf 'opt\n' >"$R/etc/omci_custom_opt.conf"
printf '[identity]\ngpon_sn = "ABCD12345678"\n' >"$T/cfg/odi.toml"
: >"$T/cfg/dropbear_ed25519_host_key"

if [ "${ODI_DEBUG_BUILD:-}" != 1 ]; then
	# -- a normal build: no debug log, no debug command, RG as always
	boot
	mkdir -p "$D" && : >"$D/skip-rg" && echo off >"$D/trap-action"
	run 0 init
	has 'management trap: LAN port -> .* to the CPU (action 4)$' "$T/out"
	absent "$D/seq"
	absent "$T/run/debug-boot"
	lacks 'debug' "$T/out"
	has 'insmod /lib/modules/pf_rg.ko' "$T/log"
	has 'write /proc/rg/proc_to_pipe 1' "$T/log"
	run 2 debug-log boot hello
	run 2 debug-probe state
	echo "debug.sh (normal build): $n checks, $fails failed"
	[ $fails -eq 0 ]
	exit
fi

# -- before odi init decides: boot lines (rcS's) wait in RAM, snapshots
# are refused
boot
run 0 debug-log boot "rcS: early"
has '^\[ *[0-9]*\.[0-9][0-9][0-9]\] rcS: early$' "$T/run/debug-pending"
run 1 debug-log snap x

# -- boot 1: numbered, rcS's held lines first, odi init's lines stamped,
# the ones before the mount kept, every step timed, the exit status, the
# watchdog fed early
run 0 init
exists "$D/seq"
has '^1$' "$D/seq"
has '^1$' "$T/run/debug-boot"
B1=$D/boot-1.log
has '^\[ *[0-9]*\.[0-9][0-9][0-9]\] odi-debug: boot 1, odi ' "$B1"
absent "$T/run/debug-pending"
early=$(grep -n '\] rcS: early$' "$B1" | cut -d: -f1)
first=$(grep -n '\] odi init: ' "$B1" | head -n 1 | cut -d: -f1)
if [ -n "$early" ] && [ -n "$first" ] && [ "$early" -lt "$first" ]; then ok; else bad "rcS's line not ahead of odi init's ($early, $first)"; fi
has '\] odi init: config partition$' "$B1"
has '\] odi init:   debug: /proc/watchdog/watchdog_flag was unreadable; set to 1 now$' "$B1"
has "debug: step 'config partition' took [0-9]* ms, 0 problem lines" "$B1"
has "debug: step 'SSH' took [0-9]* ms" "$B1"
has '\] odi init: done, 0 failures$' "$B1"
has 'debug: odi init finished: init-done 0 (0 failures)' "$B1"
# the flag is written right after the guard step, before the mount
wd=$(grep -n 'write /proc/watchdog/watchdog_flag 1' "$T/log" | head -n 1 | cut -d: -f1)
mt=$(grep -n '^mount ' "$T/log" | head -n 1 | cut -d: -f1)
if [ -n "$wd" ] && [ -n "$mt" ] && [ "$wd" -lt "$mt" ]; then ok; else bad "watchdog flag not before the mount ($wd, $mt)"; fi
has 'insmod /lib/modules/pf_rg.ko' "$T/log"

# -- odi debug-log: text and stdin into boot-<n>.log (stamped), snapshots raw
run 0 debug-log boot "rcS: odi init exit 0"
has '^\[ *[0-9.]*\] rcS: odi init exit 0$' "$B1"
if printf 'line a\nline b\n' | "$ODI" debug-log boot >/dev/null 2>&1; then ok; else bad "debug-log boot stdin"; fi
has '\] line b$' "$B1"
if printf '== snapshot\neth0 1 2\n' | "$ODI" debug-log snap >/dev/null 2>&1; then ok; else bad "debug-log snap"; fi
has '^eth0 1 2$' "$D/snap-1.log"
run 2 debug-log
run 2 debug-log other

# -- the snapshot caps: one boot's snap-<n>.log never passes DBG_SNAP_MAX
# (16384), its fast-<n>.log never DBG_FAST_MAX (8192); each says that it
# dropped something
head -c 6000 /dev/zero | tr '\0' 'x' >"$T/chunk"
i=0
while [ $i -lt 6 ]; do
	"$ODI" debug-log snap <"$T/chunk" >/dev/null 2>&1
	"$ODI" debug-log fast <"$T/chunk" >/dev/null 2>&1
	i=$((i + 1))
done
le "$(size "$D/snap-1.log")" 16384 "snap-1.log size"
has 'debug: cap reached, 6000 bytes dropped' "$D/snap-1.log"
le "$(size "$D/fast-1.log")" 8192 "fast-1.log size"
has 'debug: cap reached, 6000 bytes dropped' "$D/fast-1.log"
if [ "$(size "$D/fast-1.log")" -gt 6000 ]; then ok; else bad "fast-1.log capped below 6000 bytes"; fi

# link-<n>.log, the snapshots after the host link, the same: its own cap
i=0
while [ $i -lt 4 ]; do
	"$ODI" debug-log link <"$T/chunk" >/dev/null 2>&1
	i=$((i + 1))
done
le "$(size "$D/link-1.log")" 16384 "link-1.log size"
has 'debug: cap reached, 6000 bytes dropped' "$D/link-1.log"
if [ "$(size "$D/link-1.log")" -gt 12000 ]; then ok; else bad "link-1.log capped below 12000 bytes"; fi

# pon-<n>.log, the O5 capture: odi debug-log pon, raw like the snapshots,
# under its own cap (DBG_PON_MAX, 20480)
absent "$D/pon-1.log"
if printf '== [250.00] pon dump +0 s\n' | "$ODI" debug-log pon >/dev/null 2>&1; then ok; else bad "debug-log pon"; fi
has '^== \[250.00\] pon dump +0 s$' "$D/pon-1.log"
i=0
while [ $i -lt 5 ]; do
	"$ODI" debug-log pon <"$T/chunk" >/dev/null 2>&1
	i=$((i + 1))
done
le "$(size "$D/pon-1.log")" 20480 "pon-1.log size"
has 'debug: cap reached, 6000 bytes dropped' "$D/pon-1.log"
if [ "$(size "$D/pon-1.log")" -gt 18000 ]; then ok; else bad "pon-1.log capped below 18000 bytes"; fi

# -- odi debug-probe: the PON state on one line, the host link on the next; storm control, its meters
# and the MIB counters of the LAN, PON and CPU ports
run 0 debug-probe state
has '^pon O5 operation sd=1 sync=1 alarms=SD rx=-20.00dBm$' "$T/out"
has '^host up (port up, SerDes status 0x00000111)$' "$T/out"
FAKE_HOST_DOWN=1 run 0 debug-probe state
has '^host down (port down)$' "$T/out"
mkdir -p "$R/fake" && echo 1 >"$R/fake/pon_state"
run 0 debug-probe state
has '^pon O1 initial ' "$T/out"
rm -f "$R/fake/pon_state"
run 0 debug-probe switch
has '^storm en uc=1 umc=1 mc=0 bc=1 dhcp=0 arp=0 igmp=1$' "$T/out"
has '^storm lan uc=1/m7 umc=1/m7 mc=1/m7 bc=1/m7$' "$T/out"
has '^storm cpu ' "$T/out"
has '^meter 7 rate=1000 ifg=0 mode=pps$' "$T/out"
has '^mib lan inU=1 inM=2 inB=3 inD=4 outU=7 outM=8 outB=9 outD=6 drop=26 tpD=11$' "$T/out"
# the bridge capture (report section D): PVIDs, VLANs 4009, 4001, 66 and
# the LAN PVID, br0's MAC in the L2 table, RG storm control, its meters
# (each once), the RG ACLs and interfaces, each walk stopping at the end
has '^pvid lan=1 cpu=1 rg-lan=1 rg-cpu=1 vlan-function=1$' "$T/out"
has '^vlan 4009 member=9 untag=0 fid=0 rg ivl=1 member=9 untag=0 customer=0$' "$T/out"
has '^vlan 4001 ' "$T/out"
has '^vlan 66 ' "$T/out"
has '^vlan 1 member=9 untag=9 fid=0 rg ivl=1 member=9 untag=9 customer=0$' "$T/out"
# (odi init pinned br0's MAC in both: static, on the CPU port)
has '^l2 br0 vid 1: fid=0 port=3 flags=0x44 index=[0-9]*$' "$T/out"
has '^l2 br0 vid 4009: fid=0 port=3 flags=0x44 index=[0-9]*$' "$T/out"
has '^pin l2 vlan 4009 ivl 4009: ok ' "$T/out"
has '^pin arp acl 63: ok (valid=1 ports=0x1 act=0 to=0x8)$' "$T/out"
has '^rg-storm 0 valid=1 port=0 type=3 meter=30$' "$T/out"
has '^rg-storm 1 valid=1 port=3 type=3 meter=30$' "$T/out"
lacks '^rg-storm 2 ' "$T/out"
c=$(grep -c '^rg-meter 30 rate=2000 ifg=1$' "$T/out")
if [ "$c" = 1 ]; then ok; else bad "rg-meter 30 printed $c times, want 1"; fi
has '^rg-acl 0 weight=500 fields=0x0/0x81 ports=0x1 ethertype=0x0 dmac=00:e0:4c:86:70:01 action=4 qos=0x0 meter=0 sum=[0-9a-f]\{8\}$' "$T/out"
lacks '^rg-acl 1 ' "$T/out"
has '^rg-intf 0 vlan=4009 ports=0x19 untag=0x9 ivl=0 ip=192.168.1.1/255.255.255.0 mtu=1500$' "$T/out"
lacks '^rg-intf 1 ' "$T/out"
has '^mib pon inU=' "$T/out"
has '^mib cpu inU=' "$T/out"
# the O5 capture's dump: the above, plus each port's VLAN ingress and ACL
# state, both VLAN tables and every meter as runs, the switch ACLs in use
run 0 debug-probe pon
has '^storm lan uc=1/m7 ' "$T/out"
has '^pvid lan=1 cpu=1 ' "$T/out"
has '^rg-acl 0 weight=500 ' "$T/out"
has '^port lan accept=0 igr-filter=1 acl=1$' "$T/out"
has '^port cpu accept=0 igr-filter=1 acl=1$' "$T/out"
has '^vlan 0: member=0x9 untag=0x0 fid=0$' "$T/out"
has '^vlan 1: member=0x9 untag=0x9 fid=0$' "$T/out"
has '^vlan 2-4095: member=0x9 untag=0x0 fid=0$' "$T/out"
has '^rg-vlan 2-4095: ivl=1 member=0x9 untag=0x0 customer=0$' "$T/out"
has '^meter 0-7: rate=1000 ifg=0 mode=pps$' "$T/out"
has '^rg-meter 0-63: rate=2000 ifg=1$' "$T/out"
has '^acl 0 template=0 ports=0x4 fwd=0 act=0 to=0x0$' "$T/out"
has '^acl 63 template=0 ports=0x1 fwd=1 act=0 to=0x8$' "$T/out"
has '^acl entries in use: 5 of 64 read$' "$T/out"
# the 1 s counters: one line; what is missing is "?"
run 0 debug-probe counters
has '^eth0.2 rx=? tx=? br0 rx=? tx=? lan in=6 out=24 drop=26 tpD=11 cpu in=[0-9]* out=[0-9]* icmp ?$' "$T/out"
mkdir -p "$R/sys/class/net/br0/statistics"
echo 12 >"$R/sys/class/net/br0/statistics/rx_packets"
echo 3 >"$R/sys/class/net/br0/statistics/tx_packets"
printf 'Ip: Forwarding\nIp: 2\nIcmp: InMsgs InErrors InEchos OutMsgs OutEchoReps\nIcmp: 9 0 7 5 4\n' >"$R/proc/net/snmp"
run 0 debug-probe counters
has ' br0 rx=12 tx=3 lan ' "$T/out"
has ' icmp echo=7 reply=4$' "$T/out"
rm -rf "${R:?}/sys" "$R/proc/net/snmp"
run 2 debug-probe
run 2 debug-probe other

# -- skip-rg: no /proc/rg writes, no RG calls (initParam_set, the ACLs and
# their share meter, the LAN interface, the gateway service ports) and no
# pf_rg.ko; omcidrv still loaded, br0 still up
boot
: >"$D/skip-rg"
run 0 init
has 'debug: skip-rg: no /proc/rg writes, no RG calls, no pf_rg.ko' "$D/boot-2.log"
lacks 'pf_rg.ko' "$T/log"
lacks '/proc/rg/' "$T/log"
lacks '^rg ' "$T/log"
lacks '^set 13253 ' "$T/log"
has '^bridge br0 eth0.2' "$T/log"
has 'insmod /lib/modules/omcidrv.ko' "$T/log"
lacks 'management trap' "$T/out"
# nor does the daemon look for the trap
: >"$T/log"
FAKE_RG_ACL_GONE=1 "$ODI" daemon --passes 30 >"$T/out" 2>&1 </dev/null
lacks '^rg ' "$T/log"
lacks 'management trap' "$T/out"
# nor a live management.* apply, or its rollback
run 0 set management.address 10.0.5.1/24
: >"$T/log"
run 0 config apply --confirm 5m
has 'debug: skip-rg: the RG LAN interfaces left alone' "$T/out"
has 'mgmt 10.0.5.1/24' "$T/log"
run 0 config rollback
lacks '^rg ' "$T/log"
rm -f "$D/skip-rg"

# -- the ring: boots 1..6, only the last four stay; the total cap holds
i=3
while [ $i -le 6 ]; do
	boot
	run 0 init
	printf 'snap %s\n' $i | "$ODI" debug-log snap >/dev/null 2>&1
	printf 'link %s\n' $i | "$ODI" debug-log link >/dev/null 2>&1
	i=$((i + 1))
done
has '^6$' "$D/seq"
absent "$D/boot-1.log"
absent "$D/snap-1.log"
absent "$D/fast-1.log"
absent "$D/link-1.log"
absent "$D/boot-2.log"
exists "$D/boot-3.log"
exists "$D/boot-6.log"
exists "$D/snap-6.log"
exists "$D/link-6.log"
le "$(total)" 90112 "odi-debug total"

# -- the total cap: other files under odi-debug count; a boot whose files
# would pass 88 KiB in all gets the older boots dropped first, and an
# append that would pass it is refused
head -c 30000 /dev/zero >"$D/filler"
boot
run 0 init
has '^7$' "$D/seq"
absent "$D/boot-3.log"
le "$(total)" 90112 "odi-debug total with a filler"
head -c 20000 /dev/zero >"$D/filler2"
i=0
while [ $i -lt 6 ]; do "$ODI" debug-log snap <"$T/chunk" >/dev/null 2>&1; i=$((i + 1)); done
le "$(total)" 90112 "odi-debug total after appends"
rm -f "$D/filler" "$D/filler2"

# -- boot-<n>.log keeps its share of the total: snapshots that would eat
# into the room boot-<n>.log has left under DBG_BOOT_MAX are refused, so
# the daemon's host link lines still land once snapshots used the rest
t=$(total)
share=$((16384 - $(size "$D/boot-7.log") + 16384 + 20480))
# room for the boot log's, link-7.log's and pon-7.log's shares and 3000
# bytes more
head -c $((90112 - t - share - 3000)) /dev/zero >"$D/filler"
# snapshots that would take all but a few hundred bytes of it, under
# their own caps: refused
head -c 8000 /dev/zero | tr '\0' 'z' >"$T/big"
"$ODI" debug-log snap <"$T/big" >/dev/null 2>&1
head -c $((share + 3000 - 8000 - 500)) /dev/zero | tr '\0' 'z' >"$T/big"
"$ODI" debug-log fast <"$T/big" >/dev/null 2>&1
lacks '^zzzz' "$D/snap-7.log"
lacks '^zzzz' "$D/fast-7.log"
# the 3000 bytes beyond the share are the snapshots' to use
head -c 49 /dev/zero | tr '\0' 'y' >"$T/small"
echo >>"$T/small"
i=0
while [ $i -lt 70 ]; do
	"$ODI" debug-log snap <"$T/small" >/dev/null 2>&1
	i=$((i + 1))
done
has '^yyyy' "$D/snap-7.log"
"$ODI" debug-log boot "daemon: host link up in LAN_SDS_MODE 7" >/dev/null 2>&1
has 'daemon: host link up in LAN_SDS_MODE 7' "$D/boot-7.log"
# and link-<n>.log's share: the state after the host link still lands,
# up to its own cap, once the earlier snapshots used everything else
head -c 3999 /dev/zero | tr '\0' 'f' >"$T/mid"
echo >>"$T/mid"
i=0
while [ $i -lt 4 ]; do
	"$ODI" debug-log fast <"$T/mid" >/dev/null 2>&1
	i=$((i + 1))
done
lacks '^ffff' "$D/fast-7.log"
head -c 15000 /dev/zero | tr '\0' 'l' >"$T/big"
echo >>"$T/big"
if "$ODI" debug-log link <"$T/big" >/dev/null 2>&1; then ok; else bad "link-7.log refused its share"; fi
has '^llll' "$D/link-7.log"
# and pon-<n>.log's: the O5 capture lands whatever came before it, the
# boot log's lines included. With room for pon-7.log's share and 200
# bytes more, a 500-byte boot line (well under its own cap) is refused.
absent "$D/pon-7.log"
head -c $((90112 - $(total) - 20480 - 200)) /dev/zero >"$D/filler2"
head -c 499 /dev/zero | tr '\0' 'b' >"$T/big"
echo >>"$T/big"
"$ODI" debug-log boot <"$T/big" >/dev/null 2>&1
lacks 'bbbb' "$D/boot-7.log"
head -c 19000 /dev/zero | tr '\0' 'p' >"$T/big"
echo >>"$T/big"
if "$ODI" debug-log pon <"$T/big" >/dev/null 2>&1; then ok; else bad "pon-7.log refused its share"; fi
has '^pppp' "$D/pon-7.log"
le "$(total)" 90112 "odi-debug total with the boot, link and pon shares"
rm -f "$D/filler" "$D/filler2"

# -- the free-space margin: below 64 KiB free plus the line, nothing is
# written; under 68 KiB at boot the log is off and the boot not numbered
before=$(size "$D/boot-7.log")
ODI_DEBUG_FREE=65600 "$ODI" debug-log boot "should not land" >/dev/null 2>&1
lacks 'should not land' "$D/boot-7.log"
if [ "$(size "$D/boot-7.log")" = "$before" ]; then ok; else bad "boot-7.log grew below the margin"; fi
boot
run 0 debug-log boot "rcS: held"
ODI_DEBUG_FREE=66000 run 0 init
has 'debug: no persistent log this boot' "$T/out"
has '^7$' "$D/seq"
has '^0$' "$T/run/debug-boot"
absent "$T/run/debug-pending"
absent "$D/boot-8.log"
run 1 debug-log boot "no log this boot"
absent "$T/run/debug-pending"
# the config partition does not mount: no log either, nothing held
boot
run 0 debug-log boot "rcS: held"
FAKE_MOUNT_FAIL=1 run 1 init
has '^0$' "$T/run/debug-boot"
absent "$T/run/debug-pending"
has '^7$' "$D/seq"
run 1 debug-log boot "no log this boot"

# -- the reboot reason: the trial guard writes it before it reboots
echo "console=ttyS0 root=31:7" >"$R/proc/cmdline"
boot
rm -f "$T/cfg/dropbear_ed25519_host_key"
FAKE_RUN_RC=1 FAKE_OMCI=1 run 1 init
wait_reboot
has '^\[ *[0-9.]*\] reboot: trial guard: odi init exited with status 1 at up [0-9]*\.[0-9]* s$' "$D/boot-8.log"
has "debug: step 'SSH' took [0-9]* ms, 1 problem line$" "$D/boot-8.log"
: >"$T/cfg/dropbear_ed25519_host_key"
# odi init dying half-way: the guard's line still lands
boot
FAKE_OMCI=1 FAKE_CRASH=1 run 139 init
wait_reboot
has 'reboot: trial guard: odi init died before finishing at up' "$D/boot-9.log"
lacks 'odi init finished' "$D/boot-9.log"

# -- trap-action: the management trap's action, 2 or 4, or off
boot
echo 2 >"$D/trap-action"
run 0 init
has 'management trap: LAN port -> .* to the CPU (action 2)$' "$T/out"
has "@4=00000081 @c=000001f4 .*@154=00000002" "$T/log"
boot
echo off >"$D/trap-action"
: >"$T/log"
run 0 init
has 'management trap: off (odi-debug/trap-action)' "$T/out"
has 'rtk_rg_aclFilterAndQos_add' "$T/log"
lacks '@4=00000081 @c=000001f4' "$T/log"
rm -f "$D/trap-action"

# -- after O5 the daemon notes each check's result in boot-<n>.log, the
# same result at most every 300 s (an action every 60 s)
boot
run 0 init
B=$D/boot-$(cat "$D/seq").log
"$ODI" daemon --passes 30 >"$T/out" 2>&1 </dev/null
has "\] daemon: PON in O5: the daemon's checks are noted here from now$" "$B"
has '\] daemon: check: the management trap is there (or off)$' "$B"
has '\] daemon: check: storm control not enforced (switch.enforce_storm_control off)$' "$B"
has '\] daemon: check: management pins there (VLAN 4009/fid 0, 1/fid 0)$' "$B"
has '\] daemon: check: the ARP copy ACL is there$' "$B"
c=$(grep -c 'daemon: check: the ARP copy ACL is there' "$B")
if [ "$c" = 1 ]; then ok; else bad "ARP check noted $c times in 30 passes, want 1"; fi
# what the daemon did
FAKE_ACL_GONE=1 "$ODI" daemon --passes 10 >"$T/out" 2>&1 </dev/null
has '\] daemon: the ARP copy ACL was gone; added again$' "$B"
run 0 set switch.enforce_storm_control true
run 0 config apply
FAKE_STORM_OFF=1 "$ODI" daemon --passes 10 >"$T/out" 2>&1 </dev/null
has '\] daemon: storm control: [0-9]* settings\{0,1\} changed (OMCI?); re-asserted$' "$B"
# before O5, nothing
boot
mkdir -p "$R/fake" && echo 3 >"$R/fake/pon_state"
run 0 init
"$ODI" daemon --passes 30 >"$T/out" 2>&1 </dev/null
lacks 'daemon: check:' "$D/boot-$(cat "$D/seq").log"
lacks 'daemon: PON in O5' "$D/boot-$(cat "$D/seq").log"
rm -f "$R/fake/pon_state"

# -- odi-debug/no-l2pin: no management pins, said in odi init, show and probe
boot
: >"$D/no-l2pin"
: >"$T/log"
run 0 init
has 'odi init:   management pins: off (odi-debug/no-l2pin)' "$T/out"
lacks '^l2 add \|^acl add ' "$T/log"
run 0 show status
has '^mgmt pins   off (odi-debug/no-l2pin)$' "$T/out"
run 0 probe
has '^pin: off (odi-debug/no-l2pin)$' "$T/out"
: >"$T/log"
"$ODI" daemon --passes 10 >"$T/out" 2>&1 </dev/null
lacks '^l2 add \|^acl add ' "$T/log"
rm -f "$D/no-l2pin"
run 0 set switch.enforce_storm_control false
run 0 config apply

echo "debug.sh: $n checks, $fails failed"
[ $fails -eq 0 ]
