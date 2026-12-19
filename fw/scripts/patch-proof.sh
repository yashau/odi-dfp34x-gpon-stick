#!/bin/sh
# The static proof of a byte patch (fw/image/patches/<name>.patch): the
# patched code disassembled next to the stock code, and the difference
# compared with fw/image/patches/<name>.proof, kept in the repo. Any
# instruction that changes and is not in that file, or a relocation that
# moves, fails the build. Runs in the builder container after
# fw/scripts/patch-bin.py wrote the copy (fw/scripts/assemble-rootfs.sh).
#
#   patch-proof.sh <spec> <root> [<expected>]
#   patch-proof.sh --print <spec> <root>
#
# The spec's proof_section: that ELF section, objdump -drz (with its
# relocations) of in and out. Its proof lines instead: each file range,
# objdump -Dz -b binary of in and out. <expected> defaults to the spec's
# name with .proof; when that file is missing, the difference is printed
# and the check fails. --print prints the difference and succeeds: that
# is how a .proof file is written.
set -eu
# shellcheck source=env.sh
. "${FW:-/repo/fw}/scripts/env.sh"

PRINT=
[ "${1:-}" != --print ] || { PRINT=1; shift; }
[ $# -eq 2 ] || { [ -z "$PRINT" ] && [ $# -eq 3 ]; } || {
	echo "usage: $0 <spec> <root> [<expected>] | --print <spec> <root>" >&2; exit 2; }
SPEC=$1; ROOT=$2; WANT=${3:-${1%.patch}.proof}
fail() { echo "patch-proof: $(basename "$SPEC"): $*" >&2; exit 1; }
command -v "$T-objdump" > /dev/null || fail "no $T-objdump"
mkdir -p "$WORK"
D=$(mktemp -d "$WORK/proof.XXXXXX")
trap 'rm -rf "$D"' EXIT

python3 -I "$FW/scripts/patch-bin.py" --proof "$SPEC" > "$D/spec" || fail "spec unreadable"
{ read -r IN; read -r OUT; } < "$D/spec"
tail -n +3 "$D/spec" > "$D/what"
[ -s "$D/what" ] || fail "no proof_section or proof in the spec"

# <file> -> its listing on stdout: instructions and relocations only
listing() {
	while read -r kind a b; do
		case $kind in
		section)
			"$T-objdump" -drz -j "$a" "$1" | sed '1,/^Disassembly of section/d' ;;
		range)
			"$T-objdump" -Dz -b binary -m mips -EB --start-address="$a" \
				--stop-address="$b" "$1" | sed -n 's/^ *\([0-9a-f]*:\)/\1/p' ;;
		*) return 1 ;;
		esac || return 1
	done < "$D/what"
}
listing "$ROOT/$IN" > "$D/in" || fail "disassembling $IN failed"
listing "$ROOT/$OUT" > "$D/out" || fail "disassembling $OUT failed"
[ -s "$D/in" ] || fail "no code in $IN's proof ranges"
# diff exits 1 when the listings differ, which a patch always makes them
diff "$D/in" "$D/out" > "$D/diff" && fail "$OUT disassembles the same as $IN"
[ $? -eq 1 ] || fail "diff failed"
if [ -n "$PRINT" ]; then
	cat "$D/diff"
	exit 0
fi
if [ $# -lt 3 ] && [ ! -e "$WANT" ]; then
	cat "$D/diff"
	fail "no $(basename "$WANT"); the difference is above"
fi
cmp -s "$D/diff" "$WANT" || {
	diff "$WANT" "$D/diff" >&2 || :
	fail "the patched code is not $(basename "$WANT") (above: expected, then found)"
}
echo "patch-proof: $OUT: only the changes in $(basename "$WANT")"
