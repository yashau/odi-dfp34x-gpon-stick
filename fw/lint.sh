#!/bin/sh
# Run fw/odi's checks (static analysis, sanitizers, Valgrind, fuzzing,
# coverage) in the lint image, which has every tool they need, pinned.
#
#   fw/lint.sh [<make target>...]  lint image if missing, then
#                                  `make -C fw/odi <targets>` in it
#                                  (default: check, everything CI runs)
#   fw/lint.sh image               only make sure the lint image exists
#   fw/lint.sh tag                 print the lint image's tag (a hash of fw/lint/)
#
# Make variables pass through as arguments: fw/lint.sh fuzz FUZZER=toml
# FUZZ_TIME=600. Needs Docker. Results land in fw/odi/build/ (git-ignored).
set -eu

absdir() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }
FW=$(absdir "$(dirname "$0")")
export MSYS_NO_PATHCONV=1

image_tag() {
	h=$(cd "$FW/lint" && find . -type f | LC_ALL=C sort | xargs sha256sum | sha256sum | cut -c1-16)
	echo "dfp34x-lint:$h"
}

ensure_image() {
	IMAGE=$(image_tag)
	if docker image inspect "$IMAGE" > /dev/null 2>&1; then
		echo "lint image: $IMAGE (present)"
	else
		echo "lint image: building $IMAGE"
		docker build --progress=plain -t "$IMAGE" "$FW/lint"
	fi
}

case ${1:-check} in
tag) image_tag; exit 0 ;;
image) ensure_image; exit 0 ;;
esac

ensure_image
[ $# -gt 0 ] || set -- check
# The sources are mounted read-write: make writes fw/odi/build/ and the
# test binaries next to them, owned by the caller.
# seccomp=unconfined: MSan re-executes itself with personality(ADDR_NO_RANDOMIZE)
# when the kernel randomises mmap with more bits than its shadow layout
# allows (Linux 6.x defaults), and Docker's default seccomp profile refuses
# that personality. The container is a throwaway build sandbox either way.
exec docker run --rm --security-opt seccomp=unconfined -u "$(id -u):$(id -g)" -e HOME=/var/tmp -e TMPDIR=/var/tmp \
	-v "$FW/odi:/src" -w /src "$IMAGE" make "$@"
