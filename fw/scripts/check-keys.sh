#!/bin/sh
# Check an authorized_keys file before it is baked into an image: dropbear is
# built with ed25519 keys only (fw/dropbear/localoptions.h), so any other key
# type could never log in. Blank lines and comments are allowed; options before
# the key type are allowed.
#   check-keys.sh <authorized_keys>
set -eu

[ $# -eq 1 ] || { echo "usage: $0 <authorized_keys>" >&2; exit 2; }
[ -r "$1" ] || { echo "$1: cannot read" >&2; exit 1; }

awk -v f="$1" '
{ sub(/\r$/, "") }
/^[ \t]*(#|$)/ { next }
{
	n++
	t = ""
	if ($1 ~ /^(ssh-|ecdsa-|sk-)/) t = $1
	else for (i = 2; i <= NF; i++) if ($i ~ /^(ssh-|ecdsa-|sk-)/) { t = $i; break }
	if (t != "ssh-ed25519") {
		printf "%s: line %d: %s key; the image takes ssh-ed25519 keys only " \
			"(dropbear is built without RSA, DSS and ECDSA): make one with " \
			"ssh-keygen -t ed25519\n", f, NR, t == "" ? "not a" : "an " t > "/dev/stderr"
		bad = 1
	}
}
END {
	if (!n) { printf "%s: no keys; nobody could log in\n", f > "/dev/stderr"; bad = 1 }
	exit bad
}' "$1"
