#!/bin/sh
# Trial-guard tests: `odi init` on a trial boot of a new bank (running
# bank != sw_commit), with odi-host (fake backend) on a fake root. The
# guard checks every 100 ms here instead of 5 s.
# usage: sh tests/guard.sh ./odi-host
set -u

ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
T=$(mktemp -d "${TMPDIR:-.}/odi-guard.XXXXXX") || exit 1
R=$T/root
SLEEPER=
cleanup() {
	[ -n "$SLEEPER" ] && kill "$SLEEPER" 2>/dev/null
	# stop any guard still armed, then let it see that
	[ -f "$T/run/trial-guard" ] && sed -i 's/^state=armed$/state=committed/' "$T/run/trial-guard"
	sleep 0.3
	rm -rf "$T"
}
trap cleanup EXIT
export ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_LOG="$T/log" ODI_NO_TIMER=1
export ODI_BAKED_KEYS="$T/baked_keys" ODI_FAKE_ROOT="$R" ODI_GUARD_TICK_MS=100
fails=0 n=0

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "FAIL: $*" >&2; }
run() {
	want=$1; shift
	# each init here follows a boot that was healthy, unless a test counts
	# boots (safe mode): KEEP_BOOTS=1
	[ "$1" != init ] || [ -n "${KEEP_BOOTS:-}" ] || rm -f "$ODI_CONFIG_DIR/odi.boots"
	# bounded: a guard holding a lock must fail the test, not hang it
	timeout 30 "$ODI" "$@" >"$T/out" 2>&1 </dev/null
	rc=$?
	if [ "$rc" = "$want" ]; then ok; else bad "odi $* -> rc $rc, want $want"; cat "$T/out" >&2; fi
}
has() { if grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
lacks() { if grep -q -- "$1" "$2"; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
absent() { if [ -e "$1" ]; then bad "should not exist: $1"; else ok; fi; }
# wait_state <state>: the guard reaches it within 5 s ("rebooting": and
# has called reboot, which comes after it saves the state)
wait_state() {
	i=0
	while [ $i -lt 50 ]; do
		if grep -q "^state=$1\$" "$T/run/trial-guard" 2>/dev/null &&
			{ [ "$1" != rebooting ] || grep -q '^reboot' "$T/log"; }; then
			ok
			return
		fi
		sleep 0.1
		i=$((i + 1))
	done
	bad "guard state never became $1"
	cat "$T/run/trial-guard" >&2
}
# a fresh boot: RAM gone, empty log
boot() {
	[ -f "$T/run/trial-guard" ] && sed -i 's/^state=armed$/state=committed/' "$T/run/trial-guard"
	sleep 0.3
	rm -rf "${T:?}/run"
	: >"$T/log"
	mkdir -p "$T/run"
}
# odi daemon "running": a live pid in the pid file
daemon_up() { echo "$SLEEPER" >"$T/run/daemon.pid"; }

mkdir -p "$R/proc/net" "$R/etc" "$T/cfg"
cat >"$R/proc/mtd" <<'EOF'
dev:    size   erasesize  name
mtd1: 00000400 00001000 "env"
mtd3: 00100000 00001000 "config"
mtd4: 00004000 00001000 "k0"
mtd5: 00010000 00001000 "r0"
mtd6: 00004000 00001000 "k1"
mtd7: 00010000 00001000 "r1"
EOF
printf 'mib\n' >"$R/etc/omci_mib.cfg"
printf 'opt\n' >"$R/etc/omci_custom_opt.conf"
cat >"$R/proc/net/tcp" <<'EOF'
  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode
   0: 00000000:0016 00000000:0000 0A 00000000:00000000 00:00000000 00000000     0        0 1234
EOF
printf '[identity]\ngpon_sn = "ABCD12345678"\n' >"$T/cfg/odi.toml"
: >"$T/cfg/dropbear_ed25519_host_key"
sleep 600 &
SLEEPER=$!

# -- the committed bank: no guard
echo "console=ttyS0 root=31:5" >"$R/proc/cmdline"
boot
run 0 init
lacks 'trial' "$T/out"
absent "$T/run/trial-guard"
run 0 system firmware status
has '^trial       no (bank 0 is committed)$' "$T/out"

# -- a trial boot (bank 1 running, sw_commit 0) that comes up healthy
echo "console=ttyS0 root=31:7" >"$R/proc/cmdline"
boot
daemon_up
FAKE_OMCI=1 run 0 init
has 'trial boot of bank 1: rebooting to the committed bank unless healthy in time' "$T/out"
# armed before anything else, and before the watchdog flag
first=$(grep -n 'odi init: ' "$T/out" | head -n 1)
case $first in *'trial guard'*) ok ;; *) bad "guard not the first step: $first" ;; esac
if [ "$(grep -n 'trial guard' "$T/out" | cut -d: -f1)" -lt \
	"$(grep -n 'odi init: watchdog' "$T/out" | cut -d: -f1)" ]; then ok; else bad "watchdog before guard"; fi
has '^timeout=180$' "$T/run/trial-guard"
has '^0$' "$T/run/init-done"
wait_state healthy
lacks '^reboot' "$T/log"
run 0 system firmware status
has '^trial       yes: bank 1 runs once; a reboot returns to bank 0$' "$T/out"
has '^guard       stood down: the boot was healthy$' "$T/out"
has 'odi system firmware install --commit' "$T/out"

