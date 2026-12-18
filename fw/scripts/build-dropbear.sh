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
# LTM_CFLAGS: flags for the bundled libtommath, last on its compile lines, so
# they win. Without it configure puts "-O3 -funroll-loops -fomit-frame-pointer"
# there, overriding -Os: bigger code for an 8 MiB flash. -Wno-system-headers
# undoes the -Wsystem-headers in libtommath's makefile_include.mk, which with
# dropbear's -Wundef warned about musl's "#if _MIPSEL" and "#if __cplusplus"
# thousands of times, burying the real warnings.
#
# --disable-openpty: the stick's kernel has no UNIX98 PTYs (no /dev/ptmx, no
# devpts), only two legacy BSD ones (/dev/ptyp0-1 and /dev/ttyp0-1, made by
# mdev). With openpty() (musl opens /dev/ptmx) every pty-req fails, so there
# is no interactive shell; without it, sshpty.c scans /dev/pty[p-z...][0-9a-f].
# For a linux host configure never defines USE_DEV_PTMX, and when
# cross-compiling it doesn't look for /dev/ptc (HAVE_DEV_PTS_AND_PTC), so
# this flag is all it takes; dropbear_pty_check below holds it.
LTM_CFLAGS="-Os -Wno-system-headers" \
CC=$T-gcc AR=$T-ar RANLIB=$T-ranlib STRIP=$T-strip \
CFLAGS="-Os $RLX_CFLAGS -ffunction-sections -fdata-sections" \
LDFLAGS="-static -Wl,--gc-sections" \
./configure --host="$T" --disable-zlib --disable-lastlog --disable-utmp \
	--disable-utmpx --disable-wtmp --disable-wtmpx --disable-pututline --disable-pututxline \
	--disable-harden --disable-openpty --enable-static > "$LOG" 2>&1 || { tail -30 "$LOG" >&2; exit 1; }
make -j"$(nproc)" PROGRAMS="dropbear dropbearkey" MULTI=1 >> "$LOG" 2>&1 ||
	{ grep -i error "$LOG" | head -20 >&2; tail -10 "$LOG" >&2; exit 1; }
warn_summary "$LOG"
mkdir -p "$OUT"
"$T-strip" -o "$OUT/dropbearmulti" dropbearmulti
SIZE=$(wc -c < "$OUT/dropbearmulti")
echo "dropbear $V: $SIZE bytes"

# Guard the size: no libtommath file (bn_*.c) may be compiled with -O3 or
# -funroll-loops, and the stripped dropbearmulti must stay under a ceiling just
# above its size. Raise the ceiling on purpose, with the reason, when it must
# grow. Every libtommath file must show up, so the check cannot pass vacuously.
MAX=341000 # 340124 with dropbear 2026.95, libtommath at -Os, BSD PTYs
ltm=$(find libtommath -maxdepth 1 -name 'bn_*.c' | wc -l)
grep -E -- ' -c .* bn_[a-z0-9_]*\.c ' "$LOG" > "$WORK/dropbear-ltm.cc" || true
seen=$(wc -l < "$WORK/dropbear-ltm.cc")
bad=$(grep -cE -- ' -(O3|funroll-loops) ' "$WORK/dropbear-ltm.cc" || true)
ok=1
[ "$seen" -eq "$ltm" ] || { echo "dropbear: $seen libtommath compile lines in the log, expected $ltm" >&2; ok=0; }
[ "$bad" -eq 0 ] || { echo "dropbear: $bad of $seen libtommath files compiled with -O3/-funroll-loops" >&2; ok=0; }
[ "$SIZE" -le "$MAX" ] || { echo "dropbear: dropbearmulti is $SIZE bytes, over its $MAX-byte ceiling" >&2; ok=0; }
dropbear_pty_check "$OUT/dropbearmulti" || ok=0
[ "$ok" -eq 1 ]
