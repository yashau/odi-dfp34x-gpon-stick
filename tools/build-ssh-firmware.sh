#!/bin/sh
# Rebuild a dumped DFP-34X-2IY3 rootfs with key-only SSH (static dropbear),
# the rc40 boot hook and rc41 (starts dropbear).
#
#   tools/build-ssh-firmware.sh <rootfs-dump.bin> <authorized_keys> <output.bin>
#
# Needs Docker. The first run builds a MIPS-I musl cross toolchain (about
# 15-25 minutes); it is kept in the Docker volume "dfp34x-build" and reused.
# Prints the expected padded MD5 for tools/flash-inactive-bank.sh.
set -eu

[ $# -eq 3 ] || { echo "usage: $0 <rootfs-dump.bin> <authorized_keys> <output.bin>" >&2; exit 1; }

absdir() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }

REPO=$(absdir "$(dirname "$0")/..")
IN_DIR=$(absdir "$(dirname "$1")"); IN_FILE=$(basename "$1")
KEY_DIR=$(absdir "$(dirname "$2")"); KEY_FILE=$(basename "$2")
OUT_DIR=$(absdir "$(dirname "$3")"); OUT_FILE=$(basename "$3")

export MSYS_NO_PATHCONV=1

docker run --rm \
	-v dfp34x-build:/w \
	-v "$REPO:/repo:ro" -v "$IN_DIR:/in:ro" -v "$KEY_DIR:/key:ro" -v "$OUT_DIR:/out" \
	-e IN_FILE="$IN_FILE" -e KEY_FILE="$KEY_FILE" -e OUT_FILE="$OUT_FILE" \
	debian:bookworm sh -euc '
		apt-get update -qq >/dev/null
		apt-get install -y -qq build-essential curl wget git xz-utils bzip2 file rsync \
			texinfo squashfs-tools python3-minimal >/dev/null 2>&1
		tr -d "\r" < /repo/tools/dropbear/build-toolchain.sh > /tmp/tc.sh
		tr -d "\r" < /repo/tools/dropbear/build-musl.sh > /tmp/musl.sh
		tr -d "\r" < /repo/tools/dropbear/build-dropbear.sh > /tmp/db.sh
		tr -d "\r" < /repo/tools/dropbear/build-rootfs.sh > /tmp/rootfs.sh
		sh /tmp/tc.sh
		sh /tmp/musl.sh
		sh /tmp/db.sh
		sh /tmp/rootfs.sh "/in/$IN_FILE" "/key/$KEY_FILE" "/out/$OUT_FILE"
	'
