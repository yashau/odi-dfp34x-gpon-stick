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
#                      changed, /proc/omci, new kernel lines). A window
#                      starts a file of the ring of its own and ends early
#                      at WCAP bytes;
#                    - on each change to O5, the O5 capture into
#                      pon-<n>.log: at once, 10 s and 30 s later,
#                      /proc/omci/devMode and l2 (the OLT's rules; each
#                      in full when it changed since it was last
#                      printed, omci_o5); the whole state (odi
#                      debug-probe pon: switch VLANs, PVIDs, ingress
#                      filtering, ACLs, meters and storm control, RG's
#                      VLANs, interfaces, ACLs, meters and storm control,
#                      br0's MAC in the L2 table and whether eth0.2 is
#                      in br0; brctl showmacs br0; eth0, eth0.2 and br0's
#                      MAC, flags and counters; ARP), whole the boot's
#                      first time and after that as what changed since;
#                      the kernel log at once and 10 s later, without
#                      OMCI's floods or RG's failed share meter reads
#                      (kmsg_o5); and one line of counters every 1 s for
#                      20 s (odi
#                      debug-probe counters: eth0.2 and br0 rx/tx, the
#                      LAN and CPU ports' in/out/drops, ICMP echoes in
#                      and replies out; br0's port count, and whether
#                      eth0.2 is a bridge port and PROMISC);
#                    - outside fast windows, a snapshot into snap-<n>.log
#                      every 10 s for 180 s, then every 60 s: interface
#                      counters, the watchdog, memory totals, pids, the
#                      PON state, MIB counters and every process's
#                      resident memory (every 60 s), what changed in the
#                      links, addresses, bridge, storm control, VLANs and
#                      RG, new kernel lines.
#                    - once the host link is up (odi debug-probe state's
#                      "host up" line; noted in boot-<n>.log, with a
#                      snapshot at once), the regular snapshots go to
#                      link-<n>.log and add the kernel's network path:
#                      eth0, eth0.2 and br0's MAC, flags and counters,
#                      the IP/ICMP/UDP counters, and when they changed,
#                      routes, ARP, the rp_filter/arp_* sysctls and
#                      /proc/rtl8686gmac. If the total leaves link-<n>.log
#                      no room, the snapshot goes to snap-<n>.log.
#   debug.sh note <text...>   one stamped line into boot-<n>.log (held in
#                    RAM until odi init has opened it)
#   debug.sh run <program> [args...]   inittab's respawn lines: a line
#                    saying it starts, then exec
#
# Every append goes through `odi debug-log`, which fsyncs it and keeps
# the caps (fw/odi/src/dbg.h): 88 KiB in all; per boot 16 KiB of boot log
# and 20 KiB of O5 capture (their first bytes), and three rings of 16 KiB
# that keep their newest bytes (snap, fast and link: <kind>-<n>.log.1,
# then <kind>-<n>.log); the boot log's, link-<n>.log's and pon-<n>.log's
# room is kept from the others; and the 64 KiB
# free-space margin. The DEBUG_* variables below exist for the host test
# (fw/scripts/test-debug.sh).
export PATH="${DEBUG_PATH:-/bin:/sbin:/usr/bin:/usr/sbin:/etc/scripts}"
ODI=${ODI:-/bin/odi}
P=${DEBUG_PROC:-/proc}
SYS=${DEBUG_SYS:-/sys}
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
# a window's bytes at most (the fast ring is 16 KiB, two files of 8 KiB;
# dbg.h)
WCAP=${DEBUG_WCAP:-7168}
PON_COUNT=${DEBUG_PON_COUNT:-20} # s of 1 s counters after a change to O5
PON_DUMPS="0 10 30"           # s after a change to O5: the whole state
KMSG_DUMPS="0 10"             # the dumps that add the filtered kernel log
KMSG_LINES=12                 # its lines at most (kmsg_o5)
KMSG_COLS=120                 # and each line's bytes
KMSG=${DEBUG_KMSG:-/dev/kmsg}
OMCI_O5="devMode l2"          # /proc/omci in the O5 capture (omci_o5)
OMCI_LINES=150                # each one's lines at most
# RG's line for a failed share meter read: a burst of them per read of a
# meter it lacks; kept out of the kernel log lines
SHM=RT_ERR_RG_SHAREMETER_GET_FAILED
OMCI="devMode wanInfo veip l2 uniQos macFilter"
SNMP="Ip:InReceives Ip:InHdrErrors Ip:InAddrErrors Ip:InDiscards Ip:InDelivers \
Ip:OutRequests Icmp:InMsgs Icmp:InEchos Icmp:OutMsgs Icmp:OutEchoReps Udp:InDatagrams \
Udp:NoPorts Udp:InErrors Udp:OutDatagrams"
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
	for f in "$D"/boot-*.log "$D"/snap-*.log "$D"/fast-*.log "$D"/link-*.log "$D"/pon-*.log \
		"$D"/snap-*.log.1 "$D"/fast-*.log.1 "$D"/link-*.log.1; do
		[ -f "$f" ] || continue
		case ${f##*/} in *-"$1".log | *-"$1".log.1) continue ;; esac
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
# They all print to the kernel log as well: kmsg_new picks that up.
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
# is not what is in question). New is what follows the last line the
# previous call saw: once OMCI's floods fill the kernel's ring, its line
# count stays put while the lines move on, so a count cannot tell. That
# line gone from the ring: the last 20, said to be after a wrap.
kmsg_new() { # <first: 1 or 0>
	dmesg > "$TMPF.dmesg.all" 2>/dev/null || { rm -f "$TMPF.dmesg.all"; return 0; }
	# without RG's failed share meter reads and omci_o5's markers
	grep -v -e "$SHM" -e 'odi-debug: omci ' "$TMPF.dmesg.all" > "$TMPF.dmesg"
	rm -f "$TMPF.dmesg.all"
	if [ "$1" = 1 ]; then
		grep -iE 'error|fail|warn|oops|panic|watchdog|wdt|unable|eth|link|rg|odi|omci' "$TMPF.dmesg" |
			tail -n 40 | sed 's/^/kmsg /'
	elif [ -s "$TMPF.klast" ]; then
		awk 'FILENAME == ARGV[1] { last = $0; next }
			{ l[++n] = $0; if ($0 == last) at = n }
			END {
				if (at) { from = at + 1; tag = "kmsg " }
				else { from = n - 19; tag = "kmsg (ring wrapped) " }
				if (from < n - 39) from = n - 39
				if (from < 1) from = 1
				for (i = from; i <= n; i++) print tag l[i]
			}' "$TMPF.klast" "$TMPF.dmesg"
	else
		tail -n 40 "$TMPF.dmesg" | sed 's/^/kmsg /'
	fi
	tail -n 1 "$TMPF.dmesg" > "$TMPF.klast"
	rm -f "$TMPF.dmesg"
}

# The kernel log in the O5 capture (at +0 and +10 s, before OMCI's
# floods push it out of the kernel's ring): without the floods (wanif[]
# lines and pf_rg's rule dumps) and RG's failed share meter reads (only
# counted), only the lines about the bridge, eth0, ports and RG; the last
# KMSG_LINES, each cut at KMSG_COLS.
kmsg_o5() {
	echo "-- kmsg (bridge, eth0, ports, rg; last $KMSG_LINES):"
	dmesg > "$TMPF.k5" 2>/dev/null
	grep -v "$SHM" "$TMPF.k5" |
		grep -vE 'wanif\[|UNI (ports|action)|(TagVID|TagPri|IntrPri|S Bit|C Bit|TOS/TC/GEMIDX|EtherType): |stream action|====|####|Application ID|usCf\[|cfArrIdx|gem flow|odi-debug: omci' |
		grep -E 'br0:|eth0|port|entering|[Rr][Gg]' | tail -n "$KMSG_LINES" |
		cut -c 1-"$KMSG_COLS" | sed 's/^/kmsg /'
	n=$(grep -c "$SHM" "$TMPF.k5")
	[ "$n" = 0 ] || echo "kmsg: $n $SHM lines in the ring, left out"
	rm -f "$TMPF.k5"
}

# /proc/omci/devMode and l2 for the O5 capture. omcidrv answers a read
# of either with nothing and printk()s the answer instead
# (devMode_read_proc; l2Serv_read_proc calls pf_rg's
# omcidrv_wrapper_dumpL2Serv), so each read goes between two marker lines
# written to the kernel log, and what came between them is read back with
# dmesg (without its timestamps). Each in full when it differs from the
# last one printed this boot, else a line saying since when it is the
# same: the OLT's rules are what is wanted, and pon-<n>.log has 20 KiB.
omci_o5() { # <uptime>
	for f in $OMCI_O5; do
		if [ ! -e "$P/omci/$f" ]; then
			echo "-- omci $f: none"
			continue
		fi
		tag="odi-debug: omci $f at $1"
		echo "<6>$tag begin" >> "$KMSG" 2>/dev/null
		head -c 4096 "$P/omci/$f" > "$TMPF.o.read" 2>&1
		echo "<6>$tag end" >> "$KMSG" 2>/dev/null
		dmesg 2>/dev/null | awk -v b="$tag begin" -v e="$tag end" -v shm="$SHM" '
			index($0, b) { on = 1; seen = 1; next }
			index($0, e) { on = 0; next }
			on && !index($0, shm) { sub(/^<[0-9]>/, ""); sub(/^\[ *[0-9.]*\] ?/, ""); print }
			END { if (!seen) print "(its kernel log lines are gone from the ring)" }' > "$TMPF.o.log"
		cat "$TMPF.o.read" "$TMPF.o.log" |
			awk -v max="$OMCI_LINES" 'NR <= max { print } END { if (NR > max) print "(" NR - max " more lines)" }' |
			cut -c 1-"$KMSG_COLS" > "$TMPF.o.$f.new"
		if [ -f "$TMPF.o.$f" ] && cmp -s "$TMPF.o.$f.new" "$TMPF.o.$f"; then
			echo "-- omci $f: the same as at $(cat "$TMPF.o.$f.at")"
		else
			echo "-- omci $f:"
			cat "$TMPF.o.$f.new"
			mv "$TMPF.o.$f.new" "$TMPF.o.$f"
			echo "$1" > "$TMPF.o.$f.at"
		fi
		rm -f "$TMPF.o.$f.new" "$TMPF.o.read" "$TMPF.o.log"
	done
}

# br0's ports and eth0.2's part in them, for the 1 s counter lines: how
# many ports br0 has, whether eth0.2 is one (its brport) and its PROMISC
# flag (0x100, which a bridge port has). Names of their own: the
# caller's n is the boot number.
brstate() {
	bs_n=0
	for bs_f in "$SYS"/class/net/br0/brif/*; do [ -e "$bs_f" ] && bs_n=$((bs_n + 1)); done
	if [ -d "$SYS/class/net/eth0.2/brport" ]; then bs_b=yes; else bs_b=no; fi
	bs_fl=$(cat "$SYS/class/net/eth0.2/flags" 2>/dev/null)
	case $bs_fl in
	0x[0-9a-fA-F]*) if [ $((bs_fl & 0x100)) != 0 ]; then bs_p=yes; else bs_p=no; fi ;;
	*) bs_p='?' ;;
	esac
	echo "br0 ports=$bs_n eth0.2 brport=$bs_b promisc=$bs_p"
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

# The kernel's view of the management path, after the host link came
# up. Every snapshot: per device MAC, flags and counters (sysfs; 2.6.30
# has no rx_otherhost), and the IP, ICMP and UDP counters of
# /proc/net/snmp.
netpath() {
	# (names of their own: the caller's s and st are its loop's)
	for d in eth0 eth0.2 br0; do
		dv=$SYS/class/net/$d
		[ -d "$dv" ] || { echo "path $d: none"; continue; }
		ds=$dv/statistics
		echo "path $d mac=$(cat "$dv/address" 2>/dev/null) flags=$(cat "$dv/flags" 2>/dev/null)" \
			"rx=$(cat "$ds/rx_packets" 2>/dev/null) rxdrop=$(cat "$ds/rx_dropped" 2>/dev/null)" \
			"tx=$(cat "$ds/tx_packets" 2>/dev/null) txdrop=$(cat "$ds/tx_dropped" 2>/dev/null)" \
			"txerr=$(cat "$ds/tx_errors" 2>/dev/null)"
	done
	# /proc/net/snmp: a header line, then a value line, per protocol
	awk -v want="$SNMP" 'BEGIN { n = split(want, w, " "); for (i = 1; i <= n; i++) ok[w[i]] = 1 }
		!($1 in seen) { seen[$1] = 1; for (i = 2; i <= NF; i++) h[$1, i] = $i; next }
		{ l = ""; for (i = 2; i <= NF; i++) if (($1 h[$1, i]) in ok) l = l " " h[$1, i] "=" $i
			if (l != "") print "snmp " substr($1, 1, length($1) - 1) l }' "$P/net/snmp" 2>/dev/null
}

# What changes rarely on that path: printed when it differs from the last
# post-link snapshot.
netstate() {
	ip route 2>&1
	sed 1d "$P/net/arp" 2>/dev/null | sed 's/^/arp /'
	for d in all br0 eth0.2; do
		l="sysctl $d"
		for k in rp_filter arp_ignore arp_filter accept_local; do
			l="$l $k=$(cat "$P/sys/net/ipv4/conf/$d/$k" 2>/dev/null || echo -)"
		done
		echo "$l"
	done
	if [ -d "$P/rtl8686gmac" ]; then
		l="rtl8686gmac:"
		for f in "$P"/rtl8686gmac/*; do [ -e "$f" ] && l="$l ${f##*/}"; done
		echo "$l"
		echo "dev_port_mapping: $(head -c 256 "$P/rtl8686gmac/dev_port_mapping" 2>/dev/null | tr '\n' ' ')"
	fi
}

