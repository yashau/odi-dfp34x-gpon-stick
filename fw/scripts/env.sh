# Shared settings for the build scripts that run in the builder container.
# Sourced, not run.
# shellcheck shell=sh disable=SC2034 # the variables are used by the scripts sourcing this

T=mips-linux-muslsf
FW=${FW:-/repo/fw}            # the repo's fw/ (mounted read-only)
OUT=${OUT:-/out}              # results
DL=${DL:-/dl}                 # download cache
WORK=${WORK:-/var/tmp/fw-work} # scratch inside the container

# Realtek RLX core: MIPS-I, soft-float. The toolchain already never emits
# lwl/lwr/swl/swr; -fno-expensive-optimizations is kept as well, as the
# setting dropbear was first proven with on the stick.
RLX_CFLAGS="-march=mips1 -msoft-float -fno-expensive-optimizations"

# Version of a package from fw/sources: src_version busybox -> 1.38.0
src_version() {
	sed -n "s/^$1-\\([0-9][0-9.]*\\)\\.tar\\.[a-z0-9]* .*/\\1/p" "$FW/sources"
}

# Fetch, check and unpack a package into $WORK; prints the source directory.
src_unpack() { # <name> <version>
	f=$(sed -n "s/^\\($1-$2\\.tar\\.[a-z0-9]*\\) .*/\\1/p" "$FW/sources")
	sh "$FW/build/fetch.sh" "$FW/sources" "$DL" "$f" >&2
	mkdir -p "$WORK"
	rm -rf "${WORK:?}/$1-$2"
	tar xf "$DL/$f" -C "$WORK"
	echo "$WORK/$1-$2"
}

# Compiler warnings in a build log, one line per distinct warning with a count.
warn_summary() { # <log>
	n=$(grep -c ' warning: ' "$1" || true)
	[ "$n" -gt 0 ] || return 0
	echo "$n compiler warnings:" >&2
	grep ' warning: ' "$1" | sed 's/:[0-9]*:[0-9]*: warning: /: /' | sort | uniq -c | sort -rn >&2
}
