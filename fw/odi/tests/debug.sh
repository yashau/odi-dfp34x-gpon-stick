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
# has/lacks on a file that is not there fail: a missing file proves nothing
has() { if [ ! -e "$2" ]; then bad "no file $2 (has $1)"; elif grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
lacks() { if [ ! -e "$2" ]; then bad "no file $2 (lacks $1)"; elif grep -q -- "$1" "$2"; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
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
# the image's patched rate limiter and pf_rg (extvlan.h): odi init mounts them
mkdir -p "$R/lib/odi" && echo patched >"$R/lib/odi/mib_Dot1RateLimiter.so" &&
	echo patched >"$R/lib/odi/pf_rg.ko"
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
	# nor the management ladder
	: >"$T/log"
	FAKE_MGMT=none FAKE_PON_AFTER=0 timeout 60 "$ODI" daemon --passes 40 >"$T/out" 2>&1 </dev/null
	lacks 'ladder' "$T/out"
	lacks '^switch ' "$T/log"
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

# -- the snapshot rings (snap, fast, link): two files of at most half
# the 16 KiB cap each, the newest bytes kept. An append that does not fit
# the newer file renames it over the older one and starts a new one.
# chunk <k>: 3000 bytes, its first line "chunk <k>"
chunk() { { echo "chunk $1"; head -c 2990 /dev/zero | tr '\0' 'x'; echo; } | head -c 3000; }
for kind in snap fast link; do
	k=1
	while [ $k -le 12 ]; do
		chunk $k | "$ODI" debug-log $kind >/dev/null 2>&1
		k=$((k + 1))
	done
	# 8192 / 3000: two chunks a file; 12 chunks keep 9..12
	has '^chunk 12$' "$D/$kind-1.log"
	has '^chunk 11$' "$D/$kind-1.log"
	has '^chunk 10$' "$D/$kind-1.log.1"
	has '^chunk 9$' "$D/$kind-1.log.1"
	c=$(cat "$D/$kind-1.log.1" "$D/$kind-1.log" | grep -c '^chunk ')
	if [ "$c" = 4 ]; then ok; else bad "$kind ring holds $c chunks, want 4"; fi
	# and none in both files: a turn moves the newer file over the
	# older, it copies nothing (two files of one size are snapshots of
	# one size, not a duplicate)
	c=$(cat "$D/$kind-1.log.1" "$D/$kind-1.log" | grep '^chunk ' | sort | uniq -d | wc -l)
	if [ "$c" = 0 ]; then ok; else bad "$kind ring: $c chunks in both files"; fi
	chunk 13 | "$ODI" debug-log $kind >/dev/null 2>&1
	chunk 14 | "$ODI" debug-log $kind >/dev/null 2>&1
	if [ "$(size "$D/$kind-1.log")" = "$(size "$D/$kind-1.log.1")" ] &&
		! cmp -s "$D/$kind-1.log" "$D/$kind-1.log.1"; then ok; else
		bad "$kind ring: chunks 11..14 of 3000 bytes are not two files of one size and other bytes"
	fi
	le "$(size "$D/$kind-1.log")" 8192 "$kind-1.log size"
	le "$(size "$D/$kind-1.log.1")" 8192 "$kind-1.log.1 size"
	lacks 'debug: ' "$D/$kind-1.log"
done
# --fresh: the ring turns over first unless the newer file is empty, so
# a fast window starts a file of its own; not for the boot log
printf 'window a\n' | "$ODI" debug-log --fresh fast >/dev/null 2>&1
has '^window a$' "$D/fast-1.log"
has '^chunk 14$' "$D/fast-1.log.1"
printf 'window a, +1\n' | "$ODI" debug-log fast >/dev/null 2>&1
has '^window a, +1$' "$D/fast-1.log"
run 2 debug-log --fresh boot x
run 2 debug-log --fresh pon x
run 2 debug-log --fresh
# a snapshot bigger than a ring's file (odi debug-log reads up to 16 KiB)
# is dropped, and the ring says so
head -c 8999 /dev/zero | tr '\0' 'g' >"$T/big"
echo >>"$T/big"
"$ODI" debug-log snap <"$T/big" >/dev/null 2>&1
lacks '^gggg' "$D/snap-1.log"
has 'debug: too big, 9000 bytes dropped' "$D/snap-1.log"
head -c 6000 /dev/zero | tr '\0' 'x' >"$T/chunk"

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
lacks '^storm en ' "$T/out"
has '^storm lan uc=1/m13 umc=1/m13 mc=1/m13 bc=1/m13$' "$T/out"
has '^storm cpu ' "$T/out"
has '^meter 13 rate=1000 ifg=0 mode=pps$' "$T/out"
has '^mib lan inU=1 inM=2 inB=3 outU=7 outM=8 outB=9 outD=6 drop=26 tpD=11$' "$T/out"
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
has '^pin arp rg-acl 1: ok (ports=0x1 ethertype=0x806 action=4)$' "$T/out"
has '^rg-storm 0 valid=1 port=0 type=3 meter=30$' "$T/out"
has '^rg-storm 1 valid=1 port=3 type=3 meter=30$' "$T/out"
lacks '^rg-storm 2 ' "$T/out"
c=$(grep -c '^rg-meter 30 rate=2000 ifg=1$' "$T/out")
if [ "$c" = 1 ]; then ok; else bad "rg-meter 30 printed $c times, want 1"; fi
has '^rg-acl 0 weight=500 fields=0x0/0x81 ports=0x1 ethertype=0x0 dmac=00:e0:4c:86:70:01 action=4 qos=0x0 meter=0 sum=[0-9a-f]\{8\}$' "$T/out"
has '^rg-acl 1 weight=500 fields=0x0/0x9 ports=0x1 ethertype=0x806 dmac=00:00:00:00:00:00 action=4 qos=0x0 meter=0 sum=[0-9a-f]\{8\}$' "$T/out"
lacks '^rg-acl 2 ' "$T/out"
has '^rg-intf 0 vlan=4009 ports=0x19 untag=0x9 ivl=0 ip=192.168.1.1/255.255.255.0 mtu=1500$' "$T/out"
lacks '^rg-intf 1 ' "$T/out"
has '^mib pon inU=' "$T/out"
has '^mib cpu inU=' "$T/out"
# the O5 capture's dump: the above, plus each port's VLAN ingress and ACL
# state, both VLAN tables and every meter as runs, the switch ACLs in use
run 0 debug-probe pon
has '^storm lan uc=1/m13 ' "$T/out"
has '^pvid lan=1 cpu=1 ' "$T/out"
has '^rg-acl 0 weight=500 ' "$T/out"
has '^port lan accept=0 igr-filter=1 acl=1$' "$T/out"
has '^port cpu accept=0 igr-filter=1 acl=1$' "$T/out"
has '^vlan 0: member=0x9 untag=0x0 fid=0$' "$T/out"
has '^vlan 1: member=0x9 untag=0x9 fid=0$' "$T/out"
has '^vlan 2-4095: member=0x9 untag=0x0 fid=0$' "$T/out"
has '^rg-vlan 2-4095: ivl=1 member=0x9 untag=0x0 customer=0$' "$T/out"
has '^meter 0-15: rate=1000 ifg=0 mode=pps$' "$T/out"
# RG's share meters only as far as the switch has them (each failed read
# is a kernel log line on the stick), and none after one fails
has '^rg-meter 0-15: rate=2000 ifg=1$' "$T/out"
lacks '^rg-meter .*?(' "$T/out"
export FAKE_METERS=40
run 0 debug-probe pon
unset FAKE_METERS
has '^meter 0-39: rate=1000 ifg=0 mode=pps$' "$T/out"
has '^rg-meter 0-31: rate=2000 ifg=1$' "$T/out"
has '^rg-meter 32: ?(RT_ERR 0x1003); the rest not read$' "$T/out"
lacks '^rg-meter 3[3-9]' "$T/out"
has '^acl 0 template=0 ports=0x4 fwd=0 act=0 to=0x0$' "$T/out"
has '^acl 95 template=0 ports=0x4 fwd=0 act=0 to=0x0$' "$T/out"
lacks '^acl [0-9]* template=0 ports=0x1 ' "$T/out"
has '^acl entries in use: 6 of 96 read$' "$T/out"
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
has 'odi init:   ARP copy: off (odi-debug/skip-rg)$' "$T/out"
# nor does the daemon look for the trap or the ARP copy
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
while [ $i -lt 6 ]; do chunk $i | "$ODI" debug-log snap >/dev/null 2>&1; i=$((i + 1)); done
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
head -c 7999 /dev/zero | tr '\0' 'l' >"$T/big"
echo >>"$T/big"
i=0
while [ $i -lt 2 ]; do
	if "$ODI" debug-log link <"$T/big" >/dev/null 2>&1; then ok; else bad "link-7.log refused its share"; fi
	i=$((i + 1))
done
has '^llll' "$D/link-7.log"
has '^llll' "$D/link-7.log.1"
# full, the ring only turns over: it needs no more room
if "$ODI" debug-log link <"$T/big" >/dev/null 2>&1; then ok; else bad "a full link ring refused to turn over"; fi
le "$(total)" 90112 "odi-debug total with the boot, link and pon shares"
# short of room, a ring turns over early instead of refusing
rm -f "$D/filler"
chunk 21 | "$ODI" debug-log snap >/dev/null 2>&1
chunk 22 | "$ODI" debug-log snap >/dev/null 2>&1
has '^chunk 22$' "$D/snap-7.log"
has '^chunk 21$' "$D/snap-7.log.1"
# what the shares keep: the boot log's, the link ring's and pon-7.log's
# room left (no O5 capture yet: all of DBG_PON_MAX)
keep=$((16384 - $(size "$D/boot-7.log") + 16384 - $(size "$D/link-7.log") - $(size "$D/link-7.log.1") + 20480))
head -c $((90112 - $(total) - keep - 1000)) /dev/zero >"$D/filler"
chunk 23 | "$ODI" debug-log snap >/dev/null 2>&1
has '^chunk 23$' "$D/snap-7.log"
has '^chunk 22$' "$D/snap-7.log.1"
lacks '^chunk 21$' "$D/snap-7.log.1"
le "$(total)" 90112 "odi-debug total after an early turn"
# and refuses what even that cannot make room for, saying so
rm -f "$D/filler"
head -c $((90112 - $(total) - keep - 500)) /dev/zero >"$D/filler"
head -c 6999 /dev/zero | tr '\0' 'w' >"$T/big"
echo >>"$T/big"
"$ODI" debug-log snap <"$T/big" >/dev/null 2>&1
lacks '^wwww' "$D/snap-7.log"
has 'debug: no room, 7000 bytes dropped' "$D/snap-7.log"
le "$(total)" 90112 "odi-debug total with the boot, link and pon shares"
rm -f "$D/filler"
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
has '\] daemon: check: the ARP copy RG ACL is there$' "$B"
c=$(grep -c 'daemon: check: the ARP copy RG ACL is there' "$B")
if [ "$c" = 1 ]; then ok; else bad "ARP check noted $c times in 30 passes, want 1"; fi
# the rate limit holds back lines, not checks: a repeated line says how
# many checks ran since the last one (every 10 s, every 1 s here)
: >"$B"
ODI_DNOTE_QUIET_S=2 ODI_DAEMON_TICK_MS=100 "$ODI" daemon --passes 55 >"$T/out" 2>&1 </dev/null
has '\] daemon: check: the ARP copy RG ACL is there$' "$B"
has '\] daemon: check: the ARP copy RG ACL is there ([2-9] checks in [2-9] s since the last line)$' "$B"
has '\] daemon: check: the management trap is there (or off) ([2-9] checks in [2-9] s since the last line)$' "$B"
# what the daemon did
FAKE_ARP_GONE=1 "$ODI" daemon --passes 10 >"$T/out" 2>&1 </dev/null
has '\] daemon: the ARP copy RG ACL was gone; added again$' "$B"
FAKE_ARP_GONE=1 FAKE_RG_FAIL=rtk_rg_aclFilterAndQos_add "$ODI" daemon --passes 10 >"$T/out" 2>&1 </dev/null
has '\] daemon: the ARP copy RG ACL is gone and could not be added (1 failed adds)$' "$B"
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

# -- odi-debug/no-l2pin: no L2 pins, said in odi init, show and probe;
# the ARP copy stays
boot
: >"$D/no-l2pin"
: >"$T/log"
run 0 init
has 'odi init:   management pins: off (odi-debug/no-l2pin)' "$T/out"
has 'odi init:   ARP copy: ARP from the LAN port to the protocol stack (RG ACL, weight 500, action 4)$' "$T/out"
lacks '^l2 add \|^acl add ' "$T/log"
run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 off (odi-debug/no-l2pin), ARP copy RG ACL 1 ok (unverified)$' "$T/out"
run 0 probe
has '^pin: off (odi-debug/no-l2pin)$' "$T/out"
: >"$T/log"
"$ODI" daemon --passes 10 >"$T/out" 2>&1 </dev/null
lacks '^l2 add \|^acl add ' "$T/log"
rm -f "$D/no-l2pin"
# -- odi-debug/no-arp-copy: no ARP copy (the L2 pins stay), said in odi
# init, show and probe; the daemon neither looks for it nor adds it
boot
: >"$D/no-arp-copy"
: >"$T/log"
run 0 init
has 'odi init:   ARP copy: off (odi-debug/no-arp-copy)$' "$T/out"
has "odi init:   management pin: br0's MAC static on the CPU port" "$T/out"
lacks '@4=00000009 @c=000001f4 ' "$T/log"
run 0 show status
has '^mgmt pins   br0 port eth0.2 ok, L2 4 of 4 in VLAN 4009 and 1 (LAN PVID), ARP copy off (odi-debug/no-arp-copy) (unverified)$' "$T/out"
run 0 probe
has '^pin arp: off (odi-debug/no-arp-copy)$' "$T/out"
: >"$T/log"
FAKE_ARP_GONE=1 "$ODI" daemon --passes 30 >"$T/out" 2>&1 </dev/null
lacks '@4=00000009 @c=000001f4 ' "$T/log"
lacks 'ARP copy' "$T/out"
rm -f "$D/no-arp-copy"
run 0 set switch.enforce_storm_control false
run 0 config apply

# -- the management ladder (src/ladder.h), in odi daemon. The fake's
# $FAKE_MGMT says what brings unicast to br0 back after O5 (fake_hw.c's
# fake_mgmt); before O5 it works. $FAKE_PON_AFTER: O1 for that many
# reads of the PON state, then O5. One daemon pass is one second.
echo "console=ttyS0 root=31:5" >"$R/proc/cmdline"
boot
run 0 init
LB=$D/boot-$(cat "$T/run/debug-boot").log
# ladder <passes> [VAR=value...]: odi daemon with the fake's settings,
# the ladder turned on (odi-debug/ladder)
ladder() {
	p=$1
	shift
	: >"$T/log"
	: >"$D/ladder"
	# a fresh fake switch: a run that ended with a step in place must
	# not leave it to the next (the pins come back within a pass)
	rm -f "$T/run/fake-switch"
	env "$@" timeout 120 "$ODI" daemon --passes "$p" >"$T/out" 2>&1 </dev/null
}
# the trigger: O5 + 15 s, and 5 s without unicast to br0
ladder 15 FAKE_MGMT=none FAKE_PON_AFTER=0
has 'ladder: O5; watching unicast to br0 from O5+15 s (seen so far)$' "$T/out"
lacks 'management lost' "$T/out"
lacks '^switch ' "$T/log"
ladder 16 FAKE_MGMT=none FAKE_PON_AFTER=0
has 'ladder: management lost at O5+15 s: no unicast to br0 for 15 s (0 other frames); trying the steps$' "$T/out"
# unicast for 12 s after O5: lost 5 s after the last, not at O5+15
ladder 40 FAKE_MGMT=none FAKE_MGMT_GRACE=12 FAKE_PON_AFTER=0
has 'ladder: management lost at O5+1[6-9] s: no unicast to br0 for 5 s ' "$T/out"
# management that never breaks, or never worked (no unicast to br0
# ever seen): no ladder
ladder 60 FAKE_MGMT=always FAKE_PON_AFTER=0
has 'ladder: O5; ' "$T/out"
lacks 'management lost' "$T/out"
ladder 60 FAKE_PON_AFTER=0
has 'ladder: O5; watching unicast to br0 from O5+15 s (none so far)$' "$T/out"
has 'ladder: not armed at O5+15 s: no unicast to br0 seen since odi daemon started (0 other frames); it arms at the first$' "$T/out"
c=$(grep -c 'not armed' "$T/out")
if [ "$c" = 1 ]; then ok; else bad "'not armed' said $c times, want 1"; fi
lacks 'ladder: armed' "$T/out"
lacks 'management lost' "$T/out"
has '\] ladder: not armed at O5+15 s: ' "$LB"
# nothing brings it back: every step put in place, given 15 s and undone
ladder 150 FAKE_MGMT=none FAKE_PON_AFTER=0 FAKE_RG_METER_ZERO=30
has 'ladder: step 1 rg-trap: rg trap present, nothing to change$' "$T/out"
# (step 2: an RG ACL, LAN port and DMAC br0's MAC, weight 1000, trap
# (2); RG answers index 2, after the trap and the ARP copy. Its undo
# deletes that one alone: the trap and the ARP copy stay. No raw switch
# ACL: the 2IY3 refuses them with pf_rg loaded, as the fake does)
has 'ladder: step 2 acl-trap: before rg acl none; after rg acl 2 present$' "$T/out"
has '^rg rtk_rg_aclFilterAndQos_add @4=00000081 @c=000003e8 @10=00000001 @68=000000e0 @6c=4c867001 @118=0000ffff @11c=ffffffff @154=00000002$' "$T/log"
has '^rg rtk_rg_aclFilterAndQos_del 2$' "$T/log"
c=$(grep -c '^rg rtk_rg_aclFilterAndQos_del ' "$T/log")
if [ "$c" = 1 ]; then ok; else bad "$c RG ACL deletes, want the ladder's one"; fi
lacks '^acl ' "$T/log"
has 'ladder: step 2 acl-trap undone: before rg acl 2 present; after rg acl 2 gone$' "$T/out"
has 'ladder: step 3 vlan-off: before vlan-function=1 pvid lan=1 cpu=1; after vlan-function=0 pvid lan=0 cpu=0$' "$T/out"
has 'ladder: step 3 vlan-off undone: before vlan-function=0 pvid lan=0 cpu=0; after vlan-function=1 pvid lan=1 cpu=1$' "$T/out"
has 'ladder: step 4 vlan-4009: before vlan 4009 member=0x9 untag=0x0; after vlan 4009 member=0x9 untag=0x1$' "$T/out"
has 'ladder: step 4 vlan-4009 undone: before vlan 4009 member=0x9 untag=0x1; after vlan 4009 member=0x9 untag=0x0$' "$T/out"
has 'ladder: step 5 pvid-4009: before pvid lan=1; after pvid lan=4009$' "$T/out"
has 'ladder: step 5 pvid-4009 undone: before pvid lan=4009; after pvid lan=1$' "$T/out"
has 'ladder: step 6 meters: before storm lan uc=1 umc=1 mc=1 bc=1; rg meters at 0: 30; after storm lan uc=0 umc=0 mc=0 bc=0; rg meters at 0: none$' "$T/out"
has 'ladder: step 6 meters undone: before storm lan uc=0 umc=0 mc=0 bc=0; rg meters at 0: none; after storm lan uc=1 umc=1 mc=1 bc=1; rg meters at 0: 30$' "$T/out"
has 'ladder: step 6 meters: 0 unicast to br0 in 15 s (none); icmp InEchos ?->? OutEchoReps ?->?; eth0.2 rx ?->? tx ?->?$' "$T/out"
has 'ladder: no step restored management; each was undone$' "$T/out"
lacks 'restored management$' "$T/out"
# step 3 turns the VLAN function off before the PVIDs go to 0, and its
# undo restores the PVIDs before turning it on (PVID 0 with VLANs on is
# a lockout)
grep '^switch vlan-function\|^switch pvid port [03] ' "$T/log" >"$T/order"
if [ "$(tr '\n' '|' <"$T/order")" = "switch vlan-function 0|switch pvid port 0 0|switch pvid port 3 0|switch pvid port 0 1|switch pvid port 3 1|switch vlan-function 1|switch pvid port 0 4009|switch pvid port 0 1|" ]; then ok; else
	bad "step 3's and 5's order: $(tr '\n' '|' <"$T/order")"
fi
# the boot log has the lines too
has '\] ladder: management lost at O5+15 s' "$LB"
has '\] ladder: step 6 meters undone: ' "$LB"
has '\] ladder: no step restored management; each was undone$' "$LB"
# every step undone, the management pins are still all there
run 0 debug-probe switch
has '^pin arp rg-acl 1: ok ' "$T/out"
has '^pin l2 vlan 4009 ivl 4009: ok ' "$T/out"
# with the counters there: 1 s pings answered by the stack, eth0.2 moving
mkdir -p "$R/proc/net" "$R/sys/class/net/eth0.2/statistics"
printf 'Icmp: InMsgs InEchos OutMsgs OutEchoReps\nIcmp: 5 3 5 3\n' >"$R/proc/net/snmp"
echo 100 >"$R/sys/class/net/eth0.2/statistics/rx_packets"
echo 50 >"$R/sys/class/net/eth0.2/statistics/tx_packets"
ladder 40 FAKE_MGMT=none FAKE_PON_AFTER=0
has 'ladder: step 2 acl-trap: 0 unicast to br0 in 15 s (none); icmp InEchos 3->3 OutEchoReps 3->3; eth0.2 rx 100->100 tx 50->50$' "$T/out"
rm -rf "${R:?}/proc/net/snmp" "${R:?}/sys"
# each step that brings management back stays, and ends the ladder
for fix in acl:2 vlan-off:3 vlan-4009:4 pvid-4009:5 meters:6; do
	s=${fix#*:} fix=${fix%:*}
	# a boot each: the daemon's notes after O5 would fill one boot log
	boot
	run 0 init
	LB=$D/boot-$(cat "$T/run/debug-boot").log
	ladder 160 FAKE_MGMT="$fix" FAKE_PON_AFTER=0
	lacks 'cap reached' "$LB"
	has "ladder: step $s [a-z0-9-]*: [1-9][0-9]* unicast to br0 in 15 s (resumed); " "$T/out"
	has "ladder: step $s restored management$" "$T/out"
	lacks "ladder: step $s [a-z0-9-]* undone" "$T/out"
	lacks "ladder: step $((s + 1)) " "$T/out"
	lacks 'no step restored management' "$T/out"
	has "\] ladder: step $s restored management$" "$LB"
done
# step 1: the RG trap gone (OMCI) and the daemon's own 3 re-adds failed:
# the ladder adds it again, which brings management back
ladder 400 FAKE_MGMT=trap FAKE_TRAP_GONE=1 FAKE_ACL_ADD_FAILS=3 FAKE_PON_AFTER=200
has 'the management trap did not stay after 3 tries' "$T/out"
has 'ladder: step 1 rg-trap: before rg trap gone; after rg trap present$' "$T/out"
has 'ladder: step 1 restored management$' "$T/out"
has 'ladder: step 1 rg-trap: [1-9][0-9]* unicast to br0 in 15 s (resumed); ' "$T/out"
lacks 'ladder: step 2 ' "$T/out"
# a step that cannot be put in place says so, and the next one follows
ladder 160 FAKE_MGMT=vlan-4009 FAKE_PON_AFTER=0 FAKE_SET_FAIL=12433
has 'ladder: step 3 vlan-off failed: before vlan-function=1 pvid lan=1 cpu=1; after vlan-function=1 pvid lan=1 cpu=1$' "$T/out"
has 'ladder: step 4 restored management$' "$T/out"
# pon-<n>.log: no ladder line makes one; once the O5 capture started it,
# every ladder line goes there too, stamped (the boot log's rate limit
# does not apply)
LP=$D/pon-$(cat "$T/run/debug-boot").log
absent "$LP"
printf '== [250.00] pon dump +0 s\n' | "$ODI" debug-log pon >/dev/null 2>&1
ladder 160 FAKE_MGMT=none FAKE_PON_AFTER=0
has '^== \[250.00\] pon dump +0 s$' "$LP"
has '^\[ *[0-9.]*\] ladder: management lost at O5+15 s: ' "$LP"
has '^\[ *[0-9.]*\] ladder: step 3 vlan-off undone: ' "$LP"
has '^\[ *[0-9.]*\] ladder: no step restored management; each was undone$' "$LP"
c=$(grep -c 'odi daemon: ladder: ' "$T/out")
p=$(grep -c '\] ladder: ' "$LP")
if [ "$c" -gt 8 ] && [ "$c" = "$p" ]; then ok; else bad "$p ladder lines in pon-<n>.log, $c in odi's log"; fi
# off by default: without odi-debug/ladder it says so once and touches
# nothing, not even with management lost
rm -f "$D/ladder" "$T/run/fake-switch"
: >"$T/log"
FAKE_MGMT=none FAKE_PON_AFTER=0 timeout 120 "$ODI" daemon --passes 40 >"$T/out" 2>&1 </dev/null
has 'ladder: off (no odi-debug/ladder)$' "$T/out"
c=$(grep -c 'ladder: ' "$T/out")
if [ "$c" = 1 ]; then ok; else bad "$c ladder lines without odi-debug/ladder, want 1"; fi
lacks '^switch ' "$T/log"
lacks '^rg rtk_rg_aclFilterAndQos_add .*@c=000003e8 ' "$T/log"

echo "debug.sh: $n checks, $fails failed"
[ $fails -eq 0 ]
