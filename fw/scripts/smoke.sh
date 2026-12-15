#!/bin/sh
# Smoke-test the built binaries under qemu-user. qemu emulates instructions
# the stick lacks, so this only proves they start and work; fw/build/audit.sh
# is what guards the instruction set. Runs in the builder container.
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

bb() { qemu-mips "$OUT/busybox" "$@"; }
db() { qemu-mips "$OUT/dropbearmulti" "$@"; }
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
check "dropbear -V" "Dropbear v$(src_version dropbear)" t_dbver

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
