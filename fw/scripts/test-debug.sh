#!/bin/sh
# Test the debug image's files (fw/image/debug; docs/first-flash.md, "Debug
# image") on the host: its rcS and inittab are the normal ones plus the
# debug lines only, and /etc/odi/debug.sh, run against a debug odi-host
# (fake backend, make -C fw/odi build/debug/odi-host) on a fake /proc,
# writes what it should where it should. fw/scripts/build-odi.sh runs it
# after odi's host tests; by hand:
#
#   sh fw/scripts/test-debug.sh fw/odi/build/debug/odi-host
set -u

FW=$(cd "$(dirname "$0")/.." && pwd)
[ $# -eq 1 ] || { echo "usage: $0 <debug odi-host>" >&2; exit 2; }
ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
DBG=$FW/image/debug/etc/odi/debug.sh
T=$(mktemp -d "${TMPDIR:-/var/tmp}/test-debug.XXXXXX") || exit 1
P=$T/proc R=$T/root D=$T/cfg/odi-debug
fails=0 n=0
cleanup() {
	[ -f "$T/run/trial-guard" ] && sed -i 's/^state=armed$/state=committed/' "$T/run/trial-guard"
	sleep 0.3
	rm -rf "$T"
}
trap cleanup EXIT

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "test-debug: FAIL: $*" >&2; }
has() { if grep -q -- "$1" "$2" 2>/dev/null; then ok; else bad "$2 lacks: $1"; cat "$2" >&2 2>/dev/null; fi; }
lacks() { if grep -q -- "$1" "$2" 2>/dev/null; then bad "$2 has: $1"; else ok; fi; }
exists() { if [ -e "$1" ]; then ok; else bad "missing $1"; fi; }
absent() { if [ -e "$1" ]; then bad "should not exist: $1"; else ok; fi; }

# -- the overlay: the normal rcS and inittab plus the debug lines, nothing else
grep -v '  # odi-debug$' "$FW/image/debug/etc/init.d/rcS" > "$T/rcS"
if cmp -s "$T/rcS" "$FW/image/root/etc/init.d/rcS"; then ok; else
	bad "debug rcS without its '# odi-debug' lines differs from fw/image/root's"
	diff "$T/rcS" "$FW/image/root/etc/init.d/rcS" >&2
fi
grep -v '^::shutdown:/etc/odi/debug.sh note ' "$FW/image/debug/etc/inittab" |
	sed 's,^::respawn:/etc/odi/debug.sh run ,::respawn:,' > "$T/inittab"
if cmp -s "$T/inittab" "$FW/image/root/etc/inittab"; then ok; else
	bad "debug inittab without its debug.sh calls differs from fw/image/root's"
	diff "$T/inittab" "$FW/image/root/etc/inittab" >&2
fi
for f in etc/init.d/rcS etc/inittab; do
	if grep -q /etc/odi/debug.sh "$FW/image/debug/$f"; then ok; else bad "debug $f never calls debug.sh"; fi
done

# -- a fake stick: odi-host's fake root, a /proc for debug.sh, and stubs for
# the programs it runs. The stub sleep moves the fake uptime on instead of
# waiting, so a 30-minute run takes a moment.
mkdir -p "$R/proc" "$R/etc" "$T/cfg" "$T/run" "$T/tmp" "$T/stub" "$P/net" "$P/watchdog" "$P/rg"
cat > "$R/proc/mtd" <<'EOF'
dev:    size   erasesize  name
mtd1: 00000400 00001000 "env"
mtd3: 0003c000 00001000 "config"
mtd4: 00004000 00001000 "k0"
mtd5: 00010000 00001000 "r0"
mtd6: 00004000 00001000 "k1"
mtd7: 00010000 00001000 "r1"
EOF
echo "console=ttyS0 root=31:5" > "$R/proc/cmdline"
printf 'mib\n' > "$R/etc/omci_mib.cfg"
printf 'opt\n' > "$R/etc/omci_custom_opt.conf"
# the image's patched copies (extvlan.h): odi init mounts them. The fake
# switch has the RTL9602C's 16 shared meters: pf_rg's 15, the ACL's 14,
# storm control's from 13 down (apply.h)
mkdir -p "$R/lib/odi"
for f in mib_ExtVlanTagOperCfgData.so mib_Dot1RateLimiter.so pf_rg.ko; do
	echo patched > "$R/lib/odi/$f"
done
printf '[identity]\ngpon_sn = "ABCD12345678"\n' > "$T/cfg/odi.toml"
: > "$T/cfg/dropbear_ed25519_host_key"
echo "10.00 5.00" > "$P/uptime"
cat > "$P/net/dev" <<'EOF'
Inter-|   Receive                                                |  Transmit
 face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed
    lo:       0       0    0    0    0     0          0         0        0       0    0    0    0     0       0          0
  eth0:  123456     789    1    2    0     0          0         0   654321     987    3    4    0     0       0          0
   br0:    1000      10    0    0    0     0          0         0     2000      20    0    0    0     0       0          0
