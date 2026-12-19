#!/bin/sh
# Assemble the custom firmware's rootfs (docs/custom-firmware.md): the keep
# set from the owner's stock rootfs dump, our BusyBox, dropbear and odi from
# $OUT, and fw/image/root. Runs in the builder container (fw/build-image.sh).
# ODI_DEBUG=1 assembles the debug image (docs/first-flash.md, "Debug
# image"): fw/image/debug over fw/image/root, and $OUT/odi must be the debug
# build; without it $OUT/odi must not be.
#
#   assemble-rootfs.sh <stock-rootfs-dump> <authorized_keys> <rootfs.bin>
#
# KEEP overrides the keep list (fw/image/keep), PATCHES the directory of
# byte patches (fw/image/patches: fw/scripts/patch-bin.py writes each one's
# patched copy of a kept file next to the stock one, and fails the build
# when the stock file is not the one the patch is for); MIN_FREE is the least free
# space accepted in the partition (default 64 KiB). Prints a size breakdown
# and the padded MD5 for tools/flash-inactive-bank.sh, then checks the image
# with check-image.sh.
#
# The image carries /etc/odi/manifest (device, version, commit, build time,
# the payload's sha256: fw/scripts/payload-sha256.py), and a sidecar
# <rootfs.bin>.manifest next to it repeats it with the image's size, sha256
# and padded MD5. ODI_VERSION and ODI_COMMIT (40 hex digits) come from
# fw/build-image.sh.
#
# Reproducible: the same dump, keys and fw/out give a byte-identical image.
# Every timestamp is SOURCE_DATE_EPOCH (fw/build-image.sh sets it to the
# commit time; 0 if unset), owners are root, and modes are fixed here rather
# than taken from the checkout's or the caller's umask (unsquashfs, run as a
# user, applies it to every file it extracts).
set -eu
umask 022
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

[ $# -eq 3 ] || { echo "usage: $0 <stock-rootfs-dump> <authorized_keys> <rootfs.bin>" >&2; exit 2; }
DUMP=$1; KEYS=$2; IMG=$3
KEEP=${KEEP:-$FW/image/keep}
PATCHES=${PATCHES:-$FW/image/patches}
PART=$((0x274000))            # r0/r1 partition size (2512 KiB)
MIN_FREE=${MIN_FREE:-65536}
EPOCH=${SOURCE_DATE_EPOCH:-0}
DEVICE=dfp-34x-2iy3
VERSION=${ODI_VERSION:-dev}
COMMIT=${ODI_COMMIT:-0000000000000000000000000000000000000000}
SQ="-comp lzma -b 131072 -all-root -no-xattrs -noappend -quiet -no-progress -mkfs-time $EPOCH -all-time $EPOCH"
# mksquashfs refuses SOURCE_DATE_EPOCH together with the time options.
sq() { env -u SOURCE_DATE_EPOCH mksquashfs "$@"; }
R=$WORK/rootfs
fail() { echo "assemble: $*" >&2; exit 1; }

for b in busybox dropbearmulti odi; do
	[ -f "$OUT/$b" ] || fail "$OUT/$b missing: run fw/build.sh first"
done
echo "$COMMIT" | grep -qxE '[0-9a-f]{40}' || fail "ODI_COMMIT is not 40 hex digits: $COMMIT"
echo "$VERSION" | grep -qxE '[A-Za-z0-9._+-]{1,64}' || fail "ODI_VERSION is not a plain version: $VERSION"
echo "$EPOCH" | grep -qxE '[0-9]{1,12}' || fail "SOURCE_DATE_EPOCH is not a number: $EPOCH"
# Only a debug odi has the debug-log command (its usage line is the mark).
case ${ODI_DEBUG:-} in
"") ! grep -qF 'usage: odi debug-log' "$OUT/odi" || fail "$OUT/odi is a debug build; this is a normal image" ;;
1) grep -qF 'usage: odi debug-log' "$OUT/odi" || fail "$OUT/odi is not a debug build (ODI_DEBUG=1 fw/build.sh)" ;;
*) fail "ODI_DEBUG is 1 or unset, not '$ODI_DEBUG'" ;;
esac
sh "$FW/scripts/check-keys.sh" "$KEYS" || fail "authorized_keys rejected"

