#!/bin/sh
# Small static dropbear (server + dropbearkey) for the stick, with the options
# in fw/dropbear/localoptions.h. Runs in the builder container. Output:
# $OUT/dropbearmulti
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

V=$(src_version dropbear)
SRC=$(src_unpack dropbear "$V")
LOG=$WORK/dropbear.log
cd "$SRC"

cp "$FW/dropbear/localoptions.h" localoptions.h
CC=$T-gcc AR=$T-ar RANLIB=$T-ranlib STRIP=$T-strip \
CFLAGS="-Os $RLX_CFLAGS -ffunction-sections -fdata-sections" \
LDFLAGS="-static -Wl,--gc-sections" \
./configure --host="$T" --disable-zlib --disable-lastlog --disable-utmp \
	--disable-utmpx --disable-wtmp --disable-wtmpx --disable-pututline --disable-pututxline \
	--disable-harden --enable-static > "$LOG" 2>&1 || { tail -30 "$LOG" >&2; exit 1; }
make -j"$(nproc)" PROGRAMS="dropbear dropbearkey" MULTI=1 >> "$LOG" 2>&1 ||
	{ grep -i error "$LOG" | head -20 >&2; tail -10 "$LOG" >&2; exit 1; }
warn_summary "$LOG"
mkdir -p "$OUT"
"$T-strip" -o "$OUT/dropbearmulti" dropbearmulti
echo "dropbear $V: $(wc -c < "$OUT/dropbearmulti") bytes"