EOF
cat > "$P/meminfo" <<'EOF'
MemTotal:          29348 kB
MemFree:            2196 kB
Buffers:               0 kB
Cached:             8204 kB
SwapCached:            0 kB
Slab:               5120 kB
SReclaimable:       1024 kB
SUnreclaim:         4096 kB
Committed_AS:      12345 kB
EOF
# processes: init and odi with memory, a kernel thread without
mkdir -p "$P/1" "$P/2" "$P/42"
printf 'Name:\tinit\nState:\tS (sleeping)\nPid:\t1\nVmRSS:\t     312 kB\n' > "$P/1/status"
printf 'Name:\tkthreadd\nState:\tS (sleeping)\nPid:\t2\n' > "$P/2/status"
printf 'Name:\todi\nState:\tS (sleeping)\nPid:\t42\nVmSize:\t  900 kB\nVmRSS:\t     488 kB\n' > "$P/42/status"
echo 1 > "$P/watchdog/watchdog_flag"
mkdir -p "$P/omci" "$R/fake"
echo "devMode: bridge" > "$P/omci/devMode"
echo "veip: 1" > "$P/omci/veip"
echo 10 > "$P/watchdog/wdg_timeout"
echo 1 > "$P/rg/proc_to_pipe"
# the network path: sysfs per device, /proc/net/snmp and arp, sysctls,
# rtl8686gmac
for d in eth0 eth0.2 br0; do
	mkdir -p "$T/sys/class/net/$d/statistics"
	echo 02:aa:bb:cc:dd:01 > "$T/sys/class/net/$d/address"
	echo 0x1003 > "$T/sys/class/net/$d/flags"
	for k in rx_packets rx_dropped tx_packets tx_dropped tx_errors; do
		echo 5 > "$T/sys/class/net/$d/statistics/$k"
	done
done
echo 00:00:00:01:00:02 > "$T/sys/class/net/eth0.2/address"
echo 70 > "$T/sys/class/net/eth0.2/statistics/rx_packets"
# eth0.2 br0's port (PROMISC, 0x100) until it leaves at 255 s (the sleep stub)
mkdir -p "$T/sys/class/net/br0/brif/eth0.2" "$T/sys/class/net/eth0.2/brport"
echo 0x1103 > "$T/sys/class/net/eth0.2/flags"
echo 255 > "$T/delif-at"
cat > "$P/net/snmp" <<'EOF'
Ip: Forwarding DefaultTTL InReceives InHdrErrors InAddrErrors ForwDatagrams InUnknownProtos InDiscards InDelivers OutRequests
Ip: 2 64 34 0 0 0 0 0 34 6
Icmp: InMsgs InErrors InEchos OutMsgs OutEchoReps
Icmp: 0 0 0 0 0
IcmpMsg: InType3
IcmpMsg: 0
Tcp: RtoAlgorithm RtoMin
Tcp: 1 200
Udp: InDatagrams NoPorts InErrors OutDatagrams
Udp: 30 4 0 6
EOF
# odi reads sysfs and /proc/net/snmp through its fake root
ln -s "$T/sys" "$R/sys"
mkdir -p "$R/proc/net" && cp "$P/net/snmp" "$R/proc/net/snmp"
printf 'IP address       HW type     Flags       HW address            Mask     Device\n192.168.1.2      0x1         0x2         02:aa:bb:cc:dd:99     *        br0\n' > "$P/net/arp"
mkdir -p "$P/sys/net/ipv4/conf/all" "$P/sys/net/ipv4/conf/br0" "$P/rtl8686gmac"
echo 0 > "$P/sys/net/ipv4/conf/all/rp_filter"
echo 1 > "$P/sys/net/ipv4/conf/br0/arp_ignore"
echo "0 eth0.2" > "$P/rtl8686gmac/dev_port_mapping"
cat > "$T/stub/sleep" <<EOF
#!/bin/sh
awk -v d="\$1" '{ printf "%.2f %s\n", \$1 + d, \$2 }' "$P/uptime" > "$P/uptime.new" && mv "$P/uptime.new" "$P/uptime"
now=\$(cut -d. -f1 "$P/uptime")
# the PON state: "<from uptime> <state>" lines in pon-seq (the last one
# due wins), else O5 from 250 s
if [ -f "$T/pon-seq" ]; then
	awk -v now="\$now" '\$1 <= now { s = \$2 } END { if (s != "") print s }' "$T/pon-seq" > "$T/pon.new"
	[ ! -s "$T/pon.new" ] || mv "$T/pon.new" "$R/fake/pon_state"
elif [ "\$now" -ge 250 ]; then
	echo 5 > "$R/fake/pon_state"
fi
# with delif-at: eth0.2 leaves br0 then (stock's mib_EthUni.so at O5)
if [ -f "$T/delif-at" ] && [ "\$now" -ge "\$(cat "$T/delif-at")" ]; then
	rm -rf "$T/sys/class/net/br0/brif/eth0.2" "$T/sys/class/net/eth0.2/brport"
	echo 0x1003 > "$T/sys/class/net/eth0.2/flags"
