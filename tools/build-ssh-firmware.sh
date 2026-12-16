#!/bin/sh
# Rebuild a dumped DFP-34X-2IY3 rootfs with key-only SSH (static dropbear),
# the rc40 boot hook and rc41 (starts dropbear).
#
#   tools/build-ssh-firmware.sh <rootfs-dump.bin> <authorized_keys> <output.bin>
#
# Needs Docker. Uses the firmware's builder image (fw/build.sh), which holds
# the MIPS-I musl cross toolchain; the first run builds it (about 15-25
# minutes). Prints the expected padded MD5 for tools/flash-inactive-bank.sh.
set -eu

[ $# -eq 3 ] || { echo "usage: $0 <rootfs-dump.bin> <authorized_keys> <output.bin>" >&2; exit 1; }

absdir() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }

REPO=$(absdir "$(dirname "$0")/..")
IN_DIR=$(absdir "$(dirname "$1")"); IN_FILE=$(basename "$1")
KEY_DIR=$(absdir "$(dirname "$2")"); KEY_FILE=$(basename "$2")
OUT_DIR=$(absdir "$(dirname "$3")"); OUT_FILE=$(basename "$3")

export MSYS_NO_PATHCONV=1

# Before the build: dropbear takes ed25519 keys only.
sh "$REPO/fw/scripts/check-keys.sh" "$2"
sh "$REPO/fw/build.sh" image
IMAGE=$(sh "$REPO/fw/build.sh" tag)
mkdir -p "$REPO/fw/dl"

# Root in the container: unsquashfs must recreate the dump's device nodes.
docker run --rm \
	-v "$REPO:/repo:ro" -v "$REPO/fw/dl:/dl" \
	-v "$IN_DIR:/in:ro" -v "$KEY_DIR:/key:ro" -v "$OUT_DIR:/out" \
	-e IN_FILE="$IN_FILE" -e KEY_FILE="$KEY_FILE" -e OUT_FILE="$OUT_FILE" \
	"$IMAGE" sh -euc '
		export OUT=/var/tmp/bin
		sh /repo/fw/scripts/build-dropbear.sh
		sh /repo/fw/build/audit.sh "$OUT/dropbearmulti"
		DROPBEAR="$OUT/dropbearmulti" sh /repo/tools/dropbear/build-rootfs.sh \
			"/in/$IN_FILE" "/key/$KEY_FILE" "/out/$OUT_FILE"
	'
