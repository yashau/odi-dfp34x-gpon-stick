#!/bin/sh
# Coverage check: fw/odi/coverage.tsv against the key registry, and the
# generated part of docs/odi-coverage.md against coverage.tsv.
# usage: sh tests/coverage.sh <odi binary> [--write-doc]
#
# Fails if a class-a row names a key the registry lacks, a registry key has no
# class-a row, a class-b row proposes a key the registry already has (flip it
# to a), a row is malformed or duplicated, or the doc is out of date.
set -u

ODI=$1
WRITE=${2:-}
HERE=$(cd "$(dirname "$0")/.." && pwd)
TSV=$HERE/coverage.tsv
DOC=$(cd "$HERE/../.." && pwd)/docs/odi-coverage.md
T=$(mktemp -d "${TMPDIR:-.}/odi-cov.XXXXXX") || exit 1
trap 'rm -rf "$T"' EXIT

ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" "$ODI" config keys >"$T/keys.out" 2>&1 || {
	echo "FAIL: odi config keys" >&2; cat "$T/keys.out" >&2; exit 1; }
awk '/^[^ ]/ { print $1 }' "$T/keys.out" >"$T/reg"
[ -s "$T/reg" ] || { echo "FAIL: no registry keys from odi config keys" >&2; exit 1; }

awk -F'\t' -v regf="$T/reg" '
BEGIN { while ((getline k < regf) > 0) reg[k] = 1 }
/^#/ { next }
!hdr { hdr = 1; if ($0 != "device\tsource\tid\tclass\tkey\ttype\trange\tdefault\tbackend\tapply\tbatch\tnote") bad("header"); next }
{
	n++
	if (NF != 12) { bad("line " NR ": " NF " fields, want 12"); next }
	if ($1 !~ /^(both|2iy3|2c3)$/) bad("line " NR ": device " $1)
	if ($4 !~ /^[abcd]$/) bad("line " NR ": class " $4)
	if ($2 == "-" || $3 == "-") bad("line " NR ": empty source or id")
	id = $1 SUBSEP $2 SUBSEP $3 SUBSEP $5
	if (id in seen) bad("line " NR ": duplicate of line " seen[id])
	seen[id] = NR
	spec = $6 $7 $8 $9 $10 $11
	if ($4 == "a") {
		m = split($5, ks, ",")
		for (i = 1; i <= m; i++) {
			if (!(ks[i] in reg)) bad("line " NR ": class a key " ks[i] " is not in the registry")
			used[ks[i]] = 1
		}
	} else if ($4 == "b") {
		k = $5; base = k; sub(/:.*/, "", base)
		if (k == "-" || index(k, ",")) bad("line " NR ": class b needs exactly one key")
		else if (k != base && !(base in reg)) bad("line " NR ": " k " extends " base ", which is not in the registry")
		else if (k == base && (k in reg)) bad("line " NR ": " k " is in the registry now: make the row class a")
		for (i = 6; i <= 11; i++) if ($i == "-" && !(i == 8 && k != base)) bad("line " NR ": class b row lacks column " i)
		if (k in bspec && bspec[k] != spec) bad("line " NR ": " k " spec differs from line " bline[k])
		bspec[k] = spec; bline[k] = NR
	} else {
		if ($5 != "-") bad("line " NR ": class " $4 " rows name no key")
		if ($12 == "-") bad("line " NR ": class " $4 " needs a note (the reason)")
		if (spec != "------") bad("line " NR ": class " $4 " rows have no key spec")
	}
}
END {
	for (k in reg) if (!(k in used)) bad("registry key " k " has no class a row in coverage.tsv")
	if (!n) bad("no rows")
	exit fails ? 1 : 0
}
function bad(m) { print "FAIL: coverage.tsv: " m > "/dev/stderr"; fails++ }
' "$TSV" || exit 1

