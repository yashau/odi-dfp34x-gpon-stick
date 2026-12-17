#!/bin/sh
# Smoke-test the built binaries under qemu-user. qemu emulates instructions
# the stick lacks, so this only proves they start and work; fw/build/audit.sh
# is what guards the instruction set. Runs in the builder container.
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

bb() { qemu-mips "$OUT/busybox" "$@"; }
db() { qemu-mips "$OUT/dropbearmulti" "$@"; }
odi() { qemu-mips "$OUT/odi" "$@"; }
TMP=$WORK/smoke
rm -rf "$TMP" && mkdir -p "$TMP"
fails=0

check() { # <name> <expected> <command...>
	name=$1; want=$2; shift 2
	if got=$("$@" 2>&1) && [ "$got" = "$want" ]; then
		echo "smoke: $name: ok"
	else
		echo "smoke: $name: FAIL: expected '$want', got '$got'" >&2
		fails=$((fails + 1))
	fi
}

t_sort() { printf 'c\nb\na\n' | bb sort | bb head -n 1; }
t_tail() { printf 'a\nb\nc\n' | bb tail -n 1; }
t_wc() { printf 'a\nb\nc\n' | bb wc -l; }
t_od() { printf 'ab' | bb od -b | bb head -n 1 | bb tr -s ' '; }
t_touch() { bb touch "$TMP/f" && bb stat -c %s "$TMP/f"; }
t_sha() { printf 'abc' | bb sha256sum | bb cut -d' ' -f1; }
t_key() { db dropbearkey -t ed25519 -f "$TMP/k" > /dev/null 2>&1 && db dropbearkey -y -f "$TMP/k" | bb cut -d' ' -f1 | bb grep ssh-; }
t_dbver() { db dropbear -V 2>&1 | bb head -n 1; }
t_norsa() { db dropbearkey -t rsa -f "$TMP/r" 2>&1 | bb grep -c "Unknown key type 'rsa'"; }

check "busybox echo" ok bb echo ok
# shellcheck disable=SC2016 # expanded by the busybox shell, not this one
check "ash arithmetic" 42 bb sh -c 'echo $((6 * 7))'
check "sort | head" a t_sort
check "tail" c t_tail
check "wc -l" 3 t_wc
check "od" "0000000 141 142" t_od
check "touch + stat" 0 t_touch
check "sha256sum" ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad t_sha
check "dropbearkey ed25519" ssh-ed25519 t_key
check "dropbearkey: no RSA" 1 t_norsa
check "dropbear -V" "Dropbear v$(src_version dropbear)" t_dbver

# odi against a temp config dir (ODI_CONFIG_DIR, ODI_RUN_DIR instead of
# /var/config, /var/run/odi).
export ODI_CONFIG_DIR="$TMP/cfg" ODI_RUN_DIR="$TMP/run" ODI_NO_TIMER=1
mkdir -p "$ODI_CONFIG_DIR"
t_odi_help() { odi --help 2>&1 | bb head -n 1; }
t_odi_set() { odi set identity.gpon_sn ABCD12345678 > /dev/null && odi config show pending; }
t_odi_default() { odi config show --all | bb grep '^address = '; }
check "odi --version" "odi ${ODI_VERSION:-dev}" odi --version
t_odi_vformat() { v=$(odi --version) && version_format_ok "${v#odi }" && echo "${v#odi }"; }
check "odi --version format ($(cat "$FW/VERSION")+g<sha>)" "${ODI_VERSION:-dev}" t_odi_vformat
check "odi --help" "usage:" t_odi_help
check "odi set + config show" "$(printf '[identity]\ngpon_sn = "ABCD12345678"')" t_odi_set
check "odi config show --all" 'address = "192.168.1.1/24"  # default' t_odi_default
printf '%s\n' 'device = "dfp-34x-2iy3"' 'version = "v1"' \
	'commit = "0123456789abcdef0123456789abcdef01234567"' 'build_time = 1765000000' \
	"payload_sha256 = \"$(printf '%064d' 0)\"" > "$TMP/manifest"
t_odi_version() { ODI_MANIFEST="$TMP/manifest" odi version | bb grep '^built '; }
check "odi version (manifest)" "built       2025-12-06 05:46:40 UTC" t_odi_version

# Applets the firmware relies on, and ones it must not have.
list=$(bb --list)
for a in sh ash init mdev syslogd klogd logread ntpd ip ifconfig vconfig brctl route \
	flash_eraseall flashcp flash_lock flash_unlock insmod rmmod lsmod md5sum sha256sum \
	head tail sort od touch dmesg wc mount umount reboot udhcpc start-stop-daemon devmem; do
	echo "$list" | grep -qx "$a" || { echo "smoke: applet $a: missing" >&2; fails=$((fails + 1)); }
done
for a in telnetd httpd; do
	if echo "$list" | grep -qx "$a"; then
		echo "smoke: applet $a: present, must not be" >&2; fails=$((fails + 1))
	fi
done
echo "smoke: busybox has $(echo "$list" | wc -l) applets"

rm -rf "$TMP"
[ $fails -eq 0 ] || { echo "smoke: $fails failure(s)" >&2; exit 1; }
echo "smoke: all passed"
