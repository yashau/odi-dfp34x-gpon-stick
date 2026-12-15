#!/bin/sh
# Build the firmware's programs for the DFP-34X-2IY3 in the builder container.
#
#   fw/build.sh           builder image if missing, then BusyBox, dropbear and
#                         odi (after its host tests) into fw/out/, audit every
#                         MIPS binary, qemu smoke test, image assembler test
#                         on a synthetic rootfs (fw/build-image.sh builds the
#                         real image)
#   fw/build.sh image     only make sure the builder image exists
#   fw/build.sh tag       print the builder image's tag (a hash of fw/build/)
#   fw/build.sh vars      print the build's version, commit and timestamp
#                         (ODI_VERSION, ODI_COMMIT, SOURCE_DATE_EPOCH)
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
ODI_VERSION=${ODI_VERSION:-$(git -C "$FW" describe --always --dirty 2>/dev/null || echo dev)}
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
	-e ODI_VERSION="$ODI_VERSION" -e ODI_COMMIT="$ODI_COMMIT" -e SOURCE_DATE_EPOCH="$SOURCE_DATE_EPOCH" \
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
