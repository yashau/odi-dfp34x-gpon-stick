#!/bin/sh
# odi, the stick's management CLI (fw/odi): host tests under ASan/UBSan (the
# normal and the debug build), the debug image's script against the debug
# build, then the static MIPS-I binary: the debug build with ODI_DEBUG=1.
# Runs in the builder container (fw/build.sh). Output: $OUT/odi
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

SRC=$WORK/odi
rm -rf "$SRC"
mkdir -p "$WORK"
cp -R "$FW/odi" "$SRC"   # fw/ is mounted read-only; make writes next to the sources

echo "odi: host tests (ASan, UBSan)"
make -s -C "$SRC" clean   # nothing built outside this container (fw/lint.sh) is reused
make -s -C "$SRC" test
sh "$FW/scripts/test-debug.sh" "$SRC/build/debug/odi-host"

make -s -C "$SRC" clean
make -s -C "$SRC" odi DEBUG="${ODI_DEBUG:-}" CC="$T-gcc" \
	CFLAGS="-Os $RLX_CFLAGS -ffunction-sections -fdata-sections -DODI_VERSION=\\\"${ODI_VERSION:-dev}\\\"" \
	LDFLAGS="-static -Wl,--gc-sections"
mkdir -p "$OUT"
"$T-strip" -o "$OUT/odi" "$SRC/odi"
echo "odi ${ODI_VERSION:-dev}: $(wc -c < "$OUT/odi") bytes"