netchanged() { # <first: 1 or 0>
	netstate > "$TMPF.net.new"
	if [ "$1" = 1 ] || ! cmp -s "$TMPF.net.new" "$TMPF.net"; then
		echo "-- path changed:"
		cat "$TMPF.net.new"
	fi
	mv "$TMPF.net.new" "$TMPF.net"
}

# A regular snapshot, into snap-<n>.log (link-<n>.log once the host link
# is up).
regular() { # <uptime> <s> <first: 1 or 0> <pon state line> <link: 0, 1 first, 2>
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
	# the whole state at the start and when the host link came up
	if [ "$3" = 1 ] || [ "$5" = 1 ]; then changed 1; else changed 0; fi
	if [ "$3" = 1 ] || { [ "$2" -ge "$FAST_END" ] && [ ! -f "$TMPF.late" ]; }; then
		[ "$3" = 1 ] || : > "$TMPF.late"
		echo "-- ifconfig -a:"
		ifconfig -a 2>&1
	fi
	kmsg_new "$3"
	if [ "$5" != 0 ]; then
		netpath
		if [ "$5" = 1 ]; then netchanged 1; else netchanged 0; fi
	fi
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

# The O5 capture's state dump, into pon-<n>.log.
pondump() { # <uptime> <s since O5> <pon state line>
	echo "== [$1] pon dump +$2 s"
	echo "$3"
	"$ODI" debug-probe pon 2>&1
	echo "-- brctl showmacs br0:"
	brctl showmacs br0 2>&1
	netpath
	sed 1d "$P/net/arp" 2>/dev/null | sed 's/^/arp /'
}

# A later dump against the first: the lines of the first one that are
# gone ("- ") and the new ones ("+ "), each in its dump's order, after
# the header and PON state lines (the caller's).
pondiff() { # <first dump> <this dump>
	echo "-- changed since the first dump:"
	awk 'FILENAME == ARGV[1] { if (FNR > 2) o[$0] = 1; next } FNR > 2 && !($0 in o) { print "- " $0 }' "$2" "$1"
	awk 'FILENAME == ARGV[1] { if (FNR > 2) o[$0] = 1; next } FNR > 2 && !($0 in o) { print "+ " $0 }' "$1" "$2"
}

# The O5 capture, each 1 s tick: the counters for PON_COUNT s, the dumps
# when due. pon_at is when O5 came (empty: no capture running), pon_due
# the dumps still to come.
ponwork() { # <uptime> <s> <pon state line>
	k=$(($2 - pon_at))
	if [ "$k" -le "$PON_COUNT" ]; then
		echo "[$1] +$k $("$ODI" debug-probe counters 2>&1) $(brstate)" |
			"$ODI" debug-log pon > /dev/null 2>&1
	fi
	pon_d=${pon_due%% *}
	if [ -n "$pon_d" ] && [ "$k" -ge "$pon_d" ]; then
		pondump "$1" "$k" "$3" > "$TMPF.pon" 2>&1
		{
			sed -n 1,2p "$TMPF.pon"
			omci_o5 "$1"
			# the boot's first dump whole; every later one (+10 s,
			# +30 s, a later O5's) as what changed since, so they
			# fit pon-<n>.log's cap
			if [ ! -f "$TMPF.pon0" ]; then
				cp "$TMPF.pon" "$TMPF.pon0"
				sed 1,2d "$TMPF.pon"
			else
				pondiff "$TMPF.pon0" "$TMPF.pon"
			fi
			case " $KMSG_DUMPS " in *" $pon_d "*) kmsg_o5 ;; esac
		} > "$TMPF.pond" 2>&1
		"$ODI" debug-log pon < "$TMPF.pond" > /dev/null 2>&1
		rm -f "$TMPF.pond"
		case $pon_due in *' '*) pon_due=${pon_due#* } ;; *) pon_due='' ;; esac
	fi
	if [ -z "$pon_due" ] && [ "$k" -ge "$PON_COUNT" ]; then pon_at=''; fi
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
	first=1 prev='' next=0 from=0 until=-1 link=0 wbytes=0 fresh=0 pon_at='' pon_due=''
	while :; do
		t=$(up)
		s=${t%.*}
		"$ODI" debug-probe state > "$TMPF.st" 2>&1
		st=$(head -n 1 "$TMPF.st")
		host=$(sed -n 2p "$TMPF.st")
		o=$(echo "$st" | cut -d' ' -f2)
		if [ "$link" = 0 ] && [ "${host%% *}" = host ] && [ "$(echo "$host" | cut -d' ' -f2)" = up ]; then
			note "debug.sh: $host: snapshots into link-$n.log from now"
			link=1 next=0
		fi
		if [ -z "$prev" ]; then
			note "pon: $st"
		elif [ "$o" != "$prev" ]; then
			note "pon: $prev -> $o: $st; 1 s snapshots for $WINDOW s"
			# a window takes at most half the ring: it starts a file
			# of its own (--fresh), so it never turns the ring over
			# onto its own start. A change during a window carries
			# it on instead. O5's whole state is pon-<n>.log's.
			if [ "$s" -gt "$until" ]; then
				from=$s wbytes=0 fresh=1
			fi
			until=$((s + WINDOW))
		fi
		if [ "$o" = O5 ] && [ "$o" != "$prev" ]; then
			note "debug.sh: O5: into pon-$n.log /proc/omci devMode and l2 and the state now, 10 s and 30 s later (the state whole the boot's first time, else what changed), the kernel log now and 10 s later, counters every 1 s for $PON_COUNT s"
			pon_at=$s pon_due=$PON_DUMPS
		fi
		prev=$o
		[ -z "$pon_at" ] || ponwork "$t" "$s" "$st"
		if [ "$s" -le "$until" ]; then
			fast "$t" $((s - from)) "$st" > "$TMPF.out" 2>&1
			b=$(wc -c < "$TMPF.out")
			if [ $((wbytes + b)) -gt "$WCAP" ]; then
				note "debug.sh: fast window ends at +$((s - from)) s: $wbytes bytes, $WCAP at most"
				until=-1
			else
				if [ "$fresh" = 1 ]; then
					"$ODI" debug-log --fresh fast < "$TMPF.out" > /dev/null 2>&1
				else
					"$ODI" debug-log fast < "$TMPF.out" > /dev/null 2>&1
				fi
				fresh=0 wbytes=$((wbytes + b))
			fi
		elif [ "$s" -ge "$next" ]; then
			regular "$t" "$s" "$first" "$st" "$link" > "$TMPF.out" 2>&1
			if [ "$link" = 0 ] || ! "$ODI" debug-log link < "$TMPF.out" > /dev/null 2>&1; then
				"$ODI" debug-log snap < "$TMPF.out" > /dev/null 2>&1
			fi
			first=0
			[ "$link" = 0 ] || link=2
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
