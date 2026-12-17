#!/bin/sh
# The debug image's boot snapshots and breadcrumbs (docs/first-flash.md,
# "Debug image"); only in an image built with ODI_DEBUG=1, which also
# puts in the rcS and inittab that call it. odi init numbers the boot and
# writes boot-<n>.log itself (fw/odi/src/dbg.h); this adds the rest:
#
#   debug.sh snap    rcS starts it in the background before odi init.
#                    Waits for odi init to open the log, gzips the
#                    previous boots' files, then until 30 min after boot:
#                    - every 1 s, reads the GPON state (odi debug-probe
#                      state); a change of O-state goes into boot-<n>.log
#                      and starts a fast window: a snapshot every 1 s for
#                      30 s into fast-<n>.log (counters, LAN and CPU MIB
#                      counters, the daemon's management-trap lines, what
#                      changed, /proc/omci, new kernel lines);
#                    - outside fast windows, a snapshot into snap-<n>.log
#                      every 10 s for 180 s, then every 60 s: interface
#                      counters, the watchdog, memory totals, pids, the
#                      PON state, MIB counters and every process's
#                      resident memory (every 60 s), what changed in the
#                      links, addresses, bridge, storm control, VLANs and
#                      RG, new kernel lines.
#   debug.sh note <text...>   one stamped line into boot-<n>.log (held in
#                    RAM until odi init has opened it)
#   debug.sh run <program> [args...]   inittab's respawn lines: a line
#                    saying it starts, then exec
#
# Every append goes through `odi debug-log`, which fsyncs it and keeps
# the caps (64 KiB in all; per boot 16 KiB of boot log, 16 KiB of regular
# snapshots and 16 KiB of fast ones: fw/odi/src/dbg.h) and the 64 KiB
# free-space margin. The DEBUG_* variables below exist for the host test
# (fw/scripts/test-debug.sh).
export PATH="${DEBUG_PATH:-/bin:/sbin:/usr/bin:/usr/sbin:/etc/scripts}"
ODI=${ODI:-/bin/odi}
P=${DEBUG_PROC:-/proc}
RUN=${DEBUG_RUN:-/var/run/odi}
D=${DEBUG_DIR:-/var/config/odi-debug}
TMPF=${DEBUG_TMP:-/var/tmp}/odi-snap
WAIT=${DEBUG_WAIT:-60}        # s to wait for odi init to open the log
FAST_END=${DEBUG_FAST_END:-180}
FAST=${DEBUG_FAST:-10}
SLOW=${DEBUG_SLOW:-60}
END=${DEBUG_END:-1800}
TICK=${DEBUG_TICK:-1}         # s between GPON state reads
WINDOW=${DEBUG_WINDOW:-30}    # s of 1 s snapshots after an O-state change
OMCI="devMode wanInfo veip l2 uniQos macFilter"
MARGIN_KB=64                  # free space gzip must leave (odi keeps its own)

up() { cut -d' ' -f1 "$P/uptime"; }
note() { "$ODI" debug-log boot "$*" > /dev/null 2>&1; }

# Free KiB in the config partition (df's "Available" column).
free_kb() {
	if [ -n "${DEBUG_FREE_KB:-}" ]; then echo "$DEBUG_FREE_KB"; return; fi
	df -k "$D" 2>/dev/null | awk 'NR == 2 { print $4 + 0 }'
}

# The previous boots' logs, gzipped (stock's BusyBox has no gunzip: copy
# them off and unpack them on a PC). Only while the margin holds with the
# whole file's size to spare: gzip writes the .gz before it deletes the
# original.
compress_old() { # <this boot>
	for f in "$D"/boot-*.log "$D"/snap-*.log "$D"/fast-*.log; do
		[ -f "$f" ] || continue
		case ${f##*/} in "boot-$1.log" | "snap-$1.log" | "fast-$1.log") continue ;; esac
		kb=$(( ($(wc -c < "$f") + 1023) / 1024 ))
		if [ "$(free_kb)" -lt $((MARGIN_KB + kb)) ]; then
			note "debug.sh: ${f##*/} not gzipped: not enough free space"
			continue
		fi
		gzip -f "$f" 2>/dev/null || rm -f "$f.gz"
	done
	sync
}

# One device's counters from /proc/net/dev: rx packets, bytes, errors,
# drops; tx packets, bytes, errors, drops.
netdev() {
	awk -v want="eth0 eth0.2 br0 nas0 pon0" '
		NR > 2 {
			sub(/^ */, ""); split($0, a, ":"); name = a[1]
			if (index(" " want " ", " " name " ") == 0) next
			split(a[2], v, " ")
			printf "net %s rx %s/%sB err %s drop %s tx %s/%sB err %s drop %s\n",
				name, v[2], v[1], v[3], v[4], v[10], v[9], v[11], v[12]
		}' "$P/net/dev"
}

# The same counters on one line, packets and drops only (fast windows).
netdev_short() {
	awk -v want="eth0 eth0.2 br0 nas0 pon0" '
		NR > 2 {
			sub(/^ */, ""); split($0, a, ":"); name = a[1]
			if (index(" " want " ", " " name " ") == 0) next
			split(a[2], v, " ")
			s = s sprintf(" %s %s/%s d%s/%s", name, v[2], v[10], v[4], v[12])
		}
		END { print "net" s }' "$P/net/dev"
}

watchdog() {
	[ -d "$P/watchdog" ] || return 0
	line=watchdog
	for f in "$P"/watchdog/*; do
		[ -f "$f" ] || continue
		v=$(head -c 48 "$f" 2>/dev/null | tr '\n' ' ')
		line="$line ${f##*/}=${v% }"
	done
	echo "$line"
}

