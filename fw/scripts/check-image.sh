#!/bin/sh
# Check an assembled rootfs image. Runs in the builder container.
#
#   check-image.sh <rootfs.bin>
#
# Writes the image's tree to <rootfs.bin>.tree, then fails if:
#  - anything of the stock firmware that must not ship is in it (web UI,
#    telnet, diag, configd and the rest of the vendor settings stack);
#  - an ELF is neither one of ours (audited with fw/build/audit.sh) nor in
#    the keep list (KEEP, default fw/image/keep);
#  - a vendor ELF's interpreter or NEEDED library is missing.
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

[ $# -eq 1 ] || { echo "usage: $0 <rootfs.bin>" >&2; exit 2; }
IMG=$1
KEEP=${KEEP:-$FW/image/keep}
X=$WORK/check
OURS="bin/busybox bin/dropbearmulti bin/odi"
bad=0
problem() { echo "check-image: $*" >&2; bad=1; }

unsquashfs -lls "$IMG" | sed -n 's|^\([^ ]*\) .* squashfs-root\(/.*\)$|\1 \2|p' > "$IMG.tree"
echo "check-image: $(wc -l < "$IMG.tree") entries, tree in $IMG.tree"

# Not shipped: the web UI, telnet/login, diag, the vendor settings stack and
# router daemons (docs/custom-firmware.md, "What is dropped"). A pattern is a
# path component, with or without an extension (/libmib matches libmib.so).
for pat in /home/httpd /boa /telnetd /inetd /login /diag /configd /xmlconfig /libmib \
	/startup /systemd /mib /dnsmasq /udhcpd /dhcpd /spppd /pondetect /sfpapp /europacli; do
	hits=$(awk '{ print $2 }' "$IMG.tree" | grep -E "${pat}(\$|/|\\.)" | head -3 | tr '\n' ' ')
	[ -z "$hits" ] || problem "must not ship: $hits"
done

# Extract without device nodes (no root needed).
rm -rf "$X"
unsquashfs -n -d "$X" "$IMG" > "$WORK/check-unsquashfs.log" 2>&1 || true
[ -x "$X/bin/busybox" ] || { cat "$WORK/check-unsquashfs.log" >&2; problem "could not extract $IMG"; exit 1; }

grep -vE '^[[:space:]]*(#|$)' "$KEEP" | sed 's|^bin/nv$|bin/nv.real|' > "$WORK/keep.list"
kept() { # <path relative to the root>: is it in the keep list?
	while read -r kp; do
		# shellcheck disable=SC2254 # $kp is a pattern
		case $1 in $kp) return 0 ;; esac
	done < "$WORK/keep.list"
	return 1
}
# A library the vendor loader finds: /lib/<name>, following links in the image.
has_lib() {
	hl_p=$X/lib/$1
	hl_n=0
	while [ -L "$hl_p" ] && [ $hl_n -lt 8 ]; do
		hl_t=$(readlink "$hl_p")
		case $hl_t in /*) hl_p=$X$hl_t ;; *) hl_p=$(dirname "$hl_p")/$hl_t ;; esac
		hl_n=$((hl_n + 1))
	done
	[ -f "$hl_p" ]
}

vendor=0 ours=0
for f in $(cd "$X" && find . -type f | sed 's|^\./||' | LC_ALL=C sort); do
	[ "$(head -c 4 "$X/$f" | od -An -c | tr -d ' ')" = '177ELF' ] || continue
	case " $OURS " in
	*" $f "*)
		sh "$FW/build/audit.sh" "$X/$f" > /dev/null || problem "$f fails the audit"
		ours=$((ours + 1))
		continue ;;
	esac
	kept "$f" || { problem "$f: an ELF that is neither ours nor in the keep list"; continue; }
	vendor=$((vendor + 1))
	interp=$("$T-readelf" -lW "$X/$f" | sed -n 's/.*program interpreter: \(.*\)]$/\1/p')
	if [ -n "$interp" ] && ! has_lib "${interp#/lib/}"; then
		problem "$f: interpreter $interp missing"
	fi
	for lib in $("$T-readelf" -dW "$X/$f" | sed -n 's/.*Shared library: \[\(.*\)\]$/\1/p'); do
		has_lib "$lib" || problem "$f: NEEDED $lib missing"
	done
done
rm -rf "$X"

[ $ours -eq 3 ] || problem "expected our 3 binaries, found $ours"
[ $bad -eq 0 ] || { echo "check-image: FAIL" >&2; exit 1; }
echo "check-image: ok ($ours audited binaries, $vendor vendor ELFs from the keep list, all NEEDED present)"
