"""Run commands on a stock 2IY3 over short telnet sessions: log in, run, log out.

On some stock 2IY3 firmware states (seen after a Fiber Reset or a web-UI
factory reset) the long-lived session of stick-telnet-bridge.py is reset on its
first command, which then blocks telnet until the stick reboots. A fresh login
per command, ended with a clean `exit`, keeps working, `flash get` included.

    python tools/stick-telnet-oneshot.py run '<cmd>' [timeout]
    python tools/stick-telnet-oneshot.py push <file> ...   # to /var/tmp via nc, md5 checked

Run one command at a time: telnet allows a single session. Don't log in while
the stick is still booting; wait for ping, then about a minute more.

STICK, STICK_USER and STICK_ASKPASS work as in stick-telnet-bridge.py.
Uploads use port 12345 on the stick; delete them once used (about 2 MB free RAM).
"""
import hashlib, importlib.util, os, socket, sys, time

_spec = importlib.util.spec_from_file_location(
    "stick_telnet_bridge", os.path.join(os.path.dirname(os.path.abspath(__file__)), "stick-telnet-bridge.py"))
bridge = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bridge)

NC_PORT = 12345
_pw = None


def run(cmd, timeout=60):
    """Log in, run cmd, log out cleanly; return its output."""
    global _pw
    if _pw is None:
        _pw = bridge.password()
    s = bridge.login(_pw)
    try:
        out = bridge.run_on(s, cmd, timeout)
        return "\n".join(l for l in out.split("\n") if l.strip() != "#")
    finally:
        try:
            s.sendall(b"exit\r\n")
            time.sleep(1)
        finally:
            s.close()


def push(path):
    """Upload a file to /var/tmp/<name> with nc and check its md5 on the stick."""
    name = os.path.basename(path)
    with open(path, "rb") as f:
        data = f.read()
    run("rm -f /var/tmp/%s; (nc -l -p %d > /var/tmp/%s </dev/null 2>/dev/null &)" % (name, NC_PORT, name))
    time.sleep(1.5)
    c = socket.create_connection((bridge.HOST, NC_PORT), timeout=15)
    c.sendall(data)
    c.shutdown(socket.SHUT_WR)
    time.sleep(2)
    c.close()
    time.sleep(1)
    want = hashlib.md5(data).hexdigest()
    got = run("md5sum /var/tmp/%s" % name)
    ok = want in got
    print("%-28s %8d bytes md5=%s %s" % (name, len(data), want, "OK" if ok else "MISMATCH: " + got.strip()))
    return ok


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    if len(sys.argv) in (3, 4) and sys.argv[1] == "run":
        print(run(sys.argv[2], int(sys.argv[3]) if len(sys.argv) == 4 else 60))
    elif len(sys.argv) >= 3 and sys.argv[1] == "push":
        sys.exit(0 if all(push(f) for f in sys.argv[2:]) else 1)
    else:
        sys.exit(__doc__)
