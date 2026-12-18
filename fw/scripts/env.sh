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

# Whether a version has the form fw/build.sh stamps when ODI_VERSION is not
# given: <fw/VERSION>+g<12 hex digits of the commit>, .dirty appended for a
# dirty tree, or <fw/VERSION>+unknown without git; -debug after
# <fw/VERSION> in a debug build (ODI_DEBUG=1). ODI_VERSION_FROM (git,
# nogit or env) says how build.sh got it; any other version is accepted.
# Its variables are prefixed: the scripts sourcing this share its scope.
version_format_ok() { # <version>
	_vf_base=$(sed 's/\./\\./g' "$FW/VERSION")
	[ "${ODI_DEBUG:-}" != 1 ] || _vf_base=$_vf_base-debug
	case ${ODI_VERSION_FROM:-env} in
	git) _vf_re="$_vf_base\+g[0-9a-f]{12}(\.dirty)?" ;;
	nogit) _vf_re="$_vf_base\+unknown" ;;
	*) return 0 ;;
	esac
	printf '%s\n' "$1" | grep -qxE "$_vf_re"
}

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

# Whether a dropbearmulti allocates PTYs the BSD way, the only kind the
# stick's kernel has (fw/scripts/build-dropbear.sh, --disable-openpty): it
# has sshpty.c's /dev/pty%c%c scan, and nothing of openpty(), /dev/ptmx
# (musl's openpty and posix_openpt) or /dev/ptc. Prints what is wrong.
dropbear_pty_check() { # <dropbearmulti>
	_dp_ok=0
	grep -qaF '/dev/pty%c%c' "$1" ||
		{ echo "dropbear: $1 has no BSD PTY scan (/dev/pty%c%c)" >&2; _dp_ok=1; }
	for _dp_s in ptmx /dev/ptc openpty; do
		if grep -qaF "$_dp_s" "$1"; then
			echo "dropbear: $1 has '$_dp_s': UNIX98 PTYs, which the stick's kernel lacks" >&2
			_dp_ok=1
		fi
	done
	return $_dp_ok
}