# Memory, in kB: one line of /proc/meminfo's totals.
meminfo() {
	awk 'BEGIN { n = split("MemTotal MemFree Buffers Cached Slab SUnreclaim Committed_AS", k, " ")
			for (i = 1; i <= n; i++) want[k[i]] = i }
		{ f = $1; sub(/:$/, "", f); if (f in want) v[want[f]] = f "=" $2 }
		END { s = "mem kB"; for (i = 1; i <= n; i++) if (i in v) s = s " " v[i]; print s }' "$P/meminfo"
}

# The resident memory of every process with one (kernel threads have no
# VmRSS): one line of <name>/<pid>=<kB>.
rss() {
	for f in "$P"/[0-9]*/status; do cat "$f" 2>/dev/null; done |
		awk '/^Name:/ { n = $2 } /^Pid:/ { p = $2 }
			/^VmRSS:/ { s = s " " n "/" p "=" $2 }
			END { print "rss kB" s }'
}

pids() {
	echo "pids odi=$(pidof odi | tr ' ' ,) omci_app=$(pidof omci_app | tr ' ' ,)" \
		"dropbear=$(pidof dropbear | tr ' ' ,)"
}

# What changes rarely: links, addresses, ARP, the bridge, storm control
# and its meters, RG's knobs odi writes. Printed when it differs from the
# last snapshot (regular or fast).
state() {
	"$ODI" debug-probe switch 2>&1 | grep -v '^mib '

	ip -o link 2>&1
	ip -o addr 2>&1
	ip neigh 2>&1
	brctl show 2>&1
	# br0's MAC needs a "local yes" row: Linux 2.6.30's bridge receives
	# unicast only for a port's own MAC (odi init sets it on eth0.2)
	brctl showmacs br0 2>&1
	if [ -d "$P/rg" ]; then
		for k in layer2LookupMissFlood2CPU proc_to_pipe port_range_used_by_ps; do
			echo "rg $k=$(head -c 64 "$P/rg/$k" 2>/dev/null | tr '\n' ' ')"
		done
	else
		echo "rg: no $P/rg"
	fi
}

# The ports' MIB counters (LAN, PON, CPU).
# The ports' counters: <ports> is "lan|pon|cpu" or a part of it.
mib() { "$ODI" debug-probe switch 2>&1 | grep -E "^mib ($1) "; }

# The OMCI driver's /proc/omci entries that exist, at most 1 KiB each.
# Several print to the kernel log instead: kmsg_new picks that up.
omci() {
	for f in $OMCI; do
		[ -e "$P/omci/$f" ] || continue
		echo "-- omci $f:"
		head -c 1024 "$P/omci/$f" 2>&1 | head -n 24
	done
}

# Links, addresses, bridge, storm control, RG: when they changed.
changed() { # <first: 1 or 0>
	state > "$TMPF.state.new"
	if [ "$1" = 1 ] || ! cmp -s "$TMPF.state.new" "$TMPF.state"; then
		echo "-- state changed:"
		cat "$TMPF.state.new"
	fi
	mv "$TMPF.state.new" "$TMPF.state"
}

# New kernel log lines since the last snapshot (at most 40; the first
# snapshot keeps only the lines that look like trouble, the kernel's boot
# is not what is in question).
kmsg_new() { # <first: 1 or 0>
	dmesg > "$TMPF.dmesg" 2>/dev/null || return 0
	total=$(wc -l < "$TMPF.dmesg")
	last=$(cat "$TMPF.lines" 2>/dev/null || echo 0)
	echo "$total" > "$TMPF.lines"
	if [ "$1" = 1 ]; then
		grep -iE 'error|fail|warn|oops|panic|watchdog|wdt|unable|eth|link|rg|odi|omci' "$TMPF.dmesg" |
			tail -n 40 | sed 's/^/kmsg /'
	elif [ "$total" -lt "$last" ]; then
		tail -n 20 "$TMPF.dmesg" | sed 's/^/kmsg (ring wrapped) /'
	elif [ "$total" -gt "$last" ]; then
		tail -n "$((total - last))" "$TMPF.dmesg" | tail -n 40 | sed 's/^/kmsg /'
	fi
	rm -f "$TMPF.dmesg"
}