# The generated part of the doc.
awk -F'\t' '
function esc(s) { gsub(/\|/, "\\|", s); return s }
/^#/ || !h++ { next }
{
	r++; dev[r] = $1; src[r] = $2; id[r] = $3; cl[r] = $4; key[r] = $5; note[r] = $12
	for (i = 6; i <= 11; i++) f[r, i] = $i
	for (d = 1; d <= 2; d++) { dn = d == 1 ? "2iy3" : "2c3"; if ($1 == "both" || $1 == dn) tot[dn, $4]++ }
	tot["all", $4]++
	if (!($2 in srcseen)) { srcseen[$2] = 1; srcs[++ns] = $2 }
	bysrc[$2, $4]++
}
END {
	print "### Totals"
	print ""
	print "| Device | a: key exists | b: needs a key | c: read-only state | d: out of scope | functions |"
	print "|---|---|---|---|---|---|"
	split("2iy3 2c3 all", ds, " ")
	for (d = 1; d <= 3; d++) {
		s = 0; line = "| " (ds[d] == "all" ? "either (rows)" : ds[d])
		for (c = 1; c <= 4; c++) { x = substr("abcd", c, 1); line = line " | " (tot[ds[d], x] + 0); s += tot[ds[d], x] }
		print line " | " s " |"
	}
	print ""
	print "| Source | a | b | c | d |"
	print "|---|---|---|---|---|"
	for (i = 1; i <= ns; i++)
		print "| " esc(srcs[i]) " | " bysrc[srcs[i], "a"] + 0 " | " bysrc[srcs[i], "b"] + 0 " | " bysrc[srcs[i], "c"] + 0 " | " bysrc[srcs[i], "d"] + 0 " |"
	print ""
	print "### Class b: proposed keys, by batch"
	nb = 0
	for (i = 1; i <= r; i++) if (cl[i] == "b") {
		b = f[i, 11]
		if (!(b in bseen)) { bseen[b] = 1; bl[++nb] = b }
		k = key[i]
		if (!(k in kseen)) { kseen[k] = 1; bk[b] = bk[b] SUBSEP k; kspec[k] = i }
		kdev[k] = kdev[k] == "" || kdev[k] == dev[i] ? dev[i] : "both"
		kfn[k] = kfn[k] (kfn[k] == "" ? "" : ", ") src[i] " " id[i]
	}
	for (j = 1; j <= nb; j++) {
		print ""
		print "#### " bl[j]
		print ""
		print "| Key | Type | Range | Default | Backend | Apply | Device | Covers |"
		print "|---|---|---|---|---|---|---|---|"
		m = split(substr(bk[bl[j]], 2), ks, SUBSEP)
		for (q = 1; q <= m; q++) {
			k = ks[q]; i = kspec[k]
			print "| `" esc(k) "` | " esc(f[i, 6]) " | " esc(f[i, 7]) " | " esc(f[i, 8]) " | " esc(f[i, 9]) " | " esc(f[i, 10]) " | " kdev[k] " | " esc(kfn[k]) " |"
		}
	}
	print ""
	print "### Class a: covered by existing keys"
	print ""
	print "| Key | Functions |"
	print "|---|---|"
	for (i = 1; i <= r; i++) if (cl[i] == "a") {
		k = key[i]
		if (!(k in aseen)) { aseen[k] = 1; al[++na] = k }
		afn[k] = afn[k] (afn[k] == "" ? "" : ", ") (dev[i] == "both" ? "" : dev[i] " ") src[i] " " id[i]
	}
	for (j = 1; j <= na; j++) print "| `" esc(al[j]) "` | " esc(afn[al[j]]) " |"
	for (c = 3; c <= 4; c++) {
		x = substr("abcd", c, 1)
		print ""
		print (x == "c" ? "### Class c: read-only state (odi show, metrics)" : "### Class d: out of scope, with the reason")
		print ""
		print "| Device | Source | Reason | Functions |"
		print "|---|---|---|---|"
		ng = 0
		for (i = 1; i <= r; i++) if (cl[i] == x) {
			g = dev[i] SUBSEP src[i] SUBSEP note[i]
			if (!((x, g) in gseen)) { gseen[x, g] = 1; gl[++ng] = g }
			gid[x, g] = gid[x, g] (gid[x, g] == "" ? "" : ", ") id[i]
		}
		for (j = 1; j <= ng; j++) {
			split(gl[j], p, SUBSEP)
			print "| " p[1] " | " esc(p[2]) " | " esc(p[3]) " | " esc(gid[x, gl[j]]) " |"
		}
	}
}
' "$TSV" >"$T/gen.md"

BEGIN_MARK='<!-- coverage:begin (generated from fw/odi/coverage.tsv by fw/odi/tests/coverage.sh --write-doc; do not edit) -->'
END_MARK='<!-- coverage:end -->'
if ! grep -qxF "$BEGIN_MARK" "$DOC" || ! grep -qxF "$END_MARK" "$DOC"; then
	echo "FAIL: $DOC lacks the coverage markers" >&2
	exit 1
fi
awk -v b="$BEGIN_MARK" -v e="$END_MARK" -v g="$T/gen.md" '
	$0 == b { print; while ((getline l < g) > 0) print l; skip = 1; next }
	$0 == e { skip = 0 }
	!skip
' "$DOC" >"$T/doc.md"
if [ "$WRITE" = "--write-doc" ]; then
	cat "$T/doc.md" >"$DOC"
	echo "coverage: wrote $DOC"
elif ! cmp -s "$T/doc.md" "$DOC"; then
	echo "FAIL: docs/odi-coverage.md is out of date; run sh fw/odi/tests/coverage.sh <odi> --write-doc" >&2
	diff "$DOC" "$T/doc.md" | head -20 >&2
	exit 1
fi
echo "coverage: $(awk '!/^#/{n++} END{print n-1}' "$TSV") rows ok, $(wc -l <"$T/reg") registry keys covered"
