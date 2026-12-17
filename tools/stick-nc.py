"""Move files to and from a stick with netcat, driven through the telnet bridge.

    python tools/stick-nc.py dump <outdir> <name>:<mtd-number>:<size-hex> ...
    python tools/stick-nc.py push <file> ...          # into /var/tmp on the stick
    python tools/stick-nc.py pull <outdir> <stick path> ...

`dump` reads /dev/mtdblockN (sizes from /proc/mtd) and compares the md5 with
md5sum on the stick. `pull` copies files off the stick the same way (binary
safe: the debug image's gzipped logs, docs/first-flash.md). `push` copies files into /var/tmp (a RAM disk: the stick
has only ~2 MB free) and checks the md5. Needs tools/stick-telnet-bridge.py
serving. STICK (default 10.0.2.1) selects the target. Example, full backup:

    python tools/stick-nc.py dump backup config:3:3c000 k0:4:14c000 r0:5:274000 \
        k1:6:14c000 r1:7:274000
"""
import hashlib, os, socket, subprocess, sys, time

HOST = os.environ.get("STICK", "10.0.2.1")
PORT = 12345
BRIDGE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "stick-telnet-bridge.py")


def stick(cmd):
    return subprocess.run([sys.executable, BRIDGE, "run", cmd], capture_output=True, text=True).stdout


def dump(outdir, specs):
    os.makedirs(outdir, exist_ok=True)
    for spec in specs:
        name, mtd, size = spec.split(":")
        size = int(size, 16)
        stick("(nc -l -p %d < /dev/mtdblock%s >/dev/null 2>&1 &)" % (PORT, mtd))
        time.sleep(1.5)
        s = socket.create_connection((HOST, PORT), timeout=15)
        s.settimeout(30)
        buf = bytearray()
        while len(buf) < size:
            c = s.recv(65536)
            if not c:
                break
            buf += c
        s.close()
        data = bytes(buf[:size])
        open(os.path.join(outdir, name + ".bin"), "wb").write(data)
        local = hashlib.md5(data).hexdigest()
        ok = local in stick("md5sum /dev/mtdblock%s" % mtd)
        print("%-7s mtd%s %8d bytes md5=%s %s" % (name, mtd, len(data), local, "OK" if ok else "MISMATCH"))
        stick("killall nc 2>/dev/null; true")


def pull(outdir, paths):
    os.makedirs(outdir, exist_ok=True)
    for path in paths:
        # stock BusyBox has no wc or stat: the size is ls -l's fifth column
        fields = stick("ls -l %s" % path).split()
        if len(fields) < 5 or not fields[4].isdigit():
            print("%s: not found on the stick" % path)
            continue
        size = int(fields[4])
        stick("(nc -l -p %d < %s >/dev/null 2>&1 &)" % (PORT, path))
        time.sleep(1.5)
        s = socket.create_connection((HOST, PORT), timeout=15)
        s.settimeout(30)
        buf = bytearray()
        while len(buf) < size:
            c = s.recv(65536)
            if not c:
                break
            buf += c
        s.close()
        data = bytes(buf[:size])
        open(os.path.join(outdir, os.path.basename(path)), "wb").write(data)
        ok = hashlib.md5(data).hexdigest() in stick("md5sum %s" % path)
        print("%s: %d bytes %s" % (path, len(data), "OK" if ok else "MISMATCH"))
        stick("killall nc 2>/dev/null; true")


def push(files):
    for f in files:
        name = os.path.basename(f)
        data = open(f, "rb").read()
        stick("rm -f /var/tmp/%s; (nc -l -p %d > /var/tmp/%s 2>/dev/null &)" % (name, PORT, name))
        time.sleep(1.5)
        s = socket.create_connection((HOST, PORT), timeout=15)
        s.sendall(data)
        s.shutdown(socket.SHUT_WR)
        time.sleep(1.5)
        s.close()
        time.sleep(0.5)
        out = stick("killall nc 2>/dev/null; md5sum /var/tmp/%s" % name)
        ok = hashlib.md5(data).hexdigest() in out
        print("%s: %d bytes %s" % (name, len(data), "OK" if ok else "MISMATCH"))


if __name__ == "__main__":
    if len(sys.argv) >= 4 and sys.argv[1] == "dump":
        dump(sys.argv[2], sys.argv[3:])
    elif len(sys.argv) >= 3 and sys.argv[1] == "push":
        push(sys.argv[2:])
    elif len(sys.argv) >= 4 and sys.argv[1] == "pull":
        pull(sys.argv[2], sys.argv[3:])
    else:
        sys.exit(__doc__)
