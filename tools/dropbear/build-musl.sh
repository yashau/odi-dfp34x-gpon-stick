#!/bin/sh
# Rebuild the toolchain's musl for the stick's Realtek RLX core (MIPS-I):
#  - -fno-expensive-optimizations: GCC's load-merging pass otherwise turns
#    byte loads into lwl/lwr, which the RLX core does not implement;
#  - thread pointer kept in a global instead of read with rdhwr $29, which the
#    stick's kernel does not emulate (the process dies on the first one).
#    Only valid for single-threaded static programs, which dropbear is.
set -eu
T=mips-linux-muslsf
export PATH=/w/tc/bin:$PATH
SRC=$(ls -d /w/musl-cross-make/musl-*.orig | sed 's/\.orig$//')
rm -rf /tmp/musl && cp -aL "$SRC" /tmp/musl
cd /tmp/musl
cat > arch/mips/pthread_arch.h <<'H'
extern uintptr_t __mips_tp __attribute__((__visibility__("hidden")));
static inline uintptr_t __get_tp()
{
	return __mips_tp;
}

#define TLS_ABOVE_TP
#define GAP_ABOVE_TP 0

#define TP_OFFSET 0x7000
#define DTP_OFFSET 0x8000

#define MC_PC pc
H
cat > src/thread/__set_thread_area.c <<'C'
#include "pthread_impl.h"

uintptr_t __mips_tp;

int __set_thread_area(void *p)
{
	__mips_tp = (uintptr_t)p;
	return 0;
}
C
CC=$T-gcc CROSS_COMPILE=$T- CFLAGS="-Os -march=mips1 -msoft-float -fno-expensive-optimizations" \
	./configure --target=$T --prefix=/w/tc/$T --syslibdir=/w/tc/$T/lib >/w/musl.log 2>&1
make -j"$(nproc)" >>/w/musl.log 2>&1 || { tail -30 /w/musl.log; exit 1; }
make install >>/w/musl.log 2>&1
D=$($T-objdump -d /w/tc/$T/lib/libc.a 2>/dev/null)
echo "musl: lwl/lwr/swl/swr=$(echo "$D" | grep -cE '\s(lwl|lwr|swl|swr)\s' || true)" \
	"rdhwr=$(echo "$D" | grep -c 7c03e83b || true)"
