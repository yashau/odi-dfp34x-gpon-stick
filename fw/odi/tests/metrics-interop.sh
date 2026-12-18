#!/bin/sh
# Interop: Prometheus (pinned image) against odi-host's /metrics on the
# fake backend. promtool checks the exposition text; a Prometheus server
# scrapes the daemon and its query API must return the samples; curl
# checks the error answers and the source list. Needs Docker, curl and
# python3; host-side only.
# usage: sh tests/metrics-interop.sh ./odi-host
set -u
[ $# -eq 1 ] && [ -x "$1" ] || { echo "usage: $0 path/to/odi-host" >&2; exit 2; }

ODI=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
IMAGE=prom/prometheus@sha256:63805ebb8d2b3920190daf1cb14a60871b16fd38bed42b857a3182bc621f4996 # v3.5.0
PORT=${METRICS_PORT:-39191} PPORT=${PROM_PORT:-39193}
T=$(mktemp -d "${TMPDIR:-.}/odi-metrics.XXXXXX") || exit 1
fails=0 n=0 dpid='' prom=''
cleanup() {
	[ -n "$dpid" ] && kill "$dpid" 2>/dev/null
	[ -n "$prom" ] && docker rm -f "$prom" >/dev/null 2>&1
	rm -rf "$T"
}
trap cleanup EXIT

ok() { n=$((n + 1)); }
bad() { n=$((n + 1)); fails=$((fails + 1)); echo "FAIL: $*" >&2; }
has() { if grep -q -- "$1" "$2"; then ok; else bad "$2 lacks: $1"; cat "$2" >&2; fi; }
code() { # expected-status curl-args...
	want=$1
	shift
	got=$(curl -s -o /dev/null -w '%{http_code}' "$@")
	if [ "$got" = "$want" ]; then ok; else bad "curl $*: $got, want $want"; fi
}

start() { # toml-extra
	[ -n "$dpid" ] && kill "$dpid" 2>/dev/null && wait "$dpid" 2>/dev/null
	mkdir -p "$T/cfg" "$T/run" "$T/root/etc"
	echo "V1.1.4-250620 --  Fri Jun 20 04:58:34 PM CST 2025" >"$T/root/etc/version"
	printf '[identity]\ngpon_sn = "ABCD00000001"\n[metrics]\nenable = true\nport = %s\n%s' \
		"$PORT" "$1" >"$T/cfg/odi.toml"
	ODI_CONFIG_DIR="$T/cfg" ODI_RUN_DIR="$T/run" ODI_FAKE_ROOT="$T/root" ODI_DEVLOG="$T/devlog" \
		"$ODI" daemon --foreground >"$T/daemon" 2>&1 &
	dpid=$!
	for _ in 1 2 3 4 5 6 7 8 9 10; do
		grep -q '/metrics on tcp port' "$T/daemon" && break
		sleep 1
	done
	sleep 6 # optics are read every 5 s, omci_app checked every 5 s
}

start ''
has "/metrics on tcp port $PORT" "$T/daemon"
curl -s "http://127.0.0.1:$PORT/metrics" >"$T/scrape"
has '^odi_gpon_state 5$' "$T/scrape"
has '^odi_optics_rx_power_dbm -20.00$' "$T/scrape"
has '^odi_gpon_recovery_state{state="disabled"} 1$' "$T/scrape"
has '^odi_info{version="dev",stock_base="V1.1.4-250620"} 1$' "$T/scrape"
# pull first: on a cold cache docker's "Unable to find image" and pull
# progress go to stderr, which the capture below would read as warnings
docker pull -q "$IMAGE" >/dev/null || bad "docker pull $IMAGE"
if docker run --rm -i --entrypoint promtool "$IMAGE" check metrics <"$T/scrape" >"$T/promtool" 2>&1
then ok; else bad "promtool check metrics"; cat "$T/promtool" >&2; fi
[ -s "$T/promtool" ] && { bad "promtool warnings"; cat "$T/promtool" >&2; }

# a Prometheus server scrapes it
cat >"$T/prom.yml" <<EOF
global:
  scrape_interval: 2s
scrape_configs:
  - job_name: odi
    static_configs:
      - targets: ["127.0.0.1:$PORT"]
EOF
chmod 644 "$T/prom.yml"
prom=$(docker run -d --network host -v "$T/prom.yml:/etc/prometheus/prometheus.yml:ro" "$IMAGE" \
	--config.file=/etc/prometheus/prometheus.yml --storage.tsdb.path=/prometheus \
	--web.listen-address="127.0.0.1:$PPORT") || bad "prometheus did not start"
q() { curl -s "http://127.0.0.1:$PPORT/api/v1/query" --data-urlencode "query=$1"; }
for _ in $(seq 1 30); do
	q 'up{job="odi"}' >"$T/up" 2>/dev/null
	grep -q '"value":\[[0-9.]*,"1"\]' "$T/up" && break
	sleep 1
done
has '"value":\[[0-9.]*,"1"\]' "$T/up"
q 'odi_optics_temperature_celsius' >"$T/q"
has '"value":\[[0-9.]*,"45.5"\]' "$T/q"
q 'odi_gpon_alarm{alarm="sd"}' >"$T/q"
has '"value":\[[0-9.]*,"1"\]' "$T/q"
docker logs "$prom" >"$T/prom.log" 2>&1
if grep -qi 'level=error' "$T/prom.log"; then bad "prometheus errors"; grep -i 'level=error' "$T/prom.log" >&2; else ok; fi

# what is not GET /metrics
code 404 "http://127.0.0.1:$PORT/"
code 404 "http://127.0.0.1:$PORT/metrics?x=1"
code 405 -X POST "http://127.0.0.1:$PORT/metrics"
# Raw requests, for what curl won't send as is (another version on HTTP/1
# framing; Transfer-Encoding without its chunked body). A literal \r\n
# in the argument is a line break; the blank line is added here ($(...)
# would strip a trailing newline).
raw() { # head without the blank line -> status code of the answer
	python3 -c 'import socket,sys
s=socket.create_connection(("127.0.0.1",int(sys.argv[1])),5)
s.sendall(sys.argv[2].replace("\\r\\n","\r\n").encode()+b"\r\n\r\n")
print(s.recv(64).split(b" ")[1].decode())' "$PORT" "$1" 2>/dev/null
}
rawcode() { # expected-status head
	got=$(raw "$2")
	if [ "$got" = "$1" ]; then ok; else bad "raw $2: $got, want $1"; fi
}
rawcode 400 'GET /metrics HTTP/1.1\r\nTransfer-Encoding: chunked'
rawcode 200 'GET /metrics HTTP/1.1\r\nHost: x'
rawcode 505 'GET /metrics HTTP/2.0'

# a source outside allowed_sources: closed, no answer
start 'allowed_sources = ["10.0.0.0/8"]
'
code 000 "http://127.0.0.1:$PORT/metrics"

echo "metrics-interop: $n checks, $fails failed"
[ "$fails" = 0 ]
