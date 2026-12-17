#!/bin/sh
# Build the firmware's programs for the DFP-34X-2IY3 in the builder container.
#
#   fw/build.sh           builder image if missing, then BusyBox, dropbear and
#                         odi (after its host tests) into fw/out/, audit every
#                         MIPS binary, qemu smoke test, image assembler test
#                         on a synthetic rootfs (fw/build-image.sh builds the
#                         real image). ODI_DEBUG=1: the debug flavour (below).
#   fw/build.sh image     only make sure the builder image exists
#   fw/build.sh tag       print the builder image's tag (a hash of fw/build/)
#   fw/build.sh vars      print the build's version, commit and timestamp
#                         (ODI_VERSION, ODI_COMMIT, SOURCE_DATE_EPOCH;
#                         the version is fw/VERSION+g<commit>, see below)
#
# Needs Docker. The first image build compiles the cross toolchain (15-25
# minutes); the image is tagged with a hash of everything in fw/build/, so it
# is rebuilt only when that changes. Downloads are cached in fw/dl/.
set -eu

absdir() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }
FW=$(absdir "$(dirname "$0")")
export MSYS_NO_PATHCONV=1

image_tag() {
	h=$(cd "$FW/build" && find . -type f | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -c1-16)
	echo "dfp34x-builder:$h"
}

ensure_image() {
	IMAGE=$(image_tag)
	if docker image inspect "$IMAGE" > /dev/null 2>&1; then
		echo "builder image: $IMAGE (present)"
	else
		echo "builder image: building $IMAGE (the toolchain takes 15-25 minutes)"
		docker build --progress=plain -t "$IMAGE" "$FW/build"
	fi
}

# Reproducible: the version, the commit and every embedded timestamp
# (BusyBox's banner, the image and its manifest) come from the commit, not the
# clock. Values already in the environment are kept.
#
# The version is fw/VERSION (semver, bumped by hand) plus the commit:
# 0.1.0+g<12 hex digits>, with .dirty appended for uncommitted changes, or
# 0.1.0+unknown outside a git checkout. ODI_VERSION_FROM tells the tests
# which form to expect (env: given by the caller, any form).
#
# ODI_DEBUG=1 builds the debug flavour (docs/first-flash.md, "Debug
# image"): odi with its persistent boot log (make DEBUG=1), versioned
# <fw/VERSION>-debug+g<commit>, and an image with fw/image/debug over
# fw/image/root. Without it the build is the normal one, byte for byte.
BASE=$(cat "$FW/VERSION")
echo "$BASE" | grep -qxE '[0-9]+\.[0-9]+\.[0-9]+' || { echo "fw/VERSION is not x.y.z: $BASE" >&2; exit 1; }
case ${ODI_DEBUG:-} in
"") FLAVOUR= ;;
1) FLAVOUR=-debug ;;
*) echo "ODI_DEBUG is 1 or unset, not '$ODI_DEBUG'" >&2; exit 2 ;;
esac
if [ -n "${ODI_VERSION:-}" ]; then
	ODI_VERSION_FROM="env"
elif head=$(git -C "$FW" rev-parse --verify -q HEAD 2>/dev/null); then
	ODI_VERSION_FROM="git"
	ODI_VERSION=$BASE$FLAVOUR+g$(echo "$head" | cut -c1-12)
	case $(git -C "$FW" describe --always --dirty) in *-dirty) ODI_VERSION=$ODI_VERSION.dirty ;; esac
else
	ODI_VERSION_FROM="nogit"
	ODI_VERSION=$BASE$FLAVOUR+unknown
fi
ODI_COMMIT=${ODI_COMMIT:-$(git -C "$FW" rev-parse HEAD 2>/dev/null || echo 0000000000000000000000000000000000000000)}
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(git -C "$FW" log -1 --format=%ct 2>/dev/null || echo 0)}

case ${1:-all} in
tag) image_tag; exit 0 ;;
image) ensure_image; exit 0 ;;
vars)
	echo "ODI_VERSION=$ODI_VERSION"
	echo "ODI_COMMIT=$ODI_COMMIT"
	echo "SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH"
	exit 0 ;;
all) ;;
*) echo "usage: $0 [all|image|tag|vars]" >&2; exit 2 ;;
esac

ensure_image
mkdir -p "$FW/out" "$FW/dl"
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/var/tmp \
	-e ODI_VERSION="$ODI_VERSION" -e ODI_VERSION_FROM="$ODI_VERSION_FROM" -e ODI_COMMIT="$ODI_COMMIT" -e SOURCE_DATE_EPOCH="$SOURCE_DATE_EPOCH" \
	-e ODI_DEBUG="${ODI_DEBUG:-}" \
	-v "$FW:/repo/fw:ro" -v "$FW/out:/out" -v "$FW/dl:/dl" \
	"$IMAGE" sh -euc '
		S=/repo/fw/scripts
		rm -rf /out/*
		sh $S/build-busybox.sh
		sh $S/build-dropbear.sh
		sh $S/build-odi.sh
		sh /repo/fw/build/audit.sh /out/*
		sh $S/test-audit.sh
		sh $S/smoke.sh
		sh $S/test-image.sh
	'
ls -l "$FW/out"
