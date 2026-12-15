#!/bin/sh
# MIPS-I big-endian soft-float musl cross toolchain (musl-cross-make).
# Runs in the build container; installs to /w/tc. Skipped if already built.
set -eu
T=mips-linux-muslsf
[ -x /w/tc/bin/$T-gcc ] && { echo "toolchain: cached"; exit 0; }
cd /w
[ -d musl-cross-make ] || git clone -q https://github.com/richfelker/musl-cross-make.git
cd musl-cross-make
cat > config.mak <<'EOF'
TARGET = mips-linux-muslsf
OUTPUT = /w/tc
COMMON_CONFIG += CFLAGS="-g0 -O2" CXXFLAGS="-g0 -O2" LDFLAGS="-s"
GCC_CONFIG += --with-arch=mips1 --with-float=soft --disable-libquadmath --disable-libitm \
	--disable-libsanitizer --disable-libgomp --disable-multilib --enable-languages=c
EOF
echo "toolchain: building (15-25 minutes)"
make -j"$(nproc)" >/w/toolchain.log 2>&1 || { tail -30 /w/toolchain.log; exit 1; }
make install >>/w/toolchain.log 2>&1
echo "toolchain: done"
