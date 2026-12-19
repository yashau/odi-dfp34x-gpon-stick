#!/bin/sh
# Test the image assembler on a synthetic stock rootfs, in the builder
# container (CI has no real dump, and none may be committed). The fake dump
# has the stock layout: the keep set as small MIPS ELFs (dynamic, with the
# uClibc interpreter and NEEDED entries) or dummy files, plus things that must
# never ship (web UI, telnetd, diag, configd, libmib, the stock busybox).
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

D=$WORK/test-image
F=$D/fake
rm -rf "$D" && mkdir -p "$F/bin" "$F/lib/omci" "$F/lib/features/internal" \
	"$F/lib/modules/features" "$F/etc/scripts" "$F/home/httpd/web"
fails=0
pass() { echo "test-image: $*: ok"; }
fail() { echo "test-image: $*: FAIL" >&2; fails=$((fails + 1)); }
# set -e stops the script at a command that fails outside a check: say so,
# or the build ends with a bare exit status
stopped() {
	rc=$1
	[ "$rc" -eq 0 ] || [ "$fails" -gt 0 ] ||
		echo "test-image: stopped by a failing command (exit $rc); run it with sh -x to see which" >&2
}
trap 'stopped $?' EXIT

# Vendor-like ELFs: shared libraries with a soname, and dynamic executables
# using the uClibc loader.
echo 'int f(void) { return 0; }' > "$D/lib.c"
echo 'int f(void); int main(void) { return f(); }' > "$D/exe.c"
solib() { # <file> <soname> [<needed lib>...]
	out=$1 so=$2; shift 2
	"$T-gcc" -shared -fPIC -nostdlib -Wl,-soname,"$so" -o "$out" "$D/lib.c" -L"$F/lib" "$@"
}
exe() { # <file> <needed lib>...
	out=$1; shift
	"$T-gcc" -nostdlib -Wl,--dynamic-linker=/lib/ld-uClibc.so.0 -Wl,-e,main -o "$out" "$D/exe.c" \
		-L"$F/lib" "$@"
}
solib "$F/lib/libuClibc-0.9.30.3.so" libc.so.0
ln -s libuClibc-0.9.30.3.so "$F/lib/libc.so.0"
for l in pthread dl m rt; do
	solib "$F/lib/lib$l-0.9.30.3.so" "lib$l.so.0" -l:libc.so.0
	ln -s "lib$l-0.9.30.3.so" "$F/lib/lib$l.so.0"
done
solib "$F/lib/ld-uClibc-0.9.30.3.so" ld-uClibc.so.0
ln -s ld-uClibc-0.9.30.3.so "$F/lib/ld-uClibc.so.0"
solib "$F/lib/libgcc_s.so.1" libgcc_s.so.1 -l:libc.so.0
for l in rtk omci_gos omci_fal omci_mib omci_api pr; do
	solib "$F/lib/lib$l.so" "lib$l.so" -l:libc.so.0
done
exe "$F/bin/omci_app" -lomci_gos -lomci_fal -lomci_mib -lpr -lrtk -l:libpthread.so.0 \
	-l:libdl.so.0 -l:libc.so.0 -l:libgcc_s.so.1
exe "$F/bin/omcicli" -lomci_gos -lomci_api -l:libc.so.0
exe "$F/bin/nv" -l:libc.so.0
solib "$F/lib/omci/me_a.so" me_a.so -lomci_mib -lrtk -l:libc.so.0
solib "$F/lib/omci/mib_ExtVlanTagOperCfgData.so" mib_ExtVlanTagOperCfgData.so -lomci_mib -l:libc.so.0
solib "$F/lib/omci/mib_Dot1RateLimiter.so" mib_Dot1RateLimiter.so -lomci_mib -l:libc.so.0
solib "$F/lib/features/internal/bdp_00000080.so" bdp_00000080.so -lomci_mib -l:libc.so.0
# a kernel module as pf_rg.ko is: a relocatable object, a section per
# function, with relocations (the call and the global's address)
printf 'extern int g; int h(int);\nint f(int x) { return h(x) + g; }\n' > "$D/ko.c"
"$T-gcc" -c -O1 -fno-pic -mno-abicalls -ffunction-sections -o "$F/lib/modules/pf_rg.ko" "$D/ko.c"
for f in lib/omci/me_b.so lib/modules/features/me_00100000.ko lib/modules/omcidrv.ko \
	etc/omci_mib.cfg etc/omci_custom_opt.conf etc/version etc/buildtime; do
	echo "fake $f" > "$F/$f"