# -- odi init fails (config partition does not mount): reboot at once
boot
daemon_up
FAKE_OMCI=1 FAKE_MOUNT_FAIL=1 run 1 init
wait_state rebooting
has '^why=odi init exited with status 1$' "$T/run/trial-guard"
has '^reboot' "$T/log"
run 0 system firmware status
has '^guard       rebooting: odi init exited with status 1$' "$T/out"

# -- odi init dies half-way (it never writes its status)
boot
daemon_up
FAKE_OMCI=1 FAKE_CRASH=1 run 139 init
absent "$T/run/init-done"
wait_state rebooting
has '^why=odi init died before finishing$' "$T/run/trial-guard"
has '^reboot' "$T/log"

# -- not healthy in time (no odi daemon): rebooted at the deadline, not before
boot
FAKE_OMCI=1 run 0 init
sleep 0.5
has '^state=armed$' "$T/run/trial-guard"
lacks '^reboot' "$T/log"
run 0 system firmware status
has '^guard       armed: reboots in 1[0-9][0-9] s unless healthy (timeout 180 s)$' "$T/out"
has '^  health    init ok, ssh ok, daemon missing, omci_app ok, host link ok$' "$T/out"
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
wait_state rebooting
has '^why=not healthy after 180 s: odi daemon not running$' "$T/run/trial-guard"
has '^reboot' "$T/log"

# -- the host link (port 0 up and the SerDes status 0x111, as the
# daemon's SerDes search reads it) never comes up: rebooted at the
# deadline, saying what the read saw
boot
daemon_up
FAKE_HOST_DOWN=1 FAKE_OMCI=1 run 0 init
sleep 0.5
has '^state=armed$' "$T/run/trial-guard"
FAKE_HOST_DOWN=1 run 0 system firmware status
has '^  health    init ok, ssh ok, daemon ok, omci_app ok, host link down (port down)$' "$T/out"
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
wait_state rebooting
has '^why=not healthy after 180 s: no host link (port down)$' "$T/run/trial-guard"
has '^reboot' "$T/log"
# the port says up but the SerDes does not; the port can't be read
boot
daemon_up
FAKE_SDS_SEQ=d FAKE_OMCI=1 run 0 init
sleep 0.5
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
wait_state rebooting
has '^why=not healthy after 180 s: no host link (port up, SerDes status 0x00000000)$' "$T/run/trial-guard"
boot
daemon_up
FAKE_LINK_FAIL=1 FAKE_OMCI=1 run 0 init
sleep 0.5
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
wait_state rebooting
has '^why=not healthy after 180 s: no host link (port unreadable)$' "$T/run/trial-guard"

# -- the host link comes up late, but in the window: armed while it is
# down (the guard reads every 100 ms here), healthy once it is up
boot
daemon_up
FAKE_PORT_SEQ=dddddddddddddddu FAKE_OMCI=1 run 0 init
sleep 0.5
has '^state=armed$' "$T/run/trial-guard"
lacks '^reboot' "$T/log"
wait_state healthy
lacks '^reboot' "$T/log"

# -- omci_app required by default; system.trial_omci = false drops it
boot
daemon_up
FAKE_OMCI=0 run 0 init
sleep 0.5
has '^state=armed$' "$T/run/trial-guard"
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
wait_state rebooting
has 'omci_app not running' "$T/run/trial-guard"
printf '[system]\ntrial_omci = false\ntrial_timeout = 600\n' >>"$T/cfg/odi.toml"
boot
daemon_up
FAKE_OMCI=0 run 0 init
has '^timeout=600$' "$T/run/trial-guard"
has '^omci=0$' "$T/run/trial-guard"
wait_state healthy
printf '[identity]\ngpon_sn = "ABCD12345678"\n' >"$T/cfg/odi.toml"

# -- nothing listening on ssh.port
boot
daemon_up
mv "$R/proc/net/tcp" "$T/tcp"
FAKE_OMCI=1 run 0 init
sleep 0.5
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
wait_state rebooting
has 'nothing listening on the SSH port' "$T/run/trial-guard"
mv "$T/tcp" "$R/proc/net/tcp"

# -- --commit stops an armed guard
boot
FAKE_OMCI=1 run 0 init
sleep 0.3
run 0 system firmware install --commit
has '^committed: bank 1 boots from now on$' "$T/out"
has '^trial guard stopped$' "$T/out"
has '^state=committed$' "$T/run/trial-guard"
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
sleep 0.5
has '^state=committed$' "$T/run/trial-guard"
lacks '^reboot' "$T/log"
has '^run /bin/nv.real setenv sw_commit 1$' "$T/log"

# -- sw_commit changed under the guard (the environment is re-read each check)
boot
FAKE_OMCI=1 run 0 init
sleep 0.3
mkdir -p "$R/fake"
echo 1 >"$R/fake/sw_commit"
wait_state committed
sed -i 's/^armed=.*/armed=-1000/' "$T/run/trial-guard"
sleep 0.5
lacks '^reboot' "$T/log"
rm -r "$R/fake"

# -- bank 1 committed (after the commit's reboot): no trial, no guard
boot
FAKE_COMMIT=1 FAKE_OMCI=1 run 0 init
lacks 'trial' "$T/out"
absent "$T/run/trial-guard"
FAKE_COMMIT=1 run 0 system firmware status
has '^trial       no (bank 1 is committed)$' "$T/out"

# -- the environment can't be read: said so, no guard
boot
mv "$R/proc/mtd" "$T/mtd"
FAKE_OMCI=1 run 1 init
has 'cannot tell whether this is a trial boot' "$T/out"
mv "$T/mtd" "$R/proc/mtd"

echo "guard: $n checks, $fails failed"
[ "$fails" = 0 ]
