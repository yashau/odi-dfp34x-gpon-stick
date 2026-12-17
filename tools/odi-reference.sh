#!/bin/sh
# docs/odi-reference.md from odi's own usage text and key registry
# (`odi config keys --markdown`, built for the host).
#
#   sh tools/odi-reference.sh           fail if the committed file is stale (CI)
#   sh tools/odi-reference.sh --write   regenerate it
set -eu

REPO=$(cd "$(dirname "$0")/.." && pwd)
DOC=$REPO/docs/odi-reference.md
WRITE=${1:-}
[ -z "$WRITE" ] || [ "$WRITE" = --write ] || { echo "usage: $0 [--write]" >&2; exit 2; }

make -s -C "$REPO/fw/odi" odi-host
T=$(mktemp -d "${TMPDIR:-.}/odi-ref.XXXXXX")
trap 'rm -rf "$T"' EXIT
ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" "$REPO/fw/odi/odi-host" config keys --markdown > "$T/ref.md"

if [ "$WRITE" = --write ]; then
	cp "$T/ref.md" "$DOC"
	echo "odi-reference: wrote docs/odi-reference.md"
elif cmp -s "$DOC" "$T/ref.md"; then
	echo "odi-reference: docs/odi-reference.md is up to date"
else
	echo "odi-reference: docs/odi-reference.md is stale; run: sh tools/odi-reference.sh --write" >&2
	diff -u "$DOC" "$T/ref.md" | head -60 >&2 || true
	exit 1
fi
