#!/bin/sh
# Audit MIPS binaries for instructions the stick's Realtek RLX core can't run.
#
#   audit.sh <file> ...
#
# Fails on lwl, lwr, swl, swr (the core doesn't implement them) and rdhwr
# (the stick's kernel doesn't emulate it). Instructions are matched by their
# encoding, not their mnemonic, so a raw `.word` is caught too (objdump shows
# rdhwr in a MIPS-I binary only as 7c03e83b). Executables must also be 32-bit
# big-endian MIPS-I, static, soft-float. Archives (.a) are checked for the
# instructions only.
#
# OBJDUMP and READELF default to the cross toolchain's.
set -eu

T=${TARGET:-mips-linux-muslsf}
OBJDUMP=${OBJDUMP:-$T-objdump}
READELF=${READELF:-$T-readelf}

[ $# -ge 1 ] || { echo "usage: $0 <file> ..." >&2; exit 2; }

# Reads `objdump -d`, prints one line per bad instruction and a final
# "total <n> <bad>" line.
# shellcheck disable=SC2016 # an awk program: $n are awk's fields
scan='
function hexval(s,   i, v) {
	v = 0
	for (i = 1; i <= length(s); i++)
		v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1
	return v
}
/^[0-9a-f]+ <.*>:$/ { fn = $2; next }
/^ *[0-9a-f]+:\t[0-9a-f]+[ \t]/ && length($2) == 8 {
	w = $2; total++
	op = int(hexval(substr(w, 1, 2)) / 4)    # bits 31..26
	name = ""
	if (op == 999) name = "lwl"
	else if (op == 38) name = "lwr"
	else if (op == 42) name = "swl"
	else if (op == 46) name = "swr"
	else if (op == 31 && hexval(substr(w, 7, 2)) % 64 == 59 && hexval(substr(w, 6, 1)) % 8 == 0)
		name = "rdhwr"                       # SPECIAL3, function 0x3b, sel 0
	if (name != "") { bad++; print name, $1, w, fn }
}
END { print "total", total + 0, bad + 0 }
'

status=0
for f in "$@"; do
	[ -f "$f" ] || { echo "audit: $f: no such file" >&2; status=1; continue; }
	problems=""
	case $f in
	*.a) ;;
	*)
		hdr=$("$READELF" -h "$f" 2>&1) || { echo "audit: $f: not an ELF file" >&2; status=1; continue; }
		echo "$hdr" | grep -q 'Class:[[:space:]]*ELF32' || problems="$problems not-ELF32"
		echo "$hdr" | grep -q 'big endian' || problems="$problems not-big-endian"
		echo "$hdr" | grep -q 'Machine:[[:space:]]*MIPS R3000' || problems="$problems not-MIPS"
		echo "$hdr" | grep -qE 'Flags:.*[ ,]mips1(,|$)' || problems="$problems not-MIPS-I"
		"$READELF" -lW "$f" | grep -q 'INTERP' && problems="$problems not-static"
		"$READELF" -AW "$f" | grep -q 'FP ABI:.*[Ss]oft float' || problems="$problems not-soft-float"
		;;
	esac
	out=$("$OBJDUMP" -d "$f" | awk "$scan")
	total=$(echo "$out" | awk '$1 == "total" { print $2 }')
	nbad=$(echo "$out" | awk '$1 == "total" { print $3 }')
	[ "$total" -gt 0 ] || problems="$problems no-instructions-found"
	if [ "$nbad" -gt 0 ]; then
		counts=$(echo "$out" | awk '$1 != "total" { n[$1]++ } END { for (i in n) printf " %s=%d", i, n[i] }')
		problems="$problems${counts}"
		echo "$out" | awk '$1 != "total"' | head -10 | sed "s|^|audit: $f: |" >&2
	fi
	if [ -n "$problems" ]; then
		echo "audit: $f: FAIL:$problems" >&2
		status=1
	else
		echo "audit: $f: ok ($total instructions, no lwl/lwr/swl/swr/rdhwr)"
	fi
done
exit $status