fi
EOF
# dmesg: a line that looks like trouble, the bridge's line among OMCI's
# floods, RG's failed share meter reads, then the ring: one more line
# per call, after what was written to the kernel log (DEBUG_KMSG is the
# ring) and what the fake omcidrv printk()ed; with dmesg.full, a full
# kernel ring: only the last 6 lines, the count never moving
cat > "$T/stub/dmesg" <<EOF
#!/bin/sh
echo x >> "$T/dmesg.n"
n=\$(wc -l < "$T/dmesg.n")
echo "[\$n.000000] kernel line \$n" >> "$T/ring"
if [ -f "$T/dmesg.full" ]; then
	tail -n 6 "$T/ring"
	exit 0
fi
echo "[0.5] eth0: link up 1000"
echo "[0.6] br0: port 1(eth0.2) entering disabled state"
echo "[0.7] wanif[0]: vid=66, pri=0, type=1, service=1, isBinding=0, netIfIdx=0, isRuleCfg=1"
echo "[0.8] UNI ports: 0 3"
echo "[0.8]          TagVID: 0x42"
echo "[0.9] rg: a line from RG that is $(head -c 200 /dev/zero | tr '\0' 'x')"
echo "[0.95] rtk_rg_shareMeter_get: return RT_ERR_RG_SHAREMETER_GET_FAILED"
echo "[0.96] rtk_rg_shareMeter_get: return RT_ERR_RG_SHAREMETER_GET_FAILED"
sed 's/^<[0-9]>//' "$T/ring"
EOF
# head: omcidrv's /proc/omci/l2 answers its reader with nothing and
# printk()s the OLT's rules (l2-printk; from 375 s l2-printk.late)
cat > "$T/stub/head" <<EOF
#!/bin/sh
for a in "\$@"; do
	case \$a in
	*/omci/l2)
		now=\$(cut -d. -f1 "$P/uptime")
		f=$T/l2-printk
		[ "\$now" -lt 375 ] || f=$T/l2-printk.late
		sed "s/^/[\$now.500000] /" "\$f" >> "$T/ring"
		exit 0 ;;
	esac
done
exec $(command -v head) "\$@"
EOF
cat > "$T/l2-printk" <<'EOF'
======== OMCI L2 Service Rule ============
Application ID: 0, uniMask: 1, dsCf=129
Index 128 Upstream: C-VID 10, UNI 0 -> assign VID 66
EOF
cp "$T/l2-printk" "$T/l2-printk.late"
echo "Index 129 Downstream: C-VID 66 -> assign VID 10, UNI 0" >> "$T/l2-printk.late"
printf '#!/bin/sh\necho "ip $*"\n' > "$T/stub/ip"
cat > "$T/stub/brctl" <<'EOF'
#!/bin/sh
if [ "$1" = showmacs ]; then
	echo "port no	mac addr		is local?	ageing timer"
	echo "  1	02:aa:bb:cc:dd:01	yes		   0.00"
else
	echo "bridge name br0"
fi
EOF
printf '#!/bin/sh\necho "eth0 Link encap:Ethernet"\n' > "$T/stub/ifconfig"
printf '#!/bin/sh\necho 42\n' > "$T/stub/pidof"
chmod 755 "$T/stub/"*

export ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_LOG="$T/log" ODI_NO_TIMER=1
export ODI_BAKED_KEYS="$T/baked_keys" ODI_FAKE_ROOT="$R" ODI_DEVLOG="$T/devlog" ODI_GUARD_TICK_MS=100
export ODI DEBUG_PROC="$P" DEBUG_RUN="$T/run" DEBUG_DIR="$D" DEBUG_TMP="$T/tmp"
export DEBUG_PATH="$T/stub:$PATH" DEBUG_FREE_KB=1000 DEBUG_WAIT=3 DEBUG_SYS="$T/sys"
export DEBUG_KMSG="$T/ring"
# odi as debug.sh sees it: the host link down until 330 fake seconds
cat > "$T/odi-host-link" <<EOF
#!/bin/sh
[ "\$(cut -d. -f1 "$P/uptime")" -ge 330 ] || export FAKE_HOST_DOWN=1
exec "$ODI" "\$@"
EOF
chmod 755 "$T/odi-host-link"
# a fresh boot: RAM gone (the guard stopped first)
boot() {
	[ -f "$T/run/trial-guard" ] && sed -i 's/^state=armed$/state=committed/' "$T/run/trial-guard"
	rm -rf "${T:?}/run" "$T/tmp" "$T/dmesg.n" "$T/ring"
	mkdir -p "$T/run" "$T/tmp"
	rm -f "$T/cfg/odi.boots"
	echo "10.00 5.00" > "$P/uptime"
	echo 1 > "$R/fake/pon_state"
}
init() {
	if timeout 30 "$ODI" init > "$T/init.out" 2>&1 < /dev/null; then ok; else
		bad "odi init failed"; cat "$T/init.out" >&2
	fi
}

# -- before odi init: the note waits in RAM; the snapshots wait for the
# log and give up after DEBUG_WAIT seconds
boot
if sh "$DBG" note rcS: early; then ok; else bad "note before odi init"; fi
has '\] rcS: early$' "$T/run/debug-pending"
if timeout 10 sh "$DBG" snap; then ok; else bad "snap without a log should give up quietly"; fi
absent "$D"