# 1. The keep set, and nothing else, from the dump.
mkdir -p "$WORK"
rm -rf "$R" "$WORK/keep.list"
grep -vE '^[[:space:]]*(#|$)' "$KEEP" > "$WORK/keep.list"
unsquashfs -n -d "$R" -ef "$WORK/keep.list" "$DUMP" > "$WORK/unsquashfs.log" 2>&1 ||
	{ cat "$WORK/unsquashfs.log" >&2; fail "unsquashfs $DUMP failed"; }
missing=0
while read -r p; do
	# shellcheck disable=SC2086 # $p may be a wildcard, expanded on purpose
	set -- "$R"/$p
	[ -e "$1" ] || [ -L "$1" ] || { echo "assemble: not in the dump: $p" >&2; missing=1; }
done < "$WORK/keep.list"
[ $missing -eq 0 ] || fail "the dump lacks part of the keep set (wrong dump?)"
mv "$R/bin/nv" "$R/bin/nv.real"
# The patched copies; the stock files stay as they are. Each is proven
# before it ships: patch-bin.py checks the stock file's md5 and bytes and
# the result's md5; patch-elf.py that the result is a sound ELF file
# whose relocations and symbols are the stock ones and that no hunk
# touches a relocated word; patch-proof.sh that its code disassembles to
# the stock code plus exactly the changes in <name>.proof (printed into
# the build log); patch-emu.py (the spec's emu) that the patched code
# does what the patch is for under emulation, and the stock code not.
for p in "$PATCHES"/*.patch; do
	[ -e "$p" ] || continue
	n=$(basename "$p")
	python3 -I "$FW/scripts/patch-bin.py" "$p" "$R" || fail "patch $n not applied"
	python3 -I "$FW/scripts/patch-elf.py" "$p" "$R" || fail "patch $n: not a sound ELF file"
	sh "$FW/scripts/patch-proof.sh" "$p" "$R" || fail "patch $n: code differs from ${n%.patch}.proof"
	sed 's/^/  /' "${p%.patch}.proof"
	if grep -q '^emu ' "$p"; then
		python3 -I "$FW/scripts/patch-emu.py" "$p" "$R" || fail "patch $n: functional test failed"
	fi
done

# 2. Our programs and their links.
install -m 755 "$OUT/busybox" "$OUT/dropbearmulti" "$OUT/odi" "$R/bin/"
for a in $(qemu-mips "$OUT/busybox" --list); do
	[ -e "$R/bin/$a" ] || ln -s busybox "$R/bin/$a"
done
ln -s dropbearmulti "$R/bin/dropbear"
ln -s dropbearmulti "$R/bin/dropbearkey"
ln -s odi "$R/bin/nv"               # nv shim; the vendor nv is /bin/nv.real
ln -s odi "$R/bin/flash"            # flash shim (omci_app runs "flash get ...")

# 3. fw/image/root: inittab, rcS, /etc files, the fwu_starter refusal
# (docs/custom-firmware.md, "odi init and odi daemon": the paths it needs).
cp -R "$FW/image/root/." "$R/"
(cd "$FW/image/root" && find . -type f) | while read -r f; do chmod 644 "$R/$f"; done
chmod 755 "$R/etc/init.d/rcS" "$R/etc/scripts/fwu_starter.sh"
if [ "${ODI_DEBUG:-}" = 1 ]; then
	cp -R "$FW/image/debug/." "$R/"
	(cd "$FW/image/debug" && find . -type f) | while read -r f; do chmod 644 "$R/$f"; done
	chmod 755 "$R/etc/init.d/rcS" "$R/etc/odi/debug.sh"
fi
ln -s /bin/odi "$R/etc/scripts/flash"   # flash shim
mkdir -p "$R/etc/odi"
tr -d '\r' < "$KEYS" > "$R/etc/odi/authorized_keys"
chmod 644 "$R/etc/odi/authorized_keys"
mkdir -m 700 "$R/.ssh"
ln -s /var/run/odi/authorized_keys "$R/.ssh/authorized_keys"
ln -s /var/run/odi/resolv.conf "$R/etc/resolv.conf"   # odi daemon writes it

# 4. Mount points and the stock layout's links.
mkdir -p "$R/dev" "$R/proc" "$R/sys" "$R/var" "$R/usr"
ln -s bin "$R/sbin"
ln -s ../bin "$R/usr/bin"
ln -s ../bin "$R/usr/sbin"
ln -s /var/tmp "$R/tmp"
ln -s /var/mnt "$R/mnt"
# Stock directories carry modes like 0777 (lib/omci); the image is read-only anyway.
find "$R" -type d ! -path "$R/.ssh" -exec chmod 755 {} +

# The manifest, last: its payload hash covers everything else.
payload=$(python3 -I "$FW/scripts/payload-sha256.py" "$R")
{
	echo "# odi image manifest (fw/scripts/assemble-rootfs.sh)"
	echo "device = \"$DEVICE\""
	echo "version = \"$VERSION\""
	echo "commit = \"$COMMIT\""
	echo "build_time = $EPOCH"
	echo "payload_sha256 = \"$payload\""
} > "$R/etc/odi/manifest"
chmod 644 "$R/etc/odi/manifest"

# 5. Pack. /dev/console and /dev/null exist before rcS mounts /dev.
# shellcheck disable=SC2086 # $SQ is a list of options
sq "$R" "$IMG" $SQ -p "dev/console c 600 0 0 5 1" -p "dev/null c 666 0 0 1 3"
size=$(wc -c < "$IMG")

# Size of each part on its own, packed the same way.
part_size() { # <name> <path>...
	name=$1; shift
	rm -rf "$WORK/part" && mkdir -p "$WORK/part"
	for p in "$@"; do (cd "$R" && cp -a --parents "$p" "$WORK/part/"); done
	# shellcheck disable=SC2086
	sq "$WORK/part" "$WORK/part.sq" $SQ
	printf '  %-34s %8d\n' "$name" "$(wc -c < "$WORK/part.sq")"
}
echo "rootfs: $size bytes, partition $PART, $((PART - size)) free"
echo "size of each part packed alone (LZMA, 128 KiB blocks):"
part_size "vendor keep set (lib, OMCI, etc)" lib bin/omci_app bin/omcicli bin/nv.real \
	etc/omci_mib.cfg etc/omci_custom_opt.conf etc/version etc/buildtime
part_size "busybox" bin/busybox
part_size "dropbearmulti" bin/dropbearmulti
part_size "odi" bin/odi
part_size "fw/image/root + keys" etc/inittab etc/init.d etc/profile etc/scripts etc/odi
rm -rf "$WORK/part" "$WORK/part.sq"

[ "$size" -le "$PART" ] || fail "image too large: $size > $PART"
[ $((PART - size)) -ge "$MIN_FREE" ] || fail "only $((PART - size)) bytes free, want $MIN_FREE"
md5=$(python3 -I -c "import hashlib,sys; b=open(sys.argv[1],'rb').read(); b+=b'\xff'*(int(sys.argv[2])-len(b)); print(hashlib.md5(b).hexdigest())" \
	"$IMG" "$PART")
echo "expected padded md5: $md5"
{
	cat "$R/etc/odi/manifest"
	echo "image_size = $size"
	echo "image_sha256 = \"$(sha256sum < "$IMG" | cut -d' ' -f1)\""
	echo "partition_size = $PART"
	echo "padded_md5 = \"$md5\""
} > "$IMG.manifest"
echo "manifest: $IMG.manifest"

PATCHES=$PATCHES sh "$FW/scripts/check-image.sh" "$IMG"
