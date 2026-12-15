#!/bin/sh
# Stand-in for odi-host that runs it under Valgrind memcheck, for the shell
# suites (make test-valgrind). Each run's report goes to its own file in
# $VG_LOG, so the suites see odi's output unchanged. odi looks at argv[0]
# (nv, flash), so Valgrind runs a link named like this script's own name.
#
#   VG='valgrind <options>' VG_ODI=<odi-host> VG_LOG=<dir> sh tests/cli.sh tests/valgrind.sh
set -eu

bin=$VG_LOG/bin/$(basename "$0")
[ -e "$bin" ] || { mkdir -p "$VG_LOG/bin"; ln -sf "$VG_ODI" "$bin"; }
vg=$VG
# FAKE_CRASH makes odi die half-way (_exit) on purpose, holding whatever it
# had open: still check every fd use, but don't count what is open at exit.
[ -z "${FAKE_CRASH:-}" ] || vg=$(printf '%s\n' "$VG" | sed 's/--track-fds=yes/--track-fds=bad/')
# shellcheck disable=SC2086 # VG is a command line
exec $vg --log-file="$VG_LOG/vg.%p" "$bin" "$@"
