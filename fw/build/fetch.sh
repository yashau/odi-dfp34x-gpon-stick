#!/bin/sh
# Download pinned sources and check their sha256.
#
#   fetch.sh <sources-file> <dest-dir> [<file> ...]
#
# <sources-file> lines: <file> <sha256> <url> [<mirror> ...]; '#' starts a comment.
# With no <file>, fetches every entry. A file already in <dest-dir> with the
# right hash is kept. Each URL is tried in turn; a download whose hash differs
# is deleted and the script fails.
set -eu

[ $# -ge 2 ] || { echo "usage: $0 <sources-file> <dest-dir> [<file> ...]" >&2; exit 2; }
LIST=$1; DEST=$2; shift 2
mkdir -p "$DEST"

fetch_one() { # <file> <sha256> <url>...
	f=$1; want=$2; shift 2
	if [ -f "$DEST/$f" ] && echo "$want  $DEST/$f" | sha256sum -c --status; then
		echo "fetch: $f (cached)"
		return 0
	fi
	# Fail over fast: one attempt per source (10 s to connect, abort below
	# 1 KB/s for 30 s), then the next source; the whole list at most twice.
	for pass in 1 2; do
		[ "$pass" -eq 1 ] || sleep 5
		for url in "$@"; do
			rm -f "$DEST/$f.part"
			if curl -fsSL --connect-timeout 10 --speed-limit 1024 --speed-time 30 \
				-o "$DEST/$f.part" "$url"; then
				got=$(sha256sum "$DEST/$f.part" | cut -d' ' -f1)
				if [ "$got" = "$want" ]; then
					mv "$DEST/$f.part" "$DEST/$f"
					echo "fetch: $f (sha256 ok)"
					return 0
				fi
				rm -f "$DEST/$f.part"
				echo "fetch: $f from $url: sha256 $got, expected $want" >&2
				return 1
			fi
			echo "fetch: $f: $url failed (pass $pass), trying the next source" >&2
		done
	done
	rm -f "$DEST/$f.part"
	echo "fetch: $f: no source worked" >&2
	return 1
}

found=0
while read -r name sum urls; do
	case $name in '' | '#'*) continue ;; esac
	if [ $# -gt 0 ]; then
		want=0
		for n in "$@"; do [ "$n" = "$name" ] && want=1; done
		[ $want -eq 1 ] || continue
	fi
	found=$((found + 1))
	# shellcheck disable=SC2086 # $urls is a space-separated list of URLs
	fetch_one "$name" "$sum" $urls
done < "$LIST"

[ $# -eq 0 ] || [ "$found" -eq $# ] || { echo "fetch: not all of '$*' are in $LIST" >&2; exit 1; }
