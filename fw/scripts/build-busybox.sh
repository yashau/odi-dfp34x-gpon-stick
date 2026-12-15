#!/bin/sh
# Static BusyBox for the stick from fw/busybox/config. Runs in the builder
# container (fw/build.sh). Output: $OUT/busybox
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

V=$(src_version busybox)
SRC=$(src_unpack busybox "$V")
LOG=$WORK/busybox.log
cd "$SRC"

# The checked-in config must be complete for this version: oldconfig may not
# add or change anything.
cp "$FW/busybox/config" .config
yes '' | make CROSS_COMPILE="$T-" oldconfig > "$LOG" 2>&1 || { tail -30 "$LOG" >&2; exit 1; }
grep -E '^(CONFIG_|# CONFIG_)' "$FW/busybox/config" > "$WORK/bb.want"
grep -E '^(CONFIG_|# CONFIG_)' .config > "$WORK/bb.got"
if ! cmp -s "$WORK/bb.want" "$WORK/bb.got"; then
	echo "busybox: fw/busybox/config is incomplete for busybox $V (oldconfig changed it):" >&2
	diff "$WORK/bb.want" "$WORK/bb.got" >&2 || true
	exit 1
fi

make -j"$(nproc)" CROSS_COMPILE="$T-" EXTRA_CFLAGS="$RLX_CFLAGS" busybox >> "$LOG" 2>&1 ||
	{ grep -iE 'error' "$LOG" | head -30 >&2; tail -10 "$LOG" >&2; exit 1; }
warn_summary "$LOG"
mkdir -p "$OUT"
"$T-strip" -o "$OUT/busybox" busybox_unstripped
echo "busybox $V: $(wc -c < "$OUT/busybox") bytes"
