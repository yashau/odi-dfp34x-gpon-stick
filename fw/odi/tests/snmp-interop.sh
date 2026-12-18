#!/bin/sh
# Interop: net-snmp and libsmi (tests/snmp/Dockerfile, pinned) against
# odi-host's agent on the fake backend. smilint checks mib/ODI-MIB.txt;
# snmpwalk and snmpbulkwalk read the whole MIB through ODI-MIB; snmpget
# with a wrong community gets no answer; snmpset is refused; snmptrapd
# receives and decodes the daemon's traps. Needs Docker; host-side only.
# usage: sh tests/snmp-interop.sh ./odi-host
set -u
[ $# -eq 1 ] && [ -x "$1" ] || { echo "usage: $0 path/to/odi-host" >&2; exit 2; }

ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
HERE=$(cd "$(dirname "$0")" && pwd)
MIB=$(cd "$HERE/../mib" && pwd)
IMAGE=odi-snmp-tools:$(sha256sum "$HERE/snmp/Dockerfile" | cut -c1-16)
PORT=${SNMP_PORT:-39161} TPORT=${SNMP_TRAP_PORT:-39162}
T=$(mktemp -d "${TMPDIR:-.}/odi-snmp.XXXXXX") || exit 1
fails=0 n=0 dpid='' trapd=''
cleanup() {
	[ -n "$dpid" ] && kill "$dpid" 2>/dev/null
	[ -n "$trapd" ] && docker rm -f "$trapd" >/dev/null 2>&1
	rm -rf "$T"
}
trap cleanup EXIT

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "FAIL: $*" >&2; }
has() { if grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
lacks() { if grep -q -- "$1" "$2"; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
tools() {
	docker run --rm --network host -u "$(id -u):$(id -g)" -v "$MIB:/mib:ro" -v "$T:/t" \
		"$IMAGE" "$@"
}

docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -q -t "$IMAGE" "$HERE/snmp" >/dev/null ||
	{ echo "snmp-interop: cannot build $IMAGE" >&2; exit 1; }

# The MIB: smilint at its strictest level prints nothing.
tools smilint -l 9 -s /mib/ODI-MIB.txt >"$T/smilint" 2>&1
if [ -s "$T/smilint" ]; then bad "smilint"; cat "$T/smilint" >&2; else ok; fi

# snmptrapd first, so it sees the coldStart.
cat >"$T/snmptrapd.conf" <<'EOF'
disableAuthorization yes
EOF
trapd=$(docker run -d --network host -u "$(id -u):$(id -g)" -v "$MIB:/mib:ro" -v "$T:/t" "$IMAGE" \
	snmptrapd -f -C -c /t/snmptrapd.conf -Lf /t/traps -m +ODI-MIB -M +/mib \
	"udp:127.0.0.1:$TPORT") || { echo "snmp-interop: snmptrapd" >&2; exit 1; }
for _ in 1 2 3 4 5 6 7 8 9 10; do
	grep -q 'NET-SNMP version' "$T/traps" 2>/dev/null && break
	sleep 1
done

mkdir -p "$T/cfg" "$T/run" "$T/root/etc" "$T/root/proc"
echo "V1.1.4-250620 --  Fri Jun 20 04:58:34 PM CST 2025" >"$T/root/etc/version"
echo "console=ttyS0,57600 root=31:5 rootfstype=squashfs" >"$T/root/proc/cmdline"
cat >"$T/root/proc/mtd" <<'EOF'
dev:    size   erasesize  name
mtd1: 00000400 00001000 "env"
mtd4: 00004000 00001000 "k0"
mtd5: 00010000 00001000 "r0"
mtd6: 00004000 00001000 "k1"
mtd7: 00010000 00001000 "r1"
EOF
cat >"$T/cfg/odi.toml" <<EOF
[identity]
gpon_sn = "ABCD00000001"
[snmp]
enable = true
community = "c0mm"
port = $PORT
allowed_sources = ["127.0.0.0/8"]
sys_name = "stick"
trap_receivers = ["127.0.0.1:$TPORT"]
EOF
ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_ROOT="$T/root" ODI_DEVLOG="$T/devlog" \
	"$ODI" daemon --foreground >"$T/daemon" 2>&1 &
dpid=$!
for _ in 1 2 3 4 5 6 7 8 9 10; do
	grep -q 'SNMP agent on udp port' "$T/daemon" && break
	sleep 1
done
has "SNMP agent on udp port $PORT" "$T/daemon"
sleep 6 # the first omci_app check is at the 5th pass

S="-v2c -c c0mm -m +ODI-MIB -M +/mib -r1 -t2 127.0.0.1:$PORT"
# shellcheck disable=SC2086
tools snmpwalk $S .1.3.6.1 >"$T/walk" 2>&1
# shellcheck disable=SC2086
tools snmpbulkwalk -Cr7 $S .1.3.6.1 >"$T/bulk" 2>&1
has '^SNMPv2-MIB::sysDescr.0 = STRING: DFP-34X-2IY3 GPON ONU stick, odi [^ ]*, stock base V1.1.4-250620$' "$T/walk"
has '^SNMPv2-MIB::sysObjectID.0 = OID: ODI-MIB::odiMIB$' "$T/walk"
has '^SNMPv2-MIB::sysName.0 = STRING: stick$' "$T/walk"
has '^ODI-MIB::odiGponState.0 = INTEGER: o5Operation(5)$' "$T/walk"
has '^ODI-MIB::odiGponRecoveryState.0 = INTEGER: disabled(5)$' "$T/walk"
has '^ODI-MIB::odiGponAlarmSd.0 = INTEGER: true(1)$' "$T/walk"
has '^ODI-MIB::odiGponAlarmLos.0 = INTEGER: false(2)$' "$T/walk"
has '^ODI-MIB::odiGponInOctets.0 = Counter64: ' "$T/walk"
has '^ODI-MIB::odiOpticsRxPower.0 = INTEGER: -2000 0.01 dBm$' "$T/walk"
has '^ODI-MIB::odiOpticsTemperature.0 = INTEGER: 455 0.1 degrees Celsius$' "$T/walk"
has '^ODI-MIB::odiStockBase.0 = STRING: V1.1.4-250620$' "$T/walk"
has '^ODI-MIB::odiHostLinkDropped.0 = INTEGER: false(2)$' "$T/walk"
has '^ODI-MIB::odiSafeModeActive.0 = INTEGER: false(2)$' "$T/walk"
has '^ODI-MIB::odiGponSerial.0 = STRING: ABCD00000001$' "$T/walk"
has '^ODI-MIB::odiRunningBank.0 = INTEGER: 0$' "$T/walk"
has '^ODI-MIB::odiOmciAppRunning.0 = INTEGER: true(1)$' "$T/walk"
lacks 'Wrong Type\|Error\|Timeout\|OID not increasing' "$T/walk"
# the walk of the whole tree ends where the MIB view does
has '= No more variables left in this MIB View' "$T/walk"
lacks 'Wrong Type\|Error\|Timeout\|OID not increasing' "$T/bulk"
# every object (the fake makes them all readable), the same in either walk
sed -n '/No more variables/!s/ = .*//p' "$T/walk" >"$T/walk.names"
sed -n '/No more variables/!s/ = .*//p' "$T/bulk" >"$T/bulk.names"
if [ "$(grep -c . "$T/walk.names")" = 42 ]; then ok; else bad "want 42 objects in the walk"; cat "$T/walk" >&2; fi
if cmp -s "$T/walk.names" "$T/bulk.names"; then ok; else bad "walk and bulkwalk differ"; diff "$T/walk.names" "$T/bulk.names" >&2; fi

# shellcheck disable=SC2086
tools snmpget $S sysUpTime.0 odiGponSerial.0 odiConfigState.0 >"$T/get" 2>&1
has '^ODI-MIB::odiConfigState.0 = INTEGER: idle(0)$' "$T/get"
tools snmpget -v2c -c c0mm -m +ODI-MIB -M +/mib -r0 -t2 "127.0.0.1:$PORT" \
	odiGponState.7 >"$T/inst" 2>&1
has 'No Such Instance' "$T/inst"
tools snmpget -v2c -c wrong -r0 -t2 "127.0.0.1:$PORT" 1.3.6.1.2.1.1.5.0 >"$T/wrong" 2>&1
has 'Timeout' "$T/wrong"
tools snmpset -v2c -c c0mm -r0 -t2 "127.0.0.1:$PORT" 1.3.6.1.2.1.1.5.0 s x >"$T/set" 2>&1
has 'noAccess' "$T/set"

# traps: coldStart, then the fake's raised SD alarm
for _ in 1 2 3 4 5 6 7 8 9 10; do
	grep -q 'odiAlarmRaised' "$T/traps" && break
	sleep 1
done
has 'SNMPv2-MIB::snmpTrapOID.0 = OID: SNMPv2-MIB::coldStart' "$T/traps"
has 'SNMPv2-MIB::snmpTrapOID.0 = OID: ODI-MIB::odiAlarmRaised' "$T/traps"
has 'ODI-MIB::odiEventAlarm.0 = INTEGER: sd(5)' "$T/traps"
has 'ODI-MIB::odiEventRepeat.0 = Gauge32: 0' "$T/traps"
lacks 'Wrong Type\|Bad\|bad' "$T/traps"

if [ "$fails" != 0 ]; then
	echo "--- daemon" >&2
	cat "$T/daemon" >&2
fi
# SNMP_KEEP=<dir> keeps what the tools printed
[ -n "${SNMP_KEEP:-}" ] && cp "$T/walk" "$T/bulk" "$T/get" "$T/set" "$T/wrong" "$T/traps" "$SNMP_KEEP/"
echo "snmp-interop: $n checks, $fails failed"
[ "$fails" = 0 ]
