#!/bin/sh
# Self-test of the toolchain and fw/build/audit.sh, in the builder container:
#  - packed.c, built with expensive optimizations, must pass the audit (the
#    toolchain never emits lwl/lwr/swl/swr) and run;
#  - planted.c, with hand-written lwl, swr and rdhwr, must fail it, naming each.
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

TMP=$WORK/test-audit
rm -rf "$TMP" && mkdir -p "$TMP"
A="$FW/build/audit.sh"

"$T-gcc" -O2 -fexpensive-optimizations -static -o "$TMP/packed" "$FW/tests/audit/packed.c"
sh "$A" "$TMP/packed"
[ "$(qemu-mips "$TMP/packed")" = 16843009 ] || { echo "test-audit: packed runs wrong" >&2; exit 1; }

"$T-gcc" -O2 -static -o "$TMP/planted" "$FW/tests/audit/planted.c"
if sh "$A" "$TMP/planted" 2> "$TMP/planted.log"; then
	echo "test-audit: planted lwl/swr/rdhwr passed the audit" >&2
	exit 1
fi
for i in lwl=1 swr=1 rdhwr=1; do
	grep -q "FAIL:.* $i" "$TMP/planted.log" ||
		{ echo "test-audit: audit did not report $i:" >&2; cat "$TMP/planted.log" >&2; exit 1; }
done
echo "test-audit: planted binary rejected ($(grep -o 'FAIL:.*' "$TMP/planted.log"))"
rm -rf "$TMP"
