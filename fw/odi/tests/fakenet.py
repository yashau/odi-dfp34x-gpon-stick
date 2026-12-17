#!/usr/bin/env python3
"""Fake network servers on 127.0.0.1 for tests/lognet.sh (stdlib only).

  ntp      answers SNTP requests with this host's time
  kod      answers every request with a kiss-o'-death (RATE)
  silent   never answers
  dns      answers A queries for the --name host=ip pairs, NXDOMAIN else
  syslog   appends each datagram as a line to DIR/syslog.log
  trap     appends each datagram, in hex, as a line to DIR/trap.log
  free     a UDP port bound and closed again, for the daemon's own SNMP
           agent: test suites run in parallel, so no fixed port

The ports go to DIR/ports as name=port lines once all are bound. Each
NTP or DNS query is logged to DIR/ntp.log or DIR/dns.log. Exits on
SIGTERM or after --timeout seconds.

usage: fakenet.py --dir DIR [--name host=ip]... [--timeout S]
"""
import argparse
import os
import selectors
import signal
import socket
import struct
import sys
import time

NTP_DELTA = 2208988800


def ntp_ts(t):
    t += NTP_DELTA
    sec = int(t)
    return struct.pack("!II", sec & 0xFFFFFFFF, int((t - sec) * 2**32) & 0xFFFFFFFF)


def ntp_reply(req, kod):
    if len(req) < 48:
        return None
    orig = req[40:48]
    now = time.time()
    if kod:
        head = struct.pack("!BBbb", (3 << 6) | (4 << 3) | 4, 0, 6, -20)
        return head + struct.pack("!II", 0, 0) + b"RATE" + bytes(8) + orig + bytes(16)
    head = struct.pack("!BBbb", (0 << 6) | (4 << 3) | 4, 2, 6, -20)
    return (head + struct.pack("!II", 0x800, 0x400) + b"TEST" + ntp_ts(now - 10) + orig
            + ntp_ts(now) + ntp_ts(time.time()))


def dns_reply(q, names):
    if len(q) < 12:
        return None, None
    qid, flags, qd = struct.unpack("!HHH", q[:6])
    if flags & 0x8000 or qd != 1:
        return None, None
    off, labels = 12, []
    while off < len(q) and q[off]:
        n = q[off]
        labels.append(q[off + 1:off + 1 + n].decode("ascii", "replace"))
        off += 1 + n
    off += 1
    qname = ".".join(labels).lower()
    question = q[12:off + 4]
    ip = names.get(qname)
    if ip is None:
        return struct.pack("!HHHHHH", qid, 0x8183, 1, 0, 0, 0) + question, qname
    rr = struct.pack("!HHHIH", 0xC00C, 1, 1, 60, 4) + socket.inet_aton(ip)
    return struct.pack("!HHHHHH", qid, 0x8180, 1, 1, 0, 0) + question + rr, qname


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True)
    ap.add_argument("--name", action="append", default=[])
    ap.add_argument("--timeout", type=float, default=120)
    a = ap.parse_args()
    names = dict(n.split("=", 1) for n in a.name)
    os.makedirs(a.dir, exist_ok=True)
    sel = selectors.DefaultSelector()
    ports = {}
    for kind in ("ntp", "kod", "silent", "dns", "syslog", "trap"):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", 0))
        ports[kind] = s.getsockname()[1]
        sel.register(s, selectors.EVENT_READ, kind)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        ports["free"] = s.getsockname()[1]
    tmp = os.path.join(a.dir, "ports.tmp")
    with open(tmp, "w") as f:
        for k, v in ports.items():
            f.write("%s=%d\n" % (k, v))
    os.rename(tmp, os.path.join(a.dir, "ports"))
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))
    end = time.time() + a.timeout
    while time.time() < end:
        for key, _ in sel.select(0.5):
            s, kind = key.fileobj, key.data
            data, peer = s.recvfrom(4096)
            if kind in ("ntp", "kod"):
                with open(os.path.join(a.dir, "ntp.log"), "a") as f:
                    f.write("%s %d\n" % (kind, peer[1]))
                r = ntp_reply(data, kind == "kod")
                if r:
                    s.sendto(r, peer)
            elif kind == "dns":
                r, qname = dns_reply(data, names)
                if r:
                    with open(os.path.join(a.dir, "dns.log"), "a") as f:
                        f.write("%s %d %d\n" % (qname, struct.unpack("!H", data[:2])[0], peer[1]))
                    s.sendto(r, peer)
            elif kind == "syslog":
                with open(os.path.join(a.dir, "syslog.log"), "ab") as f:
                    f.write(data + b"\n")
            elif kind == "trap":
                with open(os.path.join(a.dir, "trap.log"), "a") as f:
                    f.write(data.hex() + "\n")


if __name__ == "__main__":
    main()