done
# Never shipped.
for f in bin/boa bin/diag bin/configd bin/telnetd bin/inetd bin/busybox lib/libmib.so \
	home/httpd/web/index.html etc/scripts/flash etc/inittab; do
	echo "stock $f" > "$F/$f"
done
mksquashfs "$F" "$D/dump.bin" -comp lzma -b 262144 -all-root -noappend -quiet -no-progress
echo 'ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIFakeFakeFakeFakeFakeFakeFakeFakeFakeFakeFake test' > "$D/keys"

# The byte patches (fw/image/patches): the real one is for the stock
# library, so these tests patch the fake one with a spec made for it: the
# real patch's new bytes at the start of the fake's .text.
EV=lib/omci/mib_ExtVlanTagOperCfgData.so
mkdir -p "$D/patches"
EVOFF=$(( 0x$("$T-readelf" -SW "$F/$EV" | sed -n 's/.* \.text  *PROGBITS  *[0-9a-f]* \([0-9a-f]*\) .*/\1/p') ))
python3 -I - "$F/$EV" "$D/patches/ev.patch" "$EVOFF" <<'PY'
import hashlib, sys
d = bytearray(open(sys.argv[1], "rb").read())
o = int(sys.argv[3])
old, new = bytes(d[o:o + 8]).hex(), "03e0000800001021"
md5 = hashlib.md5(d).hexdigest()
d[o:o + 8] = bytes.fromhex(new)
open(sys.argv[2], "w").write(
    "in lib/omci/mib_ExtVlanTagOperCfgData.so\nout lib/odi/mib_ExtVlanTagOperCfgData.so\n"
    "md5 %s\noffset %d\nold %s\nnew %s\nmd5_out %s\nproof %d:16\n"
    % (md5, o, old, new, hashlib.md5(d).hexdigest(), o))
PY
# a spec with two hunks, as rate-limiter-pir.patch has five: the first
# and third word of the fake rate limiter's .text become nops
RL=lib/omci/mib_Dot1RateLimiter.so
RLOFF=$(( 0x$("$T-readelf" -SW "$F/$RL" | sed -n 's/.* \.text  *PROGBITS  *[0-9a-f]* \([0-9a-f]*\) .*/\1/p') ))
python3 -I - "$F/$RL" "$D/patches/rl.patch" "$RLOFF" <<'PY'
import hashlib, sys
d = bytearray(open(sys.argv[1], "rb").read())
o = int(sys.argv[3])
md5 = hashlib.md5(d).hexdigest()
spec = "in lib/omci/mib_Dot1RateLimiter.so\nout lib/odi/mib_Dot1RateLimiter.so\nmd5 %s\n" % md5
for at in (o, o + 8):
    spec += "offset %d\nold %s\nnew 00000000\n" % (at, bytes(d[at:at + 4]).hex())
    d[at:at + 4] = bytes(4)
open(sys.argv[2], "w").write(spec + "md5_out %s\nproof %d:16\n" % (hashlib.md5(d).hexdigest(), o))
PY
# a spec that moves a module's section to the end of the file and grows
# it, as pf-rg-untag.patch does: a copy of .text.f, 8 bytes of code after
# it ("jr ra; nop"), and the section header's sh_offset and sh_size.
# rgbad.patch also overwrites a word a relocation writes.
RG=lib/modules/pf_rg.ko
python3 -I - "$F/$RG" "$D/patches/rg.patch" "$D/rgbad.patch" <<'PY'
import hashlib, struct, sys
d = open(sys.argv[1], "rb").read()
shoff, = struct.unpack_from(">I", d, 0x20)
shnum, shstrndx = struct.unpack_from(">HH", d, 0x30)
sh = [struct.unpack_from(">10I", d, shoff + 40 * i) for i in range(shnum)]
name = lambda i: d[sh[shstrndx][4] + sh[i][0]:].split(b"\0")[0].decode()
t = next(i for i in range(shnum) if name(i) == ".text.f")
rel = next(s for s in sh if s[1] == 9 and s[7] == t)
roff = struct.unpack_from(">I", d, rel[4])[0]
off, size = sh[t][4], sh[t][5]
to = (len(d) + 3) & ~3
hdr = shoff + 40 * t + 16
out = bytearray(d) + bytes(to - len(d)) + d[off:off + size] + bytes.fromhex("03e0000800000000")
out[hdr:hdr + 8] = struct.pack(">II", to, size + 8)
spec = ("in lib/modules/pf_rg.ko\nout lib/odi/pf_rg.ko\nmd5 %s\nsize %d\ncopy %d:%d:%d\n"
        "offset %d\nold %s\nnew %s\noffset %d\nold 0000000000000000\nnew 03e0000800000000\n"
        "proof_section .text.f\n" % (hashlib.md5(d).hexdigest(), len(out), off, size, to, hdr,
                                      d[hdr:hdr + 8].hex(), out[hdr:hdr + 8].hex(), to + size))
