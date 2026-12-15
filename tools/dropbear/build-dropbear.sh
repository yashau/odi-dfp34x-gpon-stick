#!/bin/sh
# Small static dropbear (server + dropbearkey) for the stick, then an audit for
# instructions the RLX core lacks. Output: /w/out/dropbearmulti
set -eu
DB=${DROPBEAR_VERSION:-2026.95}
T=mips-linux-muslsf
export PATH=/w/tc/bin:$PATH
cd /w
[ -d dropbear-$DB ] || curl -sSfL https://matt.ucc.asn.au/dropbear/releases/dropbear-$DB.tar.bz2 | tar xj
cd dropbear-$DB
tr -d '\r' < /repo/tools/dropbear/localoptions.h > localoptions.h
make distclean >/dev/null 2>&1 || true
CC=$T-gcc AR=$T-ar RANLIB=$T-ranlib STRIP=$T-strip \
CFLAGS="-Os -march=mips1 -msoft-float -fno-expensive-optimizations -ffunction-sections -fdata-sections" \
LDFLAGS="-static -Wl,--gc-sections" \
./configure --host=$T --disable-zlib --disable-lastlog --disable-utmp \
	--disable-utmpx --disable-wtmp --disable-wtmpx --disable-pututline --disable-pututxline \
	--disable-harden --enable-static >/w/dropbear.log 2>&1 || { tail -30 /w/dropbear.log; exit 1; }
make -j"$(nproc)" PROGRAMS="dropbear dropbearkey" MULTI=1 >>/w/dropbear.log 2>&1 \
	|| { grep -i error /w/dropbear.log | head -20; exit 1; }
mkdir -p /w/out
$T-strip -o /w/out/dropbearmulti dropbearmulti
echo "dropbear $DB: $(stat -c %s /w/out/dropbearmulti) bytes"
D=$($T-objdump -d dropbearmulti)
bad=0
for i in lwl lwr swl swr; do
	n=$(echo "$D" | grep -cE "^\s+[0-9a-f]+:\s+[0-9a-f]{8}\s+$i\s" || true)
	[ "$n" -eq 0 ] || { echo "audit: $n x $i"; bad=1; }
done
n=$(echo "$D" | grep -c 7c03e83b || true)
[ "$n" -eq 0 ] || { echo "audit: $n x rdhwr"; bad=1; }
[ $bad -eq 0 ] && echo "audit: no lwl/lwr/swl/swr/rdhwr" || { echo "audit failed" >&2; exit 1; }
