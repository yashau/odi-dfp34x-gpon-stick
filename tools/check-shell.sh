#!/bin/sh
# Syntax-check (sh -n, or bash -n for bash scripts) and shellcheck every shell
# script tracked in the repo: *.sh files and files with a sh/ash/bash shebang.
# Also checks that every repo script the docs run directly by path (a line in
# README.md, AGENTS.md, fw/README.md or docs/*.md that starts with
# fw/...sh or tools/...sh, optionally after `$ `, `timeout N ` or
# `(cd DIR && `) is mode 755 in the git index and has a #! line. Rule: a
# script the docs run by path is executable; otherwise the docs say `sh <script>`.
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
# Scripts the docs run directly must be executable, or the reader gets
# "Permission denied" (exit 126).
# shellcheck disable=SC2016 # a sed program
run=$(git ls-files -z -- README.md AGENTS.md fw/README.md 'docs/*.md' | xargs -0 sed -nE \
	's,^[[:space:]]*(\$ )?(timeout [0-9]+ )?(\(cd [^&]*&& )?(\./)?((fw|tools)/[A-Za-z0-9_./-]*\.sh)([[:space:])]|$).*,\5,p' |
	LC_ALL=C sort -u)
for f in $run; do
	mode=$(git ls-files -s -- "$f" | cut -d' ' -f1)
	if [ -z "$mode" ]; then
		echo "check-shell: docs run $f, which is not tracked" >&2; status=1
	elif [ "$mode" != 100755 ]; then
		echo "check-shell: docs run $f directly but it is mode $mode, not 100755 (git update-index --chmod=+x $f)" >&2; status=1
	elif ! head -n 1 "$f" | grep -q '^#!'; then
		echo "check-shell: docs run $f directly but it has no #! line" >&2; status=1
	fi
done
# shellcheck disable=SC2086 # one word per file; the repo has no spaces in script names
shellcheck $list || status=1
[ $status -eq 0 ] && echo "check-shell: $(echo "$list" | wc -l) scripts ok"
exit $status
