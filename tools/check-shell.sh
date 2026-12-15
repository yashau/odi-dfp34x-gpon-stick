#!/bin/sh
# Syntax-check (sh -n, or bash -n for bash scripts) and shellcheck every shell
# script tracked in the repo: *.sh files and files with a sh/ash/bash shebang.
#
#   tools/check-shell.sh        (from anywhere in the repo; needs shellcheck)
set -eu

cd "$(git rev-parse --show-toplevel)"

# shellcheck disable=SC2016 # an awk program
list=$(git ls-files -z | xargs -0 awk '
	FNR == 1 {
		if (FILENAME ~ /\.sh$/ || $0 ~ /^#!.*[\/ ](sh|ash|bash)([ \t]|$)/) print FILENAME
		nextfile
	}')
[ -n "$list" ] || { echo "check-shell: no scripts found" >&2; exit 1; }

status=0
for f in $list; do
	if head -n 1 "$f" | grep -q bash; then sh=bash; else sh="sh"; fi
	$sh -n "$f" || { echo "check-shell: $f: $sh -n failed" >&2; status=1; }
done
# shellcheck disable=SC2086 # one word per file; the repo has no spaces in script names
shellcheck $list || status=1
[ $status -eq 0 ] && echo "check-shell: $(echo "$list" | wc -l) scripts ok"
exit $status
