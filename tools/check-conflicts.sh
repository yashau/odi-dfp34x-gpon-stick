#!/bin/sh
# Fail on merge-conflict markers left in tracked text files: a line starting
# `<<<<<<<`, `|||||||` (diff3) or `>>>>>>>` followed by a space or the end
# of the line, and a bare `=======` line between such markers. Binary files
# are skipped (git grep -I). CI's lint job runs it.
#
#   tools/check-conflicts.sh    (from anywhere in the repo)
set -eu

cd "$(git rev-parse --show-toplevel)"

files=$(git grep -lIE '^(<{7}|\|{7}|>{7})( |$)' || true)
[ -n "$files" ] || exit 0

# shellcheck disable=SC2016 # an awk program
# shellcheck disable=SC2086 # one word per file; tracked paths have no spaces
awk '
	FNR == 1 { open = 0 }
	/^(<<<<<<<|\|\|\|\|\|\|\||>>>>>>>)( |$)/ || (open && /^=======$/) {
		printf "check-conflicts: %s:%d: %s\n", FILENAME, FNR, $0
		bad = 1
	}
	/^<<<<<<<( |$)/ { open = 1 }
	/^>>>>>>>( |$)/ { open = 0 }
	END { exit bad }
' $files >&2 || { echo "check-conflicts: merge-conflict markers found; resolve them" >&2; exit 1; }