# -- boot 1: the held note lands in boot-1.log, ahead of odi init's lines
init
has '\] rcS: early$' "$D/boot-1.log"
absent "$T/run/debug-pending"
early=$(grep -n 'rcS: early' "$D/boot-1.log" | cut -d: -f1)
first=$(grep -n 'odi init: ' "$D/boot-1.log" | head -n 1 | cut -d: -f1)
if [ -n "$early" ] && [ -n "$first" ] && [ "$early" -lt "$first" ]; then ok; else
	bad "rcS's note not ahead of odi init's lines ($early, $first)"
fi
sh "$DBG" note "rcS: odi init exit 0"
has '\] rcS: odi init exit 0$' "$D/boot-1.log"
# inittab's respawn lines: a line, then the program itself
out=$(sh "$DBG" run echo started daemon)
if [ "$out" = "started daemon" ]; then ok; else bad "run did not exec the program: $out"; fi
has '\] inittab: starts echo started daemon$' "$D/boot-1.log"
printf 'old\n' >> "$D/snap-1.log"

# -- boot 2: the snapshots, 400 fake seconds of them; the fibre goes in
# at 250 s (O1 to O5)
boot
init
# the daemon finds the management trap gone (OMCI) and adds it again,
# 3 times, then stops checking
FAKE_RG_ACL_GONE=1 timeout 30 "$ODI" daemon --passes 30 > /dev/null 2>&1 < /dev/null
if ODI=$T/odi-host-link DEBUG_END=400 timeout 300 sh "$DBG" snap; then ok; else bad "snap failed"; fi
# each ring read as one file: the older half, then the newer
for k in snap fast link; do cat "$D/$k-2.log.1" "$D/$k-2.log" > "$T/$k-2.all" 2> /dev/null; done
S2=$T/snap-2.all F2=$T/fast-2.all L2=$T/link-2.all
# boot 1's files gzipped (stock has no gunzip: docs say how to read them)
absent "$D/boot-1.log"
absent "$D/snap-1.log"
exists "$D/boot-1.log.gz"
if gzip -dc "$D/boot-1.log.gz" | grep -q 'rcS: early'; then ok; else bad "boot-1.log.gz unreadable"; fi
has '\] debug.sh: snapshots start (boot 2)$' "$D/boot-2.log"
# every 10 s to 180 s, then every 60 s
has '^== \[10.00\] snapshot$' "$S2"
has '^== \[20.00\] snapshot$' "$S2"
lacks '^== \[15.00\] snapshot$' "$S2"
has '^== \[170.00\] snapshot$' "$S2"
has '^== \[180.00\] snapshot$' "$S2"
lacks '^== \[185.00\] snapshot$' "$S2"
has '^pon O1 initial sd=1 sync=1 alarms=SD rx=-20.00dBm$' "$S2"
has '^mib lan inU=1 inM=2 inB=3 outU=7 outM=8 outB=9 outD=6 drop=26 tpD=11$' "$S2"
has '^storm lan uc=1/m13 umc=1/m13 mc=1/m13 bc=1/m13$' "$S2"
has '^rg-storm 0 valid=1 port=0 type=3 meter=30$' "$S2"
has '^meter 13 rate=1000 ifg=0 mode=pps$' "$S2"
has '^net eth0 rx 789/123456B err 1 drop 2 tx 987/654321B err 3 drop 4$' "$S2"
has '^net br0 rx 10/1000B' "$S2"
lacks '^net lo ' "$S2"
has '^watchdog watchdog_flag=1 wdg_timeout=10$' "$S2"
has '^pids odi=42 omci_app=42 dropbear=42$' "$S2"
# memory: the totals in every snapshot, every process's RSS every 60 s
has '^mem kB MemTotal=29348 MemFree=2196 Buffers=0 Cached=8204 Slab=5120 SUnreclaim=4096 Committed_AS=12345$' "$S2"
c=$(grep -c '^mem kB ' "$S2") h=$(grep -c '^== \[' "$S2")
if [ "$c" = "$h" ]; then ok; else bad "memory totals in $c of $h snapshots"; fi
has '^rss kB init/1=312 odi/42=488$' "$S2"
with=$(awk '/^== \[/ { t = $2; gsub(/[][]/, "", t) } /^rss kB/ && t + 0 <= 180 { printf "%s ", t }' "$S2")
if [ "$with" = "10.00 70.00 130.00 " ]; then ok; else bad "RSS in the snapshots at $with, want 10, 70 and 130 s"; fi
has '^rg proc_to_pipe=1 $' "$S2"
has '^bridge name br0$' "$S2"
has '^  1	02:aa:bb:cc:dd:01	yes	' "$S2"
# the state once (it never changes here), ifconfig at the start and at 180 s
c=$(grep -c '^-- state changed:$' "$S2")
if [ "$c" = 1 ]; then ok; else bad "state printed $c times, want 1"; fi
c=$(grep -c '^-- ifconfig -a:$' "$S2")
if [ "$c" = 2 ]; then ok; else bad "ifconfig printed $c times, want 2"; fi
# the kernel log: the first snapshot keeps the lines that look like
# trouble, later ones only what is new
has '^kmsg \[0.5\] eth0: link up 1000$' "$S2"
lacks '^kmsg \[1.000000\] kernel line 1$' "$S2"
has '^kmsg \[2.000000\] kernel line 2$' "$S2"
c=$(grep -c '^kmsg \[2.000000\] kernel line 2$' "$S2")
if [ "$c" = 1 ]; then ok; else bad "kernel line 2 logged $c times, want 1"; fi
# the PON state: once at the start, then each change, which starts 30 s
# of 1 s snapshots (as many as fast-<n>.log's 8 KiB cap holds); no
# regular ones meanwhile
has '\] pon: pon O1 initial sd=1 sync=1 alarms=SD rx=-20.00dBm$' "$D/boot-2.log"
has '\] pon: O1 -> O5: pon O5 operation sd=1 sync=1 alarms=SD rx=-20.00dBm; 1 s snapshots for 30 s$' "$D/boot-2.log"
c=$(grep -c '\] pon: ' "$D/boot-2.log")
if [ "$c" = 2 ]; then ok; else bad "$c pon lines, want 2"; fi
has '^== \[250.00\] fast +0 s$' "$F2"
has '^== \[251.00\] fast +1 s$' "$F2"
# the window (the boot's only one) fits one file of the ring and ends
# early at its cap, 7168 bytes
if [ "$(head -n 1 "$D/fast-2.log")" = "== [250.00] fast +0 s" ]; then ok; else
	bad "the O5 window does not start fast-2.log: $(head -n 1 "$D/fast-2.log")"
