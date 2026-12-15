#!/bin/sh
# MIPS-I big-endian soft-float musl cross toolchain (musl-cross-make) for the
# stick's Realtek RLX core, installed to /opt/tc. Runs inside `docker build`
# (fw/build/Dockerfile); takes 15-25 minutes.
#
#   toolchain.sh <dir with fetch.sh, toolchain.sources, *.patch, audit.sh>
#
# Two patches adapt it to the core:
#  - gcc-rlx-no-lwl-lwr.patch: GCC never emits lwl/lwr/swl/swr;
#  - musl-rlx-tp.patch: musl keeps the thread pointer in a global instead of
#    reading it with rdhwr (single-threaded static programs only).
# The resulting libc.a and libgcc.a are audited for those instructions.
set -eu

IN=$1
T=mips-linux-muslsf
PREFIX=/opt/tc
WORK=${WORK:-/var/tmp/tc-build}
MCM=33ed1915d66485ac9a5efd5995410bca6cd8ff26
GCC_VER=9.4.0   # musl-cross-make's defaults at $MCM; they must match
MUSL_VER=1.2.6  # toolchain.sources and the patch directories below.

mkdir -p "$WORK"
cd "$WORK"
sh "$IN/fetch.sh" "$IN/toolchain.sources" dl
tar xzf "dl/musl-cross-make-$MCM.tar.gz"
cd "musl-cross-make-$MCM"
if ! grep -q "^GCC_VER = $GCC_VER\$" Makefile || ! grep -q "^MUSL_VER = $MUSL_VER\$" Makefile; then
	echo "toolchain: musl-cross-make's default versions changed" >&2
	exit 1
fi

# Sources are already downloaded and sha256-checked; musl-cross-make checks
# its own SHA-1 list too and downloads nothing.
mkdir -p sources
for f in ../dl/*; do
	case $f in */musl-cross-make-*) ;; *) cp "$f" sources/ ;; esac
done
mkdir -p "patches/gcc-$GCC_VER" "patches/musl-$MUSL_VER"
cp "$IN/gcc-rlx-no-lwl-lwr.patch" "patches/gcc-$GCC_VER/9000-rlx-no-lwl-lwr.diff"
cp "$IN/musl-rlx-tp.patch" "patches/musl-$MUSL_VER/9000-rlx-tp.diff"

cat > config.mak <<EOF
TARGET = $T
OUTPUT = $PREFIX
COMMON_CONFIG += CFLAGS="-g0 -O2" CXXFLAGS="-g0 -O2" LDFLAGS="-s"
GCC_CONFIG += --with-arch=mips1 --with-float=soft --disable-libquadmath --disable-libitm \\
	--disable-libsanitizer --disable-libgomp --disable-multilib --enable-languages=c
MUSL_CONFIG += CFLAGS="-g0 -Os"
EOF

echo "toolchain: building gcc $GCC_VER, musl $MUSL_VER for $T"
if ! make -j"$(nproc)" > "$WORK/toolchain.log" 2>&1 ||
	! make install >> "$WORK/toolchain.log" 2>&1; then
	tail -50 "$WORK/toolchain.log" >&2
	exit 1
fi

export PATH="$PREFIX/bin:$PATH"
# The patches must have taken: no rdhwr in libc, no lwl/lwr/swl/swr anywhere.
sh "$IN/audit.sh" "$PREFIX/$T/lib/libc.a" "$($T-gcc -print-libgcc-file-name)"
$T-gcc --version | head -1
cd /
rm -rf "$WORK"
