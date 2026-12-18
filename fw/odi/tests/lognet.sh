#!/bin/sh
# odi daemon's logging, DNS and NTP against fake servers on 127.0.0.1
# (tests/fakenet.py), with odi-host on a fake root whose clock starts in
# 1970, as the stick's does.
# usage: sh tests/lognet.sh ./odi-host
set -u

ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-.}/odi-lognet.XXXXXX") || exit 1
T=$(cd "$T" && pwd)
R=$T/root
export ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_LOG="$T/log" ODI_NO_TIMER=1
export ODI_FAKE_ROOT="$R" ODI_DAEMON_TICK_MS=100
fails=0 n=0 dpid='' npid=''

cleanup() {
	[ -n "$dpid" ] && kill "$dpid" 2>/dev/null
	[ -n "$npid" ] && kill "$npid" 2>/dev/null
	wait 2>/dev/null
	rm -rf "$T"
}
trap cleanup EXIT

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "FAIL: $*" >&2; }
run() {
	want=$1; shift
	timeout 30 "$ODI" "$@" >"$T/out" 2>&1 </dev/null
	rc=$?
	if [ "$rc" = "$want" ]; then ok; else bad "odi $* -> rc $rc, want $want"; cat "$T/out" >&2; fi
}
# has/lacks on a file that is not there fail: a missing file proves nothing
has() { if [ ! -e "$2" ]; then bad "no file $2 (has $1)"; elif grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
hasE() { if grep -Eq -- "$1" "$2"; then ok; else bad "$2 lacks /$1/"; cat "$2" >&2; fi; }
lacks() { if [ ! -e "$2" ]; then bad "no file $2 (lacks $1)"; elif grep -q -- "$1" "$2"; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
count() { # <n> <pattern> <file>
	c=$(grep -c -- "$2" "$3")
	if [ "$c" = "$1" ]; then ok; else bad "$3: $c lines with $2, want $1"; fi
}
# wait_for <pattern> <file>: up to 15 s
wait_for() {
	i=0
	while ! grep -q -- "$1" "$2" 2>/dev/null; do
		i=$((i + 1))
		if [ $i -gt 150 ]; then bad "timed out waiting for $1 in $2"; return 1; fi
		sleep 0.1
	done
	ok
}
# send a datagram to the daemon's /dev/log
devlog() {
	python3 -I -c 'import socket,sys; s=socket.socket(socket.AF_UNIX,socket.SOCK_DGRAM); s.sendto(sys.argv[2].encode(),sys.argv[1])' "$T/run/dev-log" "$1"
}
start_daemon() {
	"$ODI" daemon --foreground >"$T/dout" 2>&1 </dev/null &
	dpid=$!
	wait_for 'odi daemon: started' "$T/dout"
}
stop_daemon() {
	kill "$dpid"
	wait "$dpid" 2>/dev/null
	dpid=''
}
# the stick's clock at boot: 1970 plus 100 s of uptime
boot_clock() { echo $((100000000 - $(date +%s) * 1000000)) >"$R/fake/clock"; }

command -v python3 >/dev/null || { echo "lognet: python3 is needed" >&2; exit 1; }
mkdir -p "$R/fake" "$T/cfg" "$T/run"
python3 -I "$HERE/fakenet.py" --dir "$T/net" --name time.test=127.0.0.1 \
	--name logs.test=127.0.0.1 --name traps.test=127.0.0.1 >"$T/net.out" 2>&1 &
npid=$!
i=0
while [ ! -s "$T/net/ports" ] && [ $i -lt 100 ]; do i=$((i + 1)); sleep 0.1; done
port() { sed -n "s/^$1=//p" "$T/net/ports"; }
P_ntp=$(port ntp) P_kod=$(port kod) P_silent=$(port silent) P_dns=$(port dns)
P_syslog=$(port syslog) P_trap=$(port trap) P_free=$(port free)
: "${P_ntp:?fakenet did not start}"

# -- the first boot: kernel lines from before the daemon, a KoD server
boot_clock
printf '<3>[    1.500000] eth0: link down\n<6>odi init: done, 0 failures\n' >"$T/run/proc-kmsg"
cat >"$T/cfg/odi.toml" <<EOF
[identity]
gpon_sn = "ABCD12345678"

[management]
dns = ["127.0.0.1:$P_dns", "192.0.2.53"]

[ntp]
servers = ["127.0.0.1:$P_kod", "time.test:$P_ntp"]

[log]
targets = ["logs.test:$P_syslog"]
hostname = "stick1"
EOF
run 0 show time
has 'not synced: no RTC and no saved time' "$T/out"
start_daemon
wait_for 'first sync' "$T/net/syslog.log"
S=$T/net/syslog.log
# what came before the sync: nil timestamp, uptime, the kernel's level
has '<3>1 - stick1 kernel - - \[timeQuality tzKnown="1" isSynced="0"\]\[meta sysUpTime="150"\] eth0: link down' "$S"
has '<30>1 - stick1 odi - - \[timeQuality tzKnown="1" isSynced="0"\]\[meta sysUpTime="[0-9]*"\] odi init: done' "$S"
has "<30>1 - stick1 odi $dpid - \\[timeQuality.*odi daemon: started" "$S"
# the sync itself, stamped
hasE "^<29>1 20[0-9]{2}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\\.[0-9]{6}Z stick1 odi $dpid ntp \\[ntp@1187710599 server=\"time.test:$P_ntp\" addr=\"127.0.0.1\" offset=\"\\+[0-9.]+\" delay=\"[0-9.]+\" stratum=\"2\" action=\"step\"\\] first sync: clock stepped by" "$S"
has 'clock step 17' "$T/log"
has "kod " "$T/net/ntp.log"
run 0 show time
has 'state       synced' "$T/out"
has "server      time.test:$P_ntp (127.0.0.1)" "$T/out"
hasE 'offset      \+[0-9]+\.[0-9]{6} s, stepped' "$T/out"
has 'last sync   20' "$T/out"
has 'next        in ' "$T/out"
# the clock is real now: odi.clock was saved (once a day at most)
now=$(date +%s)
saved=$(cat "$T/cfg/odi.clock" 2>/dev/null || echo 0)
if [ $((saved - now)) -le 5 ] && [ $((now - saved)) -le 5 ]; then ok; else bad "odi.clock $saved, now $now"; fi
# local syslog and omci_app, after the sync: real timestamps
devlog '<30>Dec 16 10:00:00 dropbear[42]: Exit (root)'
wait_for 'dropbear 42' "$S"
hasE '^<30>1 20[0-9-]{8}T[0-9:]{8}\.[0-9]{6}Z stick1 dropbear 42 - - Exit \(root\)$' "$S"
printf 'omci says hi\n' >"$T/run/omci-out"
wait_for 'omci says hi' "$S"
hasE '^<30>1 20[^ ]+Z stick1 omci_app 1234 - - omci says hi$' "$S"
# a PON state change: an event with structured data
echo 2 >"$R/fake/pon_state"
wait_for 'O2 standby' "$S"
hasE "^<29>1 20[^ ]+Z stick1 odi $dpid gpon \[gpon@1187710599 state=\"O2\" prev=\"O5\"\] PON state O5 operation -> O2 standby\$" "$S"
echo 5 >"$R/fake/pon_state"
wait_for 'O2 standby -> O5 operation' "$S"
# DNS: random IDs and source ports; resolv.conf has the port-53 resolver
has 'time.test ' "$T/net/dns.log"
has 'logs.test ' "$T/net/dns.log"
ids=$(awk '{print $2}' "$T/net/dns.log" | sort -u | wc -l)
qs=$(wc -l <"$T/net/dns.log")
ports=$(awk '{print $3}' "$T/net/dns.log" | sort -u | wc -l)
if [ "$ids" = "$qs" ] && [ "$ports" = "$qs" ] && [ "$qs" -ge 2 ]; then ok; else
	bad "DNS queries $qs, distinct IDs $ids, distinct ports $ports"; cat "$T/net/dns.log" >&2; fi
has 'nameserver 192.0.2.53' "$T/run/resolv.conf"
lacks '127.0.0.1' "$T/run/resolv.conf"
# the ring: odi log
run 0 log
has '\[    1.500\] kern.err kernel: eth0: link down' "$T/out"
hasE '^20[0-9-]{8} [0-9:]{8} daemon.info dropbear\[42\]: Exit \(root\)$' "$T/out"
has "daemon.debug odi\\[$dpid\\]: 127.0.0.1:$P_kod: kiss-o'-death RATE" "$T/out"
has 'daemon.info omci_app\[1234\]: omci says hi' "$T/out"
lacks "kiss-o'-death" "$S"  # debug is below log.level
run 0 log -n 1
count 1 '' "$T/out"
run 2 log -n
run 0 show dns time.test
has "resolvers   127.0.0.1:$P_dns" "$T/out"
has 'time.test   127.0.0.1' "$T/out"
run 1 show dns nx.test
has 'nx.test: no such name' "$T/out"

# -- live changes: format, level, ring size
run 0 set log.format rfc3164
run 0 config apply
has 'odi daemon picks up the change' "$T/out"
sleep 0.5
devlog '<30>dropbear[43]: second'
wait_for 'dropbear\[43\]: second' "$S"
hasE '^<30>[A-Z][a-z]{2} [ 0-9][0-9] [0-9:]{8} stick1 dropbear\[43\]: second$' "$S"
run 0 set log.level err
run 0 config apply
sleep 0.5
devlog '<30>x[1]: info-line'
devlog '<27>x[2]: err-line'
wait_for 'err-line' "$S"
lacks 'info-line' "$S"
run 0 set log.ring_kb 4
run 0 config apply
i=0
while [ "$(wc -c <"$T/run/log")" != 4128 ] && [ $i -lt 50 ]; do i=$((i + 1)); sleep 0.1; done
if [ "$(wc -c <"$T/run/log")" = 4128 ]; then ok; else bad "ring not resized"; fi
run 0 log
has 'x\[2\]: err-line' "$T/out"
has 'log ring is now 4 KiB' "$T/out"
run 0 set log.ring_kb 5
run 1 config apply
has 'power of two' "$T/out"
run 1 set log.targets 'bad host'
run 0 unset log.ring_kb
run 0 unset log.level
run 0 unset log.format
# log.hostname empty: "odi", never the GPON serial
run 0 unset log.hostname
run 0 config apply
sleep 0.5
devlog '<30>x[3]: default-host'
wait_for 'default-host' "$S"
hasE '^<30>1 20[^ ]+Z odi x 3 - - default-host$' "$S"
lacks 'ABCD12345678' "$S"
# a target added by config apply gets only new lines, not the ring
run 0 set log.targets "logs.test:$P_syslog" "127.0.0.1:$P_syslog"
run 0 config apply
sleep 0.5
devlog '<30>x[4]: two-targets'
wait_for 'two-targets' "$S"
sleep 0.5
count 2 'two-targets' "$S"
count 1 'eth0: link down' "$S"
count 1 'default-host' "$S"
run 0 set log.targets "logs.test:$P_syslog"
run 0 config apply
stop_daemon
has 'odi daemon: stopped' "$T/dout"
if [ -e "$T/run/dev-log" ]; then bad "dev-log left behind"; else ok; fi
# LOGNET_SAVE=<file>: keep what the syslog server got (to run a real
# RFC 5424 parser over it)
[ -z "${LOGNET_SAVE:-}" ] || cp "$S" "$LOGNET_SAVE"

# -- a restarted daemon: the ring is kept, nothing is sent twice, and the
# clock (synced) is slewed from now on
before=$(wc -l <"$S")
: >"$T/log"
rm "$T/run/proc-kmsg" # read; /proc/kmsg hands out each line once
start_daemon
wait_for 'clock slew' "$T/log"
lacks 'clock step' "$T/log"
sleep 0.5
count 1 'eth0: link down' "$S"
run 0 log
has 'odi daemon: started' "$T/out"
count 2 'odi daemon: started' "$T/out"
stop_daemon
if [ "$(wc -l <"$S")" -gt "$before" ]; then ok; else bad "nothing sent after the restart"; fi

# -- SNMP traps to a receiver named by host name: resolved, then sent; a
# name that does not resolve is logged once and gets nothing
rm -rf "${T:?}/run" && mkdir -p "$T/run"
cat >"$T/cfg/odi.toml" <<EOF
[management]
dns = ["127.0.0.1:$P_dns"]

[snmp]
enable = true
community = "c0mm"
listen = "127.0.0.1"
port = $P_free
trap_receivers = ["traps.test:$P_trap"]
EOF
start_daemon
# coldStart (snmpTrapOID 1.3.6.1.6.3.1.1.5.1), held until traps.test resolves
wait_for '06092b0601060301010501' "$T/net/trap.log"
count 1 '63306d6d' "$T/net/trap.log" # community c0mm, sent once
has 'traps.test ' "$T/net/dns.log"
# traps: <n> lines in trap.log, up to 15 s
traps() {
	i=0
	while [ "$(cat "$T/net/trap.log" 2>/dev/null | grep -c 63306d6d)" -lt "$1" ]; do
		i=$((i + 1))
		if [ $i -gt 150 ]; then bad "timed out waiting for $1 traps"; return 1; fi
		sleep 0.1
	done
	ok
}
# logged <n> <pattern>: n lines in odi log, up to 15 s; the agent logs an
# event in the same pass that sends its trap, before it does
logged() {
	i=0
	while timeout 30 "$ODI" log >"$T/out" 2>&1 </dev/null; [ "$(grep -c -- "$2" "$T/out")" -lt "$1" ]; do
		i=$((i + 1))
		if [ $i -gt 150 ]; then bad "timed out waiting for $1 log lines with $2"; return 1; fi
		sleep 0.1
	done
	ok
}
echo 2 >"$R/fake/pon_state" # gponDown
traps 2
run 0 log
lacks 'trapReceiver\|does not resolve' "$T/out"
echo 5 >"$R/fake/pon_state" # gponUp
traps 3
run 0 set snmp.trap_receivers "nx.test:$P_trap"
run 0 config apply
logged 1 'trap receiver nx.test does not resolve (no such name)'
rm -f "$T/net/trap.log"
echo 2 >"$R/fake/pon_state"
logged 2 'GPON down'
echo 5 >"$R/fake/pon_state"
logged 2 'GPON up'
sleep 0.5 # a datagram sent would be in by now
if [ -e "$T/net/trap.log" ]; then bad "a trap went to nx.test"; else ok; fi
run 0 log
count 1 'trap receiver nx.test does not resolve (no such name)' "$T/out"
stop_daemon

# -- a server that never answers; no resolver for a name
rm -rf "${T:?}/run" && mkdir -p "$T/run"
boot_clock
cat >"$T/cfg/odi.toml" <<EOF
[ntp]
servers = ["127.0.0.1:$P_silent"]
EOF
start_daemon
i=0
while ! grep -q 'err=no reply' "$T/run/time" 2>/dev/null && [ $i -lt 60 ]; do i=$((i + 1)); sleep 0.1; done
run 0 show time
has 'not synced' "$T/out"
has 'error       no reply (1 failed round)' "$T/out"
has 'next        in 1[0-9] s' "$T/out"
stop_daemon
rm -rf "${T:?}/run" && mkdir -p "$T/run"
cat >"$T/cfg/odi.toml" <<EOF
[ntp]
servers = ["time.test:$P_ntp"]
EOF
start_daemon
i=0
while ! grep -q 'err=cannot resolve' "$T/run/time" 2>/dev/null && [ $i -lt 60 ]; do i=$((i + 1)); sleep 0.1; done
run 0 show time
has 'cannot resolve: no DNS resolver' "$T/out"
stop_daemon
rm -f "$T/cfg/odi.toml"
run 0 show time
has 'ntp         off (ntp.servers is empty)' "$T/out"

echo "lognet: $n checks, $fails failed"
[ "$fails" = 0 ]
