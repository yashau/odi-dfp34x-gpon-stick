#!/bin/sh
# CLI tests: odi built with the fake backend (odi-host), on temp dirs.
# usage: sh tests/cli.sh ./odi-host
set -u

ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
T=$(mktemp -d "${TMPDIR:-.}/odi-cli.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT
export ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_LOG="$T/log" ODI_NO_TIMER=1
export ODI_BAKED_KEYS="$T/baked_keys"
mkdir -p "$T/cfg"
fails=0 n=0

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "FAIL: $*" >&2; }
# run <expected rc> <args...>: output in $T/out
run() {
	want=$1; shift
	"$ODI" "$@" >"$T/out" 2>&1 </dev/null
	rc=$?
	if [ "$rc" = "$want" ]; then ok; else bad "odi $* -> rc $rc, want $want"; cat "$T/out" >&2; fi
}
# has/lacks on a file that is not there fail: a missing file proves nothing
has() { if [ ! -e "$2" ]; then bad "no file $2 (has $1)"; elif grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
lacks() { if [ ! -e "$2" ]; then bad "no file $2 (lacks $1)"; elif grep -q -- "$1" "$2"; then bad "$2 has: $1"; cat "$2" >&2; else ok; fi; }
exists() { if [ -e "$1" ]; then ok; else bad "missing $1"; fi; }
absent() { if [ -e "$1" ]; then bad "should not exist: $1"; else ok; fi; }
# What odi init leaves for this boot: the reboot-class keys it booted
# with (odi.toml's, or the defaults when there is none), in booted.toml.
booted() { mkdir -p "$T/run"; if [ -f "$T/cfg/odi.toml" ]; then cp "$T/cfg/odi.toml" "$T/run/booted.toml"; else : >"$T/run/booted.toml"; fi; }
booted

# -- the usage text: every command, from main.c's command table
run 2
has '^  odi config keys \[--markdown\] ' "$T/out"
has '^  odi daemon \[--foreground\] \[--passes <n>\] ' "$T/out"
has '^  odi --version ' "$T/out"
has '^  odi flash get|set|all ' "$T/out"
has '^  odi clock save ' "$T/out"
run 2 no-such-command
has '^usage:$' "$T/out"

# -- config keys --markdown (docs/odi-reference.md): every key and command
run 0 config keys --markdown
cp "$T/out" "$T/ref.md"
"$ODI" config keys 2>&1 | awk '/^[^ ]/ { print $1 }' > "$T/keys"
while read -r k; do has "^| \`$k\` | " "$T/ref.md"; done < "$T/keys"
has '^odi version  ' "$T/ref.md"
has '^odi flash get|set|all ' "$T/ref.md"
has '^odi system firmware install --manifest ' "$T/ref.md"
# shellcheck disable=SC2016 # literal backticks: markdown code spans
has '| `ssh.port` | integer | 1 to 65535 | `22` | reboot + confirm | dropbear port |' "$T/ref.md"
# shellcheck disable=SC2016 # literal backticks
has '| `omci.sw_version` | list | 2 items of up to 14 bytes | ' "$T/ref.md"
has '(secret) |$' "$T/ref.md"
# the monitoring tables link docs/monitoring.md, right under their heading
for t in snmp:snmp metrics:prometheus-metrics log:syslog ntp:time; do
	if awk -v t="### [${t%%:*}]" -v a="(monitoring.md#${t#*:})." \
		'$0 == t { getline; getline; found = index($0, a) > 0 } END { exit !found }' "$T/ref.md"; then
		ok
	else
		bad "odi-reference: [${t%%:*}] does not link monitoring.md#${t#*:}"
	fi
done
run 2 config keys --html

# -- set / diff / apply: omci keys take effect at the next boot
run 0 set identity.gpon_sn ABCD12345678
has 'pending; reboot' "$T/out"
run 1 set identity.gpon_sn bad
run 1 set no.such.key 1
has 'unknown key' "$T/out"
# a value is taken literally, a leading - too; -- may come first
run 0 set snmp.rx_power_low -15
has 'snmp.rx_power_low = "-15"' "$T/out"
run 0 set snmp.rx_power_low -- -16
has 'snmp.rx_power_low = "-16"' "$T/out"
run 0 set -- snmp.rx_power_low -17
has 'snmp.rx_power_low = "-17"' "$T/out"
run 0 set snmp.trap_receivers -- 192.0.2.1 192.0.2.2
has 'snmp.trap_receivers = \["192.0.2.1", "192.0.2.2"\]' "$T/out"
run 0 unset -- snmp.rx_power_low
run 0 unset snmp.trap_receivers
run 0 config diff
has 'identity.gpon_sn *"" -> "ABCD12345678"' "$T/out"
: >"$T/log"
run 0 config apply
has 'takes effect at the next boot' "$T/out"
has 'startup config written; reboot to use it' "$T/out"
lacks 'omci_restart' "$T/log"
absent "$T/run/pending.toml"
has 'gpon_sn = "ABCD12345678"' "$T/run/applied.toml"
run 0 show status
has '^reboot      needed for: identity.gpon_sn $' "$T/out"
run 0 config apply
has 'nothing to apply' "$T/out"

# -- save writes the startup config once (that apply wrote it)
has 'gpon_sn = "ABCD12345678"' "$T/cfg/odi.toml"
run 0 config save
has 'already up to date' "$T/out"

# -- a reboot-class apply writes only its own keys to odi.toml: a live
# change applied but not saved stays unsaved
run 0 set pon.cdr_reset false
run 0 config apply
run 0 set omci.fake_ok 0
run 0 config apply
has 'fake_ok = 0' "$T/cfg/odi.toml"
lacks 'cdr_reset' "$T/cfg/odi.toml"
has 'cdr_reset = false' "$T/run/applied.toml"
run 0 config diff startup
has 'pon.cdr_reset *true -> false  \[live\]' "$T/out"
has '^reboot      needed for: identity.gpon_sn omci.fake_ok $' "$T/out"
# a reboot key put back to what runs leaves the reboot list
run 0 unset omci.fake_ok
run 0 config apply
lacks 'fake_ok' "$T/cfg/odi.toml"
run 0 show status
has '^reboot      needed for: identity.gpon_sn $' "$T/out"
run 0 unset pon.cdr_reset
run 0 config apply
run 0 config save
has 'already up to date' "$T/out"

# -- live keys: storm control and max frame, no confirm needed
: >"$T/log"
run 0 set switch.storm_control.broadcast 500
run 0 set switch.max_frame 2000
run 0 config apply
has 'storm control set (2 meters)' "$T/out"
has 'max frame 2000' "$T/out"
has 'set 12729 len 64' "$T/log"
has 'set 12127 len 656' "$T/log"
lacks 'omci_restart' "$T/log"
run 0 config save
has 'saved to' "$T/out"
has 'broadcast = 500' "$T/cfg/odi.toml"

# -- a plain apply with a failing step: the steps that worked are rolled
# back, as under --confirm; applied.toml and the hardware stay as they were
# and the pending config is kept (storm control fails: the switch refuses
# the new rate's meter; max frame, after it, worked)
cp "$T/run/applied.toml" "$T/applied.before"
run 0 set switch.storm_control.broadcast 600
run 0 set switch.storm_control.multicast 700
run 0 set switch.max_frame 1600
: >"$T/log"
FAKE_METER_FAIL=600 run 1 config apply
has 'rtk_rate_shareMeter_set' "$T/out"
has 'max frame 1600: the PON profile and the one lan, port 1 and cpu share' "$T/out"
has '1 step failed; rolling back' "$T/out"
has '^rolling back 3 keys$' "$T/out"
has 'max frame 2000: the PON profile and the one lan, port 1 and cpu share' "$T/out"
has 'storm control set (2 meters)' "$T/out"
lacks 'failed too' "$T/out"
has 'the pending config is kept' "$T/out"
if cmp -s "$T/run/applied.toml" "$T/applied.before"; then ok; else bad "applied.toml changed"; fi
exists "$T/run/pending.toml"
run 0 unset switch.storm_control.multicast
run 0 set switch.storm_control.broadcast 500
run 0 set switch.max_frame 2000
run 0 config apply
has 'no changes' "$T/out"

# -- MAC table: the learning limit is RG's (the 12-byte
# softwareSourceAddrLearningLimit_set: limit, drop, port 0) and needs
# --confirm; odi leaves the switch's own learning, ageing and flush to RG
: >"$T/log"
run 0 set switch.learning_limit 64
run 1 config apply
has 'switch.learning_limit' "$T/out"
: >"$T/log"
run 0 config apply --confirm 5m
has 'learning limit 64 on lan, then drop' "$T/out"
has 'set 13239 len 12' "$T/log"
lacks 'set 1082[0-9] len 516' "$T/log"
run 0 config confirm
run 0 unset switch.learning_limit
: >"$T/log"
run 0 config apply --confirm 5m
has 'learning limit off on lan' "$T/out"
has 'set 13239 len 12' "$T/log"
lacks 'set 1082[0-9] len 516' "$T/log"
run 0 config confirm
for k in switch.aging switch.learning_limit_action switch.flush_on_link_down; do
	run 1 set "$k" 1
done

# -- host port force: live, needs --confirm; back to auto turns the force off
run 0 show status
has 'host port   not forced  \[unverified\]' "$T/out"
run 0 set host.speed 100
run 1 config apply
has 'apply them with --confirm' "$T/out"
: >"$T/log"
run 0 config apply --confirm 5m
has 'host port forced: 100 Mb/s full duplex' "$T/out"
has 'set 11445 len 260' "$T/log"
has 'set 11446 len 260' "$T/log"
run 0 config confirm
FAKE_FORCED=1 run 0 show status
has 'host port   forced 1000 Mb/s full duplex, pause tx on rx on, link down  \[unverified\]' "$T/out"
run 0 unset host.speed
: >"$T/log"
run 0 config apply --confirm 5m
has 'host port not forced (auto)' "$T/out"
has 'set 11446 len 260' "$T/log"
lacks 'set 11445' "$T/log"
run 0 config confirm

# -- management needs --confirm; confirm keeps it
run 0 set management.address 10.0.2.1/24
run 1 config apply
has 'apply them with --confirm' "$T/out"
has 'management.address' "$T/out"
run 1 config apply --confirm 5
has 'between 30s and 24h' "$T/out"
: >"$T/log"
run 0 config apply --confirm 5m
has 'mgmt 10.0.2.1/24 vlan 0 old 0' "$T/log"
has 'state=armed' "$T/run/confirm"
absent "$T/cfg/odi.confirm"
run 0 show status
has 'confirm     armed' "$T/out"
run 0 set management.vlan 5
run 1 config apply --confirm 5m
has 'waiting for confirmation' "$T/out"
run 1 config save
has 'confirm it first' "$T/out"
run 0 config confirm
absent "$T/run/confirm"
absent "$T/run/rollback.toml"
run 1 config confirm
run 0 unset management.vlan
# a VLAN RG keeps for itself is refused before anything is applied
run 0 set management.vlan 4001
: >"$T/log"
run 1 config apply --confirm 5m
has "management.vlan 4001 is RG's CPU VLAN: RG refuses a LAN interface there" "$T/out"
lacks 'mgmt ' "$T/log"
run 0 unset management.vlan

# -- rollback restores the previous applied config through the backends
run 0 set management.address 10.0.3.1/24
run 0 set switch.storm_control.broadcast 700
run 0 config apply --confirm 2m
: >"$T/log"
run 0 config rollback
has 'rolling back 2 keys' "$T/out"
has 'mgmt 10.0.2.1/24' "$T/log"
has 'set 12729 len 64' "$T/log"
has 'address = "10.0.2.1/24"' "$T/run/applied.toml"
has 'broadcast = 500' "$T/run/applied.toml"
absent "$T/run/confirm"
run 1 config rollback

# -- a failing backend under --confirm rolls back at once
FAKE_MGMT_FAIL=1 "$ODI" set management.address 10.0.4.1/24 >/dev/null
FAKE_MGMT_FAIL=1 run 1 config apply --confirm 5m
has 'rolling back' "$T/out"
has 'address = "10.0.2.1/24"' "$T/run/applied.toml"
absent "$T/run/confirm"
run 0 unset management.address
run 0 config apply --confirm 1m
run 0 config confirm

# -- a step failing after others worked: the rollback undoes those too
run 0 set management.address 10.0.4.1/24
run 0 unset identity.gpon_sn
: >"$T/log"
run 1 config apply --confirm 5m
has 'omci_app: identity.gpon_sn is not set' "$T/out"
has 'rolling back 2 keys' "$T/out"
has 'mgmt 10.0.4.1/24' "$T/log"
has 'mgmt 192.168.1.1/24' "$T/log"
lacks 'omci_restart' "$T/log"
has 'gpon_sn = "ABCD12345678"' "$T/run/applied.toml"
absent "$T/run/confirm"
run 0 unset management.address
run 0 set identity.gpon_sn ABCD12345678
run 0 config apply
has 'no changes' "$T/out"

# -- a next-boot change under --confirm: a rollback takes it off the
# reboot list and leaves what waited before
run 0 set vlan.mode pvid
run 0 set vlan.vid 66
run 0 config apply --confirm 5m
run 0 show status
has '^reboot      needed for: identity.gpon_sn vlan.mode vlan.vid $' "$T/out"
has 'mode = "pvid"' "$T/cfg/odi.toml"
run 0 config rollback
has 'startup config restored' "$T/out"
lacks 'mode = "pvid"' "$T/cfg/odi.toml"
run 0 show status
has '^reboot      needed for: identity.gpon_sn $' "$T/out"

# -- extra addresses: aliases br0:0..3, only under --confirm, rolled back
run 1 set management.extra_addresses 10.0.9.0/24
run 1 set management.extra_addresses 10.0.9.2/24 10.0.9.3/24 10.0.9.4/24 10.0.9.5/24 10.0.9.6/24
run 0 set management.extra_addresses 10.0.9.2/24 172.16.0.2/16
run 1 config apply
has 'management.extra_addresses' "$T/out"
: >"$T/log"
run 0 config apply --confirm 5m
has 'alias br0:0 10.0.9.2/24' "$T/log"
has 'alias br0:1 172.16.0.2/16' "$T/log"
has 'extra address 172.16.0.2/16 on br0:1' "$T/out"
run 0 config confirm
run 0 set management.extra_addresses 10.0.9.3/24
: >"$T/log"
run 0 config apply --confirm 5m
order=$(grep '^alias' "$T/log" | tr '\n' ,)
if [ "$order" = "alias br0:0 del,alias br0:1 del,alias br0:0 10.0.9.3/24," ]; then ok; else bad "extra addresses: $order"; fi
: >"$T/log"
run 0 config rollback
has 'alias br0:1 172.16.0.2/16' "$T/log"
FAKE_ALIAS_FAIL=1 "$ODI" set management.extra_addresses 10.0.9.7/24 >/dev/null
FAKE_ALIAS_FAIL=1 run 1 config apply --confirm 5m
has 'rolling back' "$T/out"
has '"10.0.9.2/24", "172.16.0.2/16"' "$T/run/applied.toml"
run 0 unset management.extra_addresses
run 0 config apply --confirm 1m
run 0 config confirm
lacks 'extra_addresses' "$T/run/applied.toml"

# -- MAC: both keys together, only under --confirm
cp "$T/cfg/odi.toml" "$T/startup.before"
run 0 set identity.mac 02:11:22:33:44:55
run 1 config apply --confirm 5m
has 'change together' "$T/out"
run 0 set identity.mac_key 0123456789abcdef
run 1 config apply
has 'apply them with --confirm' "$T/out"
has 'identity.mac$' "$T/out"
has 'identity.mac_key' "$T/out"
run 0 config apply --confirm 5m
has 'startup config written; reboot' "$T/out"
has 'mac = "02:11:22:33:44:55"' "$T/cfg/odi.toml"
has 'mac=1' "$T/cfg/odi.confirm"
exists "$T/cfg/odi.toml.prev"
run 0 show status
has 'reboot      needed for: identity.gpon_sn identity.mac identity.mac_key ' "$T/out"

# reboot: RAM is gone, the flash marker turns into a trial
rm -rf "${T:?}/run"
run 0 config boot
has 'trial boot' "$T/out"
has 'state=trial' "$T/cfg/odi.confirm"
# omci_app up: no action; then it stops (mac_check fail): rollback on the 3rd check
FAKE_OMCI=1 run 0 config tick
FAKE_OMCI=0 run 0 config tick
FAKE_OMCI=0 run 0 config tick
lacks 'rolling back' "$T/out"
: >"$T/log"
FAKE_OMCI=0 run 0 config tick
has 'mac_check fail' "$T/out"
has 'startup config restored' "$T/out"
has '^reboot' "$T/log"
if cmp -s "$T/cfg/odi.toml" "$T/startup.before"; then ok; else bad "startup not restored"; fi
absent "$T/cfg/odi.confirm"
absent "$T/cfg/odi.toml.prev"

# MAC change confirmed in the trial boot stays
rm -rf "${T:?}/run"
run 0 set identity.mac 02:11:22:33:44:55
run 0 set identity.mac_key 0123456789abcdef
run 0 config apply --confirm 5m
rm -rf "${T:?}/run"
run 0 config boot
run 0 config confirm
absent "$T/cfg/odi.confirm"
has 'mac = "02:11:22:33:44:55"' "$T/cfg/odi.toml"
# leaving host.sds_mode = auto (the default) can cut off the host link:
# only with --confirm <time>, so the old mode comes back unless confirmed
run 0 set host.sds_mode sgmii-mac
run 1 config apply
has 'apply them with --confirm' "$T/out"
has '^  host.sds_mode$' "$T/out"
# a trial nobody confirmed, power-cycled: old startup at the next boot
run 0 set host.sds_mode 1000base-x
run 0 config apply --confirm 5m
cp "$T/cfg/odi.toml.prev" "$T/prev"
rm -rf "${T:?}/run"; run 0 config boot
rm -rf "${T:?}/run"; run 0 config boot
has 'startup config restored' "$T/out"
if cmp -s "$T/cfg/odi.toml" "$T/prev"; then ok; else bad "startup not restored after 2nd boot"; fi
# the boot goes on with the restored file (no reboot); a restore that
# fails is exit 1 (odi.toml.prev a directory)
run 0 set host.sds_mode 1000base-x
run 0 config apply --confirm 5m
rm -rf "${T:?}/run"; run 0 config boot
rm "$T/cfg/odi.toml.prev" && mkdir "$T/cfg/odi.toml.prev"
: >"$T/log"
rm -rf "${T:?}/run"; run 1 config boot
has '^odi: restoring .*odi.toml: ' "$T/out"
lacks '^reboot' "$T/log"
rmdir "$T/cfg/odi.toml.prev"
cp "$T/prev" "$T/cfg/odi.toml"

# -- unknown keys survive
printf '\n[future]\nknob = "x"\n' >>"$T/cfg/odi.toml"
rm -rf "${T:?}/run"
run 0 set pon.cdr_reset false
run 0 config apply
run 0 config save
has '^knob = "x"' "$T/cfg/odi.toml"
run 0 config show
has '# future.knob = "x"' "$T/out"
printf 'bad = 1.5\n' >"$T/run/pending.toml"
run 1 config diff
has 'pending.toml:1: floats are not supported' "$T/out"
rm "$T/run/pending.toml"

# -- secrets are masked unless asked for
run 0 set identity.ploam_password s3cret
run 0 config show
has 'ploam_password = (set, hidden)' "$T/out"
run 0 config show --reveal
has 'ploam_password = "s3cret"' "$T/out"
run 0 config apply
run 0 show omci
has ' -p \*\*\* ' "$T/out"
lacks 's3cret' "$T/out"

# -- ssh keys: baked ones first, then the config's
printf '# baked\n\nssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIBakedBakedBakedBaked baked\n' >"$T/baked_keys"
run 0 set ssh.authorized_keys 'ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIConfigConfigConfig cfg'
run 0 config apply --confirm 1m
# the count has the baked keys too (a comment or blank line is no key)
has '2 authorized keys written (1 baked, 1 from ssh.authorized_keys)' "$T/out"
run 0 config confirm
has 'baked$' "$T/run/authorized_keys"
has 'cfg$' "$T/run/authorized_keys"

# -- show and probe are read-only
: >"$T/log"
run 0 show
run 0 show pon
run 0 show optics
has 'rx power      -20.00 dBm' "$T/out"
has '^optics-part   DFP-34X-2C2 ' "$T/out"
has '^part          (/proc/lan_sds/eeprom ' "$T/out"
# vendor and part: the host's A0 page (/proc/lan_sds/eeprom), as a hex
# dump or raw; the optics' own (the driver's transceiver) apart
mkdir -p "$T/root/proc/lan_sds"
a0() { # <format: hex|raw>
	python3 -I -c '
import sys
a = bytearray(96)
a[0] = 3
a[20:36] = b"ODI".ljust(16)
a[40:56] = b"DFP-34X-2IY3".ljust(16)
if sys.argv[1] == "raw":
    sys.stdout.buffer.write(bytes(a))
else:
    for o in range(0, 96, 16):
        print("%04x: %s" % (o, " ".join("%02x" % b for b in a[o:o + 16])))
' "$1" >"$T/root/proc/lan_sds/eeprom"
}
export ODI_FAKE_ROOT="$T/root"
for f in hex raw; do
	a0 $f
	run 0 show optics
	has '^vendor        ODI$' "$T/out"
	has '^part          DFP-34X-2IY3$' "$T/out"
	has '^optics-vendor VENDOR NAME ' "$T/out"
	has '^optics-part   DFP-34X-2C2 ' "$T/out"
done
printf 'garbage\n' >"$T/root/proc/lan_sds/eeprom"
run 0 show optics
has '^part          (/proc/lan_sds/eeprom: format not recognised)$' "$T/out"
unset ODI_FAKE_ROOT
run 0 show identity
run 0 show status
has "mac table   RG learning limit on lan none  \[unverified\]$" "$T/out"
FAKE_L2_LIMIT=64 "$ODI" show status >"$T/out" 2>&1
has 'RG learning limit on lan 64, then drop' "$T/out"
run 0 show counters lan
# only counters the chip has (stock librtk's RTL9602C table)
lacks 'RT_ERR' "$T/out"
has '^etherStatsCRCAlignErrors ' "$T/out"
has '^etherStatsRxOversizePkts ' "$T/out"
run 0 show counters --all
lacks 'RT_ERR' "$T/out"
lacks '^dot3StatsFcsErrors' "$T/out"
run 0 probe
has 'value state=5' "$T/out"
has 'pvid=1' "$T/out"
has 'shared meters=16 (@0xb4) learning max=2048 (@0x160)' "$T/out"
has 'value aging=3000 (@0x38, 0.1 s)' "$T/out"
has 'rtk_l2_portLimitLearningCnt_get(port 0)  get opt 10828 len 516: ok' "$T/out"
has 'diag l2-table get link-down-flush state' "$T/out"
has 'rtk_rg_softwareSourceAddrLearningLimit_get(port 0)  get opt 13275 len 12: ok' "$T/out"
has 'value limit=-1 (@0x0, -1 none) action=2 (@0x4, 2 drop)' "$T/out"
has 'single layout (crc), crc little-endian' "$T/out"
has 'rtk_rg_initParam_get()  get opt 13218 len 156: ok' "$T/out"
has 'rtk_rg_intfInfo_find(index 0 @0x188)  get opt 13235 len 396: ok' "$T/out"
has 'rtk_rg_portBasedCVlanId_get(port 3)  get opt 13301 len 8: ok' "$T/out"
has 'rtk_rg_aclFilterAndQos_find(index 0 @0x1a0)  get opt 13251 len 424: ok' "$T/out"
has '^bridge capture ' "$T/out"
has '^vlan 66 member=9 ' "$T/out"
has '^rg-storm 1 valid=1 port=3 type=3 meter=30$' "$T/out"
# RG decoded as odi init sets it (the fake answers stock's values)
has '^    value igmp_snooping=1 mac_based_tag=1 wan_gpon_mode=1 ivl_multicast=0 (@0x0)$' "$T/out"
has '^    value fwd_vlan cpu=4001 cpu_svlan=4002 proto_block=4000 bind_internet=4005 bind_other=4012 ' "$T/out"
has '^    value index=0 as a LAN interface (@0x24..): ip_version=2 mac=00:e0:4c:86:70:01 ip=192.168.1.1 mask=255.255.255.0$' "$T/out"
has '^    value ports=0x19 untagged=0x9 vlan=4009 pri_enable=0 pri=-1 mtu=1500 ivl=0$' "$T/out"
# the walk asks for index 1 next and stops at its error
has 'rtk_rg_intfInfo_find(index 1 @0x188)  get opt 13235 len 396: RT_ERR' "$T/out"
lacks 'index 2 @0x188' "$T/out"
run 0 probe -v
lacks '^set' "$T/log"
run 0 show counters pon --clear
has 'set 11821 len 376' "$T/log"
run 2 show nonsense
run 0 config keys
has 'identity.mac' "$T/out"

# -- no odi.toml (the boot ran on the defaults): a reboot-class apply
# writes one with only its keys, and a rollback takes it away again
mv "$T/cfg/odi.toml" "$T/odi.toml.kept"
run 0 set omci.fake_ok 0
run 0 config apply --confirm 1m
has 'fake_ok = 0' "$T/cfg/odi.toml"
lacks 'gpon_sn' "$T/cfg/odi.toml"
absent "$T/cfg/odi.toml.prev"
run 0 config rollback
has 'startup config restored' "$T/out"
absent "$T/cfg/odi.toml"
mv "$T/odi.toml.kept" "$T/cfg/odi.toml"

# -- nv: bank writes refused
ln -s "$ODI" "$T/nv"
"$T/nv" setenv sw_commit 1 >"$T/out" 2>&1
if [ $? = 1 ]; then ok; else bad "nv setenv sw_commit not refused"; fi
has 'managed by odi' "$T/out"
"$T/nv" setenv sw_tryactive 1 >/dev/null 2>&1
if [ $? = 1 ]; then ok; else bad "nv setenv sw_tryactive not refused"; fi

# a path that does not fit is refused, never cut short (it would name
# another file)
long=$T/$(printf '%0130d' 0)
ODI_RUN_DIR=$long run 2 show
has 'path too long' "$T/out"

echo "cli: $n checks, $fails failed"
[ "$fails" = 0 ]