# odi daemon's management-trap lines (boot.c's trap gone from RG and
# added again) new since the last call, from its log ring; the daemon
# also notes them in boot-<n>.log.
trap_new() {
	"$ODI" log > "$TMPF.log" 2>/dev/null || { rm -f "$TMPF.log"; return 0; }
	grep 'management trap' "$TMPF.log" > "$TMPF.trap"
	total=$(wc -l < "$TMPF.trap")
	last=$(cat "$TMPF.trapn" 2>/dev/null || echo 0)
	echo "$total" > "$TMPF.trapn"
	if [ "$total" -gt "$last" ]; then
		tail -n "$((total - last))" "$TMPF.trap" | tail -n 10 | sed 's/^/daemon /'
	fi
	rm -f "$TMPF.log" "$TMPF.trap"
}

# A regular snapshot, into snap-<n>.log.
regular() { # <uptime> <s> <first: 1 or 0> <pon state line>
	echo "== [$1] snapshot"
	echo "$4"
	netdev
	watchdog
	meminfo
	pids
	# every process's memory and every port's counters every 60 s (the
	# fast window has the LAN and CPU counters each second)
	last=$(cat "$TMPF.rss" 2>/dev/null || echo -60)
	if [ $(($2 - last)) -ge 60 ]; then
		echo "$2" > "$TMPF.rss"
		mib 'lan|pon|cpu'
		rss
	fi
	changed "$3"
	if [ "$3" = 1 ] || { [ "$2" -ge "$FAST_END" ] && [ ! -f "$TMPF.late" ]; }; then
		[ "$3" = 1 ] || : > "$TMPF.late"
		echo "-- ifconfig -a:"
		ifconfig -a 2>&1
	fi
	kmsg_new "$3"
}

# A fast-window snapshot, into fast-<n>.log. /proc/omci for the first
# 10 s and then every 10 s (each read also floods the kernel log).
fast() { # <uptime> <s since the change> <pon state line>
	echo "== [$1] fast +$2 s"
	echo "$3"
	netdev_short
	mib 'lan|cpu'
	# the whole state at the start of the window, then what changed
	if [ "$2" = 0 ]; then changed 1; else changed 0; fi
	if [ "$2" -le 10 ] || [ $(($2 % 10)) = 0 ]; then omci; fi
	trap_new
	kmsg_new 0
}

snap() {
	i=0
	while [ ! -s "$RUN/debug-boot" ]; do
		[ "$i" -lt "$WAIT" ] || exit 0
		sleep 1
		i=$((i + 1))
	done
	n=$(cat "$RUN/debug-boot")
	[ "$n" != 0 ] || exit 0  # no log this boot
	note "debug.sh: snapshots start (boot $n)"
	compress_old "$n"
	rm -f "$TMPF".*
	first=1 prev='' next=0 from=0 until=-1
	while :; do
		t=$(up)
		s=${t%.*}
		st=$("$ODI" debug-probe state 2>&1 | head -n 1)
		o=$(echo "$st" | cut -d' ' -f2)
		if [ -z "$prev" ]; then
			note "pon: $st"
		elif [ "$o" != "$prev" ]; then
			note "pon: $prev -> $o: $st; 1 s snapshots for $WINDOW s"
			from=$s until=$((s + WINDOW))
		fi
		prev=$o
		if [ "$s" -le "$until" ]; then
			fast "$t" $((s - from)) "$st" > "$TMPF.out" 2>&1
			"$ODI" debug-log fast < "$TMPF.out" > /dev/null 2>&1
		elif [ "$s" -ge "$next" ]; then
			regular "$t" "$s" "$first" "$st" > "$TMPF.out" 2>&1
			"$ODI" debug-log snap < "$TMPF.out" > /dev/null 2>&1
			first=0
			if [ "$s" -lt "$FAST_END" ]; then next=$((s + FAST)); else next=$((s + SLOW)); fi
		fi
		[ "$s" -lt "$END" ] || break
		sleep "$TICK"
	done
	note "debug.sh: snapshots end"
	rm -f "$TMPF".*
}

case ${1:-} in
snap) snap ;;
note) shift; note "$@" ;;
run) shift; note "inittab: starts $*"; exec "$@" ;;
*) echo "usage: $0 snap | note <text...> | run <program> [args...]" >&2; exit 2 ;;
esac