fi
absent "$D/fast-2.log.1"
has '^== \[259.00\] fast +9 s$' "$F2"
lacks '^== \[280.00\] fast +30 s$' "$F2"
has '\] debug.sh: fast window ends at +[0-9]* s: [0-9]* bytes, 7168 at most$' "$D/boot-2.log"
wend=$(sed -n 's/.*debug.sh: fast window ends at +\([0-9]*\) s: \([0-9]*\) bytes.*/\1 \2/p' "$D/boot-2.log")
wbytes=${wend#* } wend=${wend% *}
nf=$(grep -c '^== \[' "$F2")
if [ "$nf" = "$wend" ] && [ "$nf" -ge 10 ]; then ok; else bad "$nf fast snapshots, want $wend (10 or more)"; fi
if [ "$(wc -c < "$F2")" = "$wbytes" ] && [ "$wbytes" -le 7168 ]; then ok; else
	bad "the fast ring holds $(wc -c < "$F2") bytes, the window $wbytes (7168 at most)"
fi
has '^== \[240.00\] snapshot$' "$S2"
c=$(awk '/^== \[/ { t = $2; gsub(/[][]/, "", t); if (t + 0 > 240 && t + 0 < 300) n++ } END { print n + 0 }' "$S2")
if [ "$c" = 0 ]; then ok; else bad "$c regular snapshots between 240 and 300 s, want 0"; fi
has '^== \[300.00\] snapshot$' "$S2"
has '^pon O5 operation ' "$F2"
has '^net eth0 789/987 d2/4 br0 10/20 d0/0$' "$F2"
has '^mib cpu inU=' "$F2"
# the whole state at +0 s (nothing changes after), /proc/omci for the
# first 10 s and then every 10 s
c=$(grep -c '^-- state changed:$' "$F2")
if [ "$c" = 1 ]; then ok; else bad "fast state printed $c times, want 1"; fi
has '^storm lan uc=1/m13' "$F2"
has '^pvid lan=1 cpu=1 rg-lan=1 rg-cpu=1 vlan-function=1$' "$F2"
has '^l2 br0 vid 1 fid 1: ' "$F2"
has '^rg-storm 1 valid=1 port=3 type=3 meter=30$' "$F2"
has '^rg-acl 0 weight=500 fields=0x0/0x81 ports=0x1 ' "$F2"
# the daemon's trap lines: in the boot log, and new ones in the window
has '\] daemon: the management trap is gone from RG; added again$' "$D/boot-2.log"
has '\] daemon: the management trap did not stay after 3 tries; no longer checked$' "$D/boot-2.log"
c=$(grep -c '^daemon .*management trap is gone from RG' "$F2")
if [ "$c" = 3 ]; then ok; else bad "$c trap-gone lines in the fast window, want 3"; fi
has '^daemon .*management trap did not stay after 3 tries' "$F2"
has '^rg-intf 0 vlan=4009 ports=0x19 ' "$F2"
c=$(grep -c '^mib lan .* tpD=11$' "$F2")
if [ "$c" = "$nf" ]; then ok; else bad "port counters in $c fast snapshots, want $nf"; fi
lacks '^mib pon ' "$F2"
# the port counters in the regular snapshots every 60 s, with the RSS
c=$(grep -c '^mib pon ' "$S2") r=$(grep -c '^rss kB ' "$S2")
if [ "$c" = "$r" ]; then ok; else bad "port counters in $c regular snapshots, RSS in $r"; fi
c=$(grep -c '^-- omci devMode:$' "$F2")
# (every snapshot from +0 to +10 s, as many as the window kept; the cap
# comes before +20 s)
want=$nf
[ "$want" -le 11 ] || want=11
if [ "$c" = "$want" ]; then ok; else bad "/proc/omci read $c times, want $want"; fi
has '^devMode: bridge$' "$F2"
has '^veip: 1$' "$F2"
lacks '^-- omci wanInfo:$' "$F2"
# the caps hold; the run ends on time
for f in snap-2.log snap-2.log.1 fast-2.log link-2.log; do
	size=$(wc -c < "$D/$f")
	if [ "$size" -le 8192 ]; then ok; else bad "$f is $size bytes, half the ring 8192"; fi
done
# the O5 capture: noted; the whole state at +0 s, what changed at +10 and
# +30 s, the filtered kernel log at +0 and +10 s, the counters every 1 s
# for 20 s, into pon-2.log under its own cap
O2=$D/pon-2.log
has '\] debug.sh: O5: into pon-2.log /proc/omci devMode and l2 and the state now, 10 s and 30 s later (the state whole the boot'"'"'s first time, else what changed), the kernel log now and 10 s later, counters every 1 s for 20 s$' "$D/boot-2.log"
has '^== \[250.00\] pon dump +0 s$' "$O2"
has '^== \[260.00\] pon dump +10 s$' "$O2"
has '^== \[280.00\] pon dump +30 s$' "$O2"
c=$(grep -c '^== \[' "$O2")
if [ "$c" = 3 ]; then ok; else bad "$c pon dumps, want 3"; fi
# the later two as what changed: eth0.2 out of br0 at 255 s
c=$(grep -c '^-- changed since the first dump:$' "$O2")
if [ "$c" = 2 ]; then ok; else bad "$c pon dumps as changes, want 2"; fi
c=$(grep -c '^vlan 2-4095: member=0x9 untag=0x0 fid=1$' "$O2")
if [ "$c" = 1 ]; then ok; else bad "the VLAN table in $c dumps, want the first only"; fi
has '^- path eth0.2 mac=00:00:00:01:00:02 flags=0x1103 ' "$O2"
has '^+ path eth0.2 mac=00:00:00:01:00:02 flags=0x1003 ' "$O2"
c=$(grep -c '^+ path eth0.2 ' "$O2")
if [ "$c" = 2 ]; then ok; else bad "eth0.2's change in $c dumps, want 2 (+10 and +30 s)"; fi
lacks '^[-+] vlan ' "$O2"
# the kernel log at +0 and +10 s: the bridge's lines, not OMCI's floods,
# each cut at 120 bytes
c=$(grep -c '^-- kmsg (bridge, eth0, ports, rg; last 12):$' "$O2")
if [ "$c" = 2 ]; then ok; else bad "kernel log in $c dumps, want 2"; fi
has '^kmsg \[0.6\] br0: port 1(eth0.2) entering disabled state$' "$O2"
has '^kmsg \[0.5\] eth0: link up 1000$' "$O2"
has '^kmsg \[0.9\] rg: a line from RG' "$O2"
lacks 'wanif\[' "$O2"
lacks 'UNI ports' "$O2"
lacks 'TagVID' "$O2"
lacks 'kernel line' "$O2"
# RG's failed share meter reads: only counted, here or anywhere
c=$(grep -c '^kmsg: 2 RT_ERR_RG_SHAREMETER_GET_FAILED lines in the ring, left out$' "$O2")
if [ "$c" = 2 ]; then ok; else bad "share meter count line in $c dumps, want 2"; fi
lacks '^kmsg .*SHAREMETER' "$O2"
lacks 'SHAREMETER' "$S2"
lacks 'SHAREMETER' "$F2"
# /proc/omci devMode (answered to the reader here) in full once, then
# said to be the same; no l2 here (boot 5 has one)
c=$(grep -c '^-- omci devMode:$' "$O2")
if [ "$c" = 1 ]; then ok; else bad "devMode in full in $c dumps, want 1"; fi
has '^devMode: bridge$' "$O2"
c=$(grep -c '^-- omci devMode: the same as at 250.00$' "$O2")
if [ "$c" = 2 ]; then ok; else bad "devMode the same in $c dumps, want 2"; fi
c=$(grep -c '^-- omci l2: none$' "$O2")
if [ "$c" = 3 ]; then ok; else bad "l2 none in $c dumps, want 3"; fi
lacks 'odi-debug: omci' "$O2"
lacks 'odi-debug: omci' "$F2"
w=$(awk '/^kmsg / && length($0) > 125 { n++ } END { print n + 0 }' "$O2")
if [ "$w" = 0 ]; then ok; else bad "$w kernel log lines over 120 bytes"; fi
has '^pon O5 operation ' "$O2"
has '^pvid lan=1 cpu=1 rg-lan=1 rg-cpu=1 vlan-function=1$' "$O2"
has '^port lan accept=0 igr-filter=1 acl=1$' "$O2"
has '^vlan 2-4095: member=0x9 untag=0x0 fid=1$' "$O2"
has '^rg-vlan 1: ivl=1 member=0x9 untag=0x9 customer=0$' "$O2"
has '^meter 0-15: rate=1000 ifg=0 mode=pps$' "$O2"
has '^rg-meter 0-15: rate=2000 ifg=1$' "$O2"
has '^rg-storm 0 valid=1 port=0 type=3 meter=30$' "$O2"
has '^rg-acl 0 weight=500 ' "$O2"
has '^rg-intf 0 vlan=4009 ' "$O2"
has '^acl 95 template=0 ports=0x4 fwd=0 act=0 to=0x0$' "$O2"
has '^l2 br0 vid 4009 fid 1: port=3 flags=0x4 index=37$' "$O2"
lacks '^pin l2 \|^pin arp ' "$O2"
has '^mib cpu inU=' "$O2"
has '^-- brctl showmacs br0:$' "$O2"
has '^path br0 mac=02:aa:bb:cc:dd:01 flags=0x1003 ' "$O2"
has '^arp 192.168.1.2 ' "$O2"
has '^\[250.00\] +0 eth0.2 rx=70 tx=5 br0 rx=5 tx=5 lan in=6 out=24 drop=26 tpD=11 cpu in=[0-9]* out=[0-9]* icmp echo=0 reply=0 br0 ports=1 eth0.2 brport=yes promisc=yes$' "$O2"
has '^\[270.00\] +20 eth0.2 .* br0 ports=0 eth0.2 brport=no promisc=no$' "$O2"
lacks '^\[271.00\] +21 ' "$O2"
c=$(grep -c '^\[[0-9.]*\] +[0-9]* eth0.2 ' "$O2")
if [ "$c" = 21 ]; then ok; else bad "$c counter lines, want 21"; fi
lacks 'cap reached' "$O2"
size=$(wc -c < "$O2")
if [ "$size" -le 20480 ]; then ok; else bad "pon-2.log is $size bytes, cap 20480"; fi
# nothing before O5
absent "$D/pon-1.log"
# the host link up at 330 s: noted, a snapshot at once and the regular
# ones after it into link-2.log, with the network path; none before it
has '\] debug.sh: host up (port up, SerDes status 0x00000111): snapshots into link-2.log from now$' "$D/boot-2.log"
c=$(grep -c 'debug.sh: host up' "$D/boot-2.log")
if [ "$c" = 1 ]; then ok; else bad "host link noted $c times, want 1"; fi
has '^== \[330.00\] snapshot$' "$L2"
has '^== \[390.00\] snapshot$' "$L2"
lacks '^== \[300.00\] snapshot$' "$L2"
lacks '^== \[330.00\] snapshot$' "$S2"
lacks '^path ' "$S2"
has '^path eth0.2 mac=00:00:00:01:00:02 flags=0x1003 rx=70 rxdrop=5 tx=5 txdrop=5 txerr=5$' "$L2"
has '^path br0 mac=02:aa:bb:cc:dd:01 ' "$L2"
c=$(grep -c '^path eth0 ' "$L2")
if [ "$c" = 2 ]; then ok; else bad "path lines in $c link snapshots, want 2"; fi
has '^snmp Ip InReceives=34 InHdrErrors=0 InAddrErrors=0 InDiscards=0 InDelivers=34 OutRequests=6$' "$L2"
has '^snmp Icmp InMsgs=0 InEchos=0 OutMsgs=0 OutEchoReps=0$' "$L2"
has '^snmp Udp InDatagrams=30 NoPorts=4 InErrors=0 OutDatagrams=6$' "$L2"
lacks '^snmp Tcp' "$L2"
lacks '^snmp IcmpMsg' "$L2"
# the rarely changing part once (it never changes here), and the whole
# state again at the link
c=$(grep -c '^-- path changed:$' "$L2")
if [ "$c" = 1 ]; then ok; else bad "path state printed $c times, want 1"; fi
has '^-- state changed:$' "$L2"
has '^ip route$' "$L2"
has '^arp 192.168.1.2 ' "$L2"
has '^sysctl all rp_filter=0 arp_ignore=- arp_filter=- accept_local=-$' "$L2"
has '^sysctl br0 rp_filter=- arp_ignore=1 ' "$L2"
has '^rtl8686gmac: dev_port_mapping$' "$L2"
has '^dev_port_mapping: 0 eth0.2 $' "$L2"
size=$(wc -c < "$L2")
if [ "$size" -le 16384 ]; then ok; else bad "link-2.log is $size bytes, cap 16384"; fi
has '\] debug.sh: snapshots end$' "$D/boot-2.log"
absent "$T/tmp/odi-snap.out"

# -- boot 3: too little free space to gzip boot 2's files: kept as they are
boot
init
DEBUG_FREE_KB=65 DEBUG_END=0 timeout 30 sh "$DBG" snap
exists "$D/boot-2.log"
absent "$D/boot-2.log.gz"
has 'debug.sh: boot-2.log not gzipped: not enough free space' "$D/boot-3.log"

# -- no log this boot (debug-boot is 0): snap stops at once, notes refused
boot
echo 0 > "$T/run/debug-boot"
if timeout 10 sh "$DBG" snap; then ok; else bad "snap with no log this boot"; fi
absent "$D/snap-4.log"
sh "$DBG" note "should not land"
absent "$T/run/debug-pending"

# -- boot 4: a window that is not into O5 ends at 7 KiB; a change during
# a window carries it on (O1 -> O2 at 20 s, O2 -> O3 at 25 s); the next
# window starts a file of its own (O3 -> O1 at 120 s)
boot
init
printf '20 2\n25 3\n120 1\n' > "$T/pon-seq"
# and the kernel's ring full (its line count never moves)
: > "$T/dmesg.full"
if DEBUG_END=200 timeout 300 sh "$DBG" snap; then ok; else bad "snap (boot 4) failed"; fi
rm -f "$T/pon-seq" "$T/dmesg.full"
# a full kernel ring: each new line still logged, once
cat "$D/snap-4.log.1" "$D/snap-4.log" "$D/fast-4.log.1" "$D/fast-4.log" 2> /dev/null |
	sed -n 's/^kmsg \(\[[0-9]*\.000000\] kernel line [0-9]*\)$/\1/p' > "$T/kmsg-4"
c=$(sort -u "$T/kmsg-4" | wc -l) d=$(sort "$T/kmsg-4" | uniq -d | wc -l)
if [ "$c" -ge 20 ] && [ "$d" = 0 ]; then ok; else
	bad "a full kernel ring: $c kernel lines logged (want 20 or more), $d of them twice"
fi
lacks 'ring wrapped' "$D/snap-4.log"
B4=$D/boot-4.log
has '\] pon: O1 -> O2: ' "$B4"
has '\] pon: O2 -> O3: ' "$B4"
has '\] pon: O3 -> O1: ' "$B4"
c=$(grep -c 'debug.sh: fast window ends at +[0-9]* s: [0-9]* bytes, 7168 at most$' "$B4")
if [ "$c" = 2 ]; then ok; else bad "$c windows ended at 7 KiB, want 2"; fi
cat "$D/fast-4.log.1" "$D/fast-4.log" > "$T/fast-4.all"
has '^== \[25.00\] fast +5 s$' "$T/fast-4.all"
lacks '^== \[25.00\] fast +0 s$' "$T/fast-4.all"
if [ "$(head -n 1 "$D/fast-4.log.1")" = "== [20.00] fast +0 s" ]; then ok; else
	bad "fast-4.log.1 does not start with the first window: $(head -n 1 "$D/fast-4.log.1")"
fi
if [ "$(head -n 1 "$D/fast-4.log")" = "== [120.00] fast +0 s" ]; then ok; else
	bad "fast-4.log does not start with the second window: $(head -n 1 "$D/fast-4.log")"
fi
for f in fast-4.log fast-4.log.1; do
	size=$(wc -c < "$D/$f")
	if [ "$size" -le 7168 ]; then ok; else bad "$f is $size bytes, a window 7168 at most"; fi
done
# boot 2's ring files gzipped like the rest
exists "$D/snap-2.log.1.gz"
absent "$D/snap-2.log.1"

# -- boot 5: the ONU re-ranges (O5 -> O3 -> O5, an omci_app restart):
# the second O5 capture is all what changed since the boot's first dump,
# and /proc/omci/l2, which omcidrv printk()s, is in full only when it
# changed (the OLT's rules change at 375 s); all of it under pon-5.log's
# cap
boot
init
n5=$(cat "$T/run/debug-boot")
: > "$P/omci/l2"
printf '250 5\n350 3\n353 5\n' > "$T/pon-seq"
if DEBUG_END=420 timeout 300 sh "$DBG" snap; then ok; else bad "snap (boot 5) failed"; fi
rm -f "$T/pon-seq" "$P/omci/l2"
O5=$D/pon-$n5.log
c=$(grep -c '^== \[[0-9.]*\] pon dump ' "$O5")
if [ "$c" = 6 ]; then ok; else bad "$c pon dumps in boot 5, want 6"; fi
has '^== \[353.00\] pon dump +0 s$' "$O5"
has '^== \[383.00\] pon dump +30 s$' "$O5"
c=$(grep -c '^-- changed since the first dump:$' "$O5")
if [ "$c" = 5 ]; then ok; else bad "$c dumps as changes in boot 5, want 5"; fi
c=$(grep -c '^vlan 2-4095: ' "$O5")
if [ "$c" = 1 ]; then ok; else bad "the VLAN table in $c dumps of boot 5, want 1"; fi
c=$(grep -c '^-- omci l2:$' "$O5")
if [ "$c" = 2 ]; then ok; else bad "l2 in full in $c dumps, want 2 (250 and 383 s)"; fi
c=$(grep -c '^-- omci l2: the same as at 250.00$' "$O5")
if [ "$c" = 4 ]; then ok; else bad "l2 the same in $c dumps, want 4"; fi
has '^Index 128 Upstream: C-VID 10, UNI 0 -> assign VID 66$' "$O5"
c=$(grep -c '^Index 129 Downstream: ' "$O5")
if [ "$c" = 1 ]; then ok; else bad "the later l2 rule printed $c times, want 1"; fi
lacks 'odi-debug: omci' "$O5"
c=$(grep -c '\] debug.sh: O5: ' "$D/boot-$n5.log")
if [ "$c" = 2 ]; then ok; else bad "$c O5 notes in boot 5, want 2"; fi
lacks 'cap reached' "$O5"
size=$(wc -c < "$O5")
if [ "$size" -le 20480 ]; then ok; else bad "pon-$n5.log is $size bytes, cap 20480"; fi

# -- bad usage
if sh "$DBG" bogus > /dev/null 2>&1; then bad "bad usage accepted"; else ok; fi

echo "test-debug: $n checks, $fails failed"
[ $fails -eq 0 ]