open(sys.argv[2], "w").write(spec + "md5_out %s\n" % hashlib.md5(out).hexdigest())
w = to + roff
bad = bytearray(out)
bad[w:w + 4] = bytes(4)
open(sys.argv[3], "w").write(spec + "offset %d\nold %s\nnew 00000000\nmd5_out %s\n" % (
    w, out[w:w + 4].hex(), hashlib.md5(bad).hexdigest()))
PY
# each fake patch's proof: the difference its own copy shows
mkdir -p "$D/pre"
cp -R "$F/lib" "$D/pre/"
for p in "$D/patches"/*.patch; do
	if python3 -I "$FW/scripts/patch-bin.py" "$p" "$D/pre" > /dev/null &&
		sh "$FW/scripts/patch-proof.sh" --print "$p" "$D/pre" > "${p%.patch}.proof" &&
		[ -s "${p%.patch}.proof" ]; then :; else
		fail "proof of $(basename "$p") made"
	fi
done
export PATCHES="$D/patches"

A="$FW/scripts/assemble-rootfs.sh"
if sh "$A" "$D/dump.bin" "$D/keys" "$D/rootfs.bin" > "$D/ok.log" 2>&1; then
	pass "assemble + check"
else
	cat "$D/ok.log" >&2; fail "assemble + check"
fi
tree=$D/rootfs.bin.tree
for want in "/bin/nv.real" "/bin/nv -> odi" "/etc/scripts/flash -> /bin/odi" \
	"/.ssh/authorized_keys -> /var/run/odi/authorized_keys" "/etc/odi/authorized_keys" "/etc/odi/manifest" \
	"/etc/passwd" "/bin/flash -> odi" "/dev/console" "/sbin -> bin" "/bin/sh -> busybox" \
	"/bin/dropbear -> dropbearmulti" "/etc/init.d/rcS" "/lib/omci/me_a.so" "/$EV" \
	"/lib/odi/mib_ExtVlanTagOperCfgData.so" "/$RL" "/lib/odi/mib_Dot1RateLimiter.so" "/$RG" \
	"/lib/odi/pf_rg.ko"; do
	if [ -f "$tree" ] && awk '{ $1 = ""; print substr($0, 2) }' "$tree" | grep -qxF "$want"; then
		pass "has $want"
	else
		fail "has $want"
	fi
done
for no in /bin/boa /bin/diag /bin/configd /home/httpd /lib/libmib.so; do
	if [ -f "$tree" ] && awk '{ print $2 }' "$tree" | grep -qx "$no"; then fail "lacks $no"; else pass "lacks $no"; fi
done

# The patched copy has the new bytes; the stock library is untouched.
P=$D/p
rm -rf "$P" && unsquashfs -n -d "$P" "$D/rootfs.bin" lib/omci lib/odi lib/modules > /dev/null 2>&1 || true
if [ "$(od -An -tx1 -j "$EVOFF" -N 8 "$P/lib/odi/mib_ExtVlanTagOperCfgData.so" 2>/dev/null | tr -d ' \n')" = 03e0000800001021 ] &&
	cmp -s "$P/$EV" "$F/$EV"; then
	pass "patched copy beside the untouched stock library"
else
	fail "patched copy beside the untouched stock library"
fi
if [ "$(od -An -tx1 -j "$RLOFF" -N 12 "$P/lib/odi/mib_Dot1RateLimiter.so" 2>/dev/null |
	tr -d ' \n' | sed 's/^00000000\(........\)00000000$/x/')" = x ] && cmp -s "$P/$RL" "$F/$RL"; then
	pass "every hunk of a two-hunk patch applied"
else
	fail "every hunk of a two-hunk patch applied"
fi

# The moved and grown section: the copy loads it from its new place,
# and the stock module is untouched.
secf() { "$T-readelf" -SW "$1" | sed -n 's/.* \.text\.f  *PROGBITS  *[0-9a-f]* \([0-9a-f]*\) \([0-9a-f]*\) .*/\1 \2/p'; }
# shellcheck disable=SC2046 # two words (offset, size) each
set -- $(secf "$F/$RG") $(secf "$P/lib/odi/pf_rg.ko")
if [ $# -eq 4 ] && [ $((0x$4)) -eq $((0x$2 + 8)) ] && [ $((0x$3)) -gt $((0x$1)) ] &&
	"$T-objdump" -d -j .text.f "$P/lib/odi/pf_rg.ko" | grep -q "^ *$(printf %x $((0x$2))):.*jr" &&
	cmp -s "$P/$RG" "$F/$RG"; then
	pass "a module's section moved and grown"
else
	fail "a module's section moved and grown"
fi
# Each patch is proven: a code difference that is not in its .proof, and
# a hunk on a word a relocation writes, fail the build.
mkdir -p "$D/patches.proof"
cp "$D/patches/ev.patch" "$D/patches.proof/"
sed '$s/^/</' "$D/patches/ev.proof" > "$D/patches.proof/ev.proof"
if PATCHES=$D/patches.proof sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/proof.log" 2>&1; then
	fail "patch whose code is not its proof rejected"
elif grep -qF 'patch ev.patch: code differs from ev.proof' "$D/proof.log"; then
	pass "patch whose code is not its proof rejected"
else
	cat "$D/proof.log" >&2; fail "patch whose code is not its proof rejected (for the right reason)"
fi
mkdir -p "$D/patches.rel"
cp "$D/rgbad.patch" "$D/patches.rel/rg.patch"
cp "$D/patches/rg.proof" "$D/patches.rel/"
if PATCHES=$D/patches.rel sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/rel.log" 2>&1; then
	fail "patch over a relocated word rejected"
elif grep -qF 'overwrites the word a relocation' "$D/rel.log" &&
	grep -qF 'patch rg.patch: not a sound ELF file' "$D/rel.log"; then
	pass "patch over a relocated word rejected"
else
	cat "$D/rel.log" >&2; fail "patch over a relocated word rejected (for the right reason)"
fi
# The real patches (fw/image/patches) each have a proof and a functional
# test; the image build runs them on the stock files.
for p in "$FW/image/patches"/*.patch; do
	n=$(basename "$p" .patch)
	if [ -s "$FW/image/patches/$n.proof" ] && grep -q '^emu ' "$p" &&
		grep -qF "\"$(sed -n 's/^emu  *//p' "$p")\": test_" "$FW/scripts/patch-emu.py"; then
		pass "$n has a proof and a functional test"
	else
		fail "$n has a proof and a functional test"
	fi
done

# A patch refuses a library that is not the one it is for: the real
# patch on the fake library (md5), and one whose md5 matches but whose
# bytes at the offset do not.
if PATCHES=$FW/image/patches sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/md5.log" 2>&1; then
	fail "patch on another build of the library rejected"
elif grep -qF "$EV: md5 " "$D/md5.log" && grep -qF 'want 4476e9c85ba913fbdde74403dfff4c38' "$D/md5.log" &&
	grep -qF 'patch ext-vlan-off.patch not applied' "$D/md5.log"; then
	pass "patch on another build of the library rejected"
else
	cat "$D/md5.log" >&2; fail "patch on another build of the library rejected (for the right reason)"
fi
mkdir -p "$D/patches.rl"
cp "$FW/image/patches/rate-limiter-pir.patch" "$D/patches.rl/"
if PATCHES=$D/patches.rl sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/rl.log" 2>&1; then
	fail "rate-limiter patch on another build of the library rejected"
elif grep -qF "$RL: md5 " "$D/rl.log" && grep -qF 'want ecb4b0bcd979fa17d838f3323efa547b' "$D/rl.log" &&
	grep -qF 'patch rate-limiter-pir.patch not applied' "$D/rl.log"; then
	pass "rate-limiter patch on another build of the library rejected"
else
	cat "$D/rl.log" >&2; fail "rate-limiter patch on another build of the library rejected (for the right reason)"
fi
mkdir -p "$D/patches.old"
sed 's/^old .*/old 0000000000000000/' "$D/patches/ev.patch" > "$D/patches.old/ev.patch"
if PATCHES=$D/patches.old sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/old.log" 2>&1; then
	fail "patch whose bytes differ rejected"
elif grep -qF "$EV: bytes at $(printf 0x%x "$EVOFF") are " "$D/old.log"; then
	pass "patch whose bytes differ rejected"
else
	cat "$D/old.log" >&2; fail "patch whose bytes differ rejected (for the right reason)"
fi

# The debug image (ODI_DEBUG=1) has fw/image/debug over fw/image/root; the
# normal one has none of it. Either refuses the other flavour's odi.
X=$D/x
rm -rf "$X" && unsquashfs -n -d "$X" "$D/rootfs.bin" etc > /dev/null 2>&1 || true
if [ "${ODI_DEBUG:-}" = 1 ]; then
	if [ -x "$X/etc/odi/debug.sh" ] && cmp -s "$X/etc/init.d/rcS" "$FW/image/debug/etc/init.d/rcS" &&
		cmp -s "$X/etc/inittab" "$FW/image/debug/etc/inittab"; then
		pass "debug image: debug.sh, the debug rcS and inittab"
	else
		fail "debug image: debug.sh, the debug rcS and inittab"
	fi
	other='' want="is a debug build; this is a normal image"
else
	if [ ! -e "$X/etc/odi/debug.sh" ] && cmp -s "$X/etc/init.d/rcS" "$FW/image/root/etc/init.d/rcS" &&
		cmp -s "$X/etc/inittab" "$FW/image/root/etc/inittab"; then
		pass "normal image: no debug.sh, the normal rcS and inittab"
	else
		fail "normal image: no debug.sh, the normal rcS and inittab"
	fi
	other=1 want="is not a debug build (ODI_DEBUG=1 fw/build.sh)"
fi
if ODI_DEBUG=$other sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/flavour.log" 2>&1; then
	fail "the other flavour's odi rejected"
elif grep -qF "$want" "$D/flavour.log"; then
	pass "the other flavour's odi rejected"
else
	cat "$D/flavour.log" >&2; fail "the other flavour's odi rejected (for the right reason)"
fi

# Reproducible: a second assembly, later and under another umask, gives the
# same bytes.
sleep 2
if (umask 077 && sh "$A" "$D/dump.bin" "$D/keys" "$D/again.bin") > "$D/again.log" 2>&1 &&
	[ "$(sha256sum < "$D/rootfs.bin")" = "$(sha256sum < "$D/again.bin")" ]; then
	pass "reproducible ($(sha256sum < "$D/rootfs.bin" | cut -c1-16))"
else
	cat "$D/again.log" >&2
	fail "reproducible: $(sha256sum "$D/rootfs.bin" "$D/again.bin" | cut -c1-16 | tr '\n' ' ')"
fi

# The manifest: in the image and in the sidecar, with the build's values.
M=$D/m
rm -rf "$M" && unsquashfs -n -d "$M" "$D/rootfs.bin" etc/odi/manifest > /dev/null 2>&1 || true
for want in 'device = "dfp-34x-2iy3"' "version = \"${ODI_VERSION:-dev}\"" \
	"build_time = ${SOURCE_DATE_EPOCH:-0}"; do
	if grep -qxF "$want" "$M/etc/odi/manifest" 2>/dev/null; then pass "manifest has $want"; else fail "manifest has $want"; fi
done
mv=$(sed -n 's/^version = "\(.*\)"$/\1/p' "$M/etc/odi/manifest" 2>/dev/null)
if version_format_ok "$mv"; then pass "manifest version format: $mv"; else fail "manifest version format: $mv"; fi
if grep -qE '^payload_sha256 = "[0-9a-f]{64}"$' "$M/etc/odi/manifest" 2>/dev/null &&
	grep -qxF "image_sha256 = \"$(sha256sum < "$D/rootfs.bin" | cut -d' ' -f1)\"" "$D/rootfs.bin.manifest" &&
	grep -qE '^padded_md5 = "[0-9a-f]{32}"$' "$D/rootfs.bin.manifest"; then
	pass "manifest payload hash and sidecar"
else
	fail "manifest payload hash and sidecar"
fi

# check-image must reject an image whose payload doesn't match its manifest,
# and one for another device. Repacked by hand, as the assembler packs.
repack() { # <name> <sed script for etc/odi/manifest> [<file to append to> [<text>]]
	rm -rf "$D/tamper" && unsquashfs -n -d "$D/tamper" "$D/rootfs.bin" > /dev/null 2>&1 || true
	sed -i "$2" "$D/tamper/etc/odi/manifest"
	[ -z "${3:-}" ] || echo "${4:-tampered}" >> "$D/tamper/$3"
	mksquashfs "$D/tamper" "$D/$1.bin" -comp lzma -b 131072 -all-root -no-xattrs -noappend -quiet -no-progress
}
repack payload '' etc/profile
if sh "$FW/scripts/check-image.sh" "$D/payload.bin" > "$D/payload.log" 2>&1; then
	fail "image with a changed file rejected"
elif grep -q 'payload_sha256 .* but the image' "$D/payload.log"; then
	pass "image with a changed file rejected"
else
	cat "$D/payload.log" >&2; fail "image with a changed file rejected (for the right reason)"
fi
repack device 's/^device = .*/device = "dfp-34x-2c3"/'
if sh "$FW/scripts/check-image.sh" "$D/device.bin" > "$D/device.log" 2>&1; then
	fail "image for another device rejected"
elif grep -q "manifest: device 'dfp-34x-2c3'" "$D/device.log"; then
	pass "image for another device rejected"
else
	cat "$D/device.log" >&2; fail "image for another device rejected (for the right reason)"
fi
# ... and a dropbear that would allocate UNIX98 PTYs (/dev/ptmx), which the
# stick's kernel lacks: every interactive session would fail.
repack ptmx '' bin/dropbearmulti /dev/ptmx
if sh "$FW/scripts/check-image.sh" "$D/ptmx.bin" > "$D/ptmx.log" 2>&1; then
	fail "dropbear with UNIX98 PTYs rejected"
elif grep -qF "has 'ptmx'" "$D/ptmx.log" && grep -qF 'bin/dropbearmulti: not BSD PTYs' "$D/ptmx.log"; then
	pass "dropbear with UNIX98 PTYs rejected"
else
	cat "$D/ptmx.log" >&2; fail "dropbear with UNIX98 PTYs rejected (for the right reason)"
fi

# The checks must catch a keep list that ships something dropped, and one
# that drops a library a vendor binary needs.
for bad in bin/diag lib/libmib.so bin/telnetd home/httpd/web/index.html; do
	{ cat "$FW/image/keep"; echo "$bad"; } > "$D/keep.bad"
	if KEEP=$D/keep.bad sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/bad.log" 2>&1; then
		fail "keep list with $bad rejected"
	elif grep -q "must not ship:.* /$bad " "$D/bad.log"; then
		pass "keep list with $bad rejected"
	else
		cat "$D/bad.log" >&2; fail "keep list with $bad rejected (for the right reason)"
	fi
done
grep -v '^lib/librtk.so$' "$FW/image/keep" > "$D/keep.nortk"
if KEEP=$D/keep.nortk sh "$A" "$D/dump.bin" "$D/keys" "$D/bad.bin" > "$D/rtk.log" 2>&1; then
	fail "keep list without librtk.so rejected"
elif grep -q 'bin/omci_app: NEEDED librtk.so missing' "$D/rtk.log"; then
	pass "keep list without librtk.so rejected"
else
	cat "$D/rtk.log" >&2; fail "keep list without librtk.so rejected (for the right reason)"
fi

# dropbear takes ed25519 keys only: other key types and a file with no key
# are refused before anything is assembled.
printf '# a comment\n\nssh-rsa AAAAB3NzaC1yc2EAAAADAQABAAABAQC test\n' > "$D/keys.rsa"
printf 'no-pty ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTY test\n' > "$D/keys.ecdsa"
printf '# only a comment\n' > "$D/keys.none"
for k in "rsa:line 3: an ssh-rsa key; the image takes ssh-ed25519 keys only" \
	"ecdsa:line 1: an ecdsa-sha2-nistp256 key; the image takes ssh-ed25519 keys only" \
	"none:no keys; nobody could log in"; do
	t=${k%%:*}; want=${k#*:}
	if sh "$A" "$D/dump.bin" "$D/keys.$t" "$D/bad.bin" > "$D/key.log" 2>&1; then
		fail "authorized_keys with $t rejected"
	elif grep -qF "$want" "$D/key.log"; then
		pass "authorized_keys with $t rejected"
	else
		cat "$D/key.log" >&2; fail "authorized_keys with $t rejected (for the right reason)"
	fi
done

rm -rf "$D"
[ $fails -eq 0 ] || { echo "test-image: $fails failure(s)" >&2; exit 1; }
echo "test-image: all passed"
