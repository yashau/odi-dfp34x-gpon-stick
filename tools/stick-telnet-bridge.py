"""Hold one telnet session to a stick and run commands through it.

The stock 2IY3 firmware has telnet only. It allows a single session, and a
connection that closes without logging in cleanly blocks telnet until the stick
reboots. So log in once and keep that session:

    python tools/stick-telnet-bridge.py serve          # leave running
    python tools/stick-telnet-bridge.py run 'cat /proc/version'
    python tools/stick-telnet-bridge.py quit           # log out cleanly

STICK (default 10.0.2.1) and STICK_USER (default admin) select the target.
STICK_ASKPASS names a program that prints the password (it is never shown);
without it the password is prompted for. The bridge listens on 127.0.0.1:5555.
"""
import getpass, os, socket, subprocess, sys, threading, time

HOST = os.environ.get("STICK", "10.0.2.1")
USER = os.environ.get("STICK_USER", "admin")
ADDR = ("127.0.0.1", 5555)


def password():
    ask = os.environ.get("STICK_ASKPASS")
    if ask:
        return subprocess.run(["sh", ask], capture_output=True, text=True).stdout.strip()
    return getpass.getpass("stick password: ")


def rd(s, until=None, t=10):
    """Read, answering telnet option negotiation with refusals."""
    buf = b""
    end = time.time() + t
    while time.time() < end:
        s.settimeout(max(0.1, end - time.time()))
        try:
            c = s.recv(4096)
        except socket.timeout:
            break
        if not c:
            raise ConnectionError("stick closed the telnet session")
        out, i = bytearray(), 0
        while i < len(c):
            if c[i] == 255 and i + 1 < len(c):
                op = c[i + 1]
                if op in (251, 252, 253, 254) and i + 2 < len(c):
                    s.sendall(bytes([255, 252 if op in (253, 254) else 254, c[i + 2]]))
                    i += 3
                    continue
                if op == 250:
                    j = c.find(bytes([255, 240]), i)
                    i = len(c) if j < 0 else j + 2
                    continue
                i += 2
                continue
            out.append(c[i])
            i += 1
        buf += bytes(out)
        if until and any(u in buf for u in until):
            break
    return buf


def login(pw):
    s = socket.create_connection((HOST, 23), timeout=10)
    if b"ogin:" not in rd(s, [b"ogin:"], 15):
        raise ConnectionError("no login prompt (is another session holding telnet?)")
    s.sendall(USER.encode() + b"\r\n")
    rd(s, [b"assword:"], 10)
    s.sendall(pw.encode() + b"\r\n")
    b = rd(s, [b"# ", b"$ ", b"ncorrect", b"ogin:"], 10)
    if b"ncorrect" in b or b.rstrip().endswith(b"ogin:"):
        raise ConnectionError("login failed")
    return s


def run_on(s, cmd, timeout=60):
    marker = "__END_%d__" % int(time.time() * 1000)
    s.sendall((cmd + "\r\necho " + marker + "\r\n").encode())
    out = rd(s, [marker.encode() + b"\r\n", marker.encode() + b"\n"], timeout)
    lines = out.decode("utf-8", "replace").replace("\r", "").split("\n")
    return "\n".join(l for l in lines if marker not in l)


def serve():
    pw = password()
    while True:
        try:
            s = login(pw)
            break
        except Exception as e:
            print("login: %s; retrying in 15s" % e, flush=True)
            time.sleep(15)
    lock = threading.Lock()

    def keepalive():
        while True:
            time.sleep(30)
            with lock:
                run_on(s, "true", 10)

    threading.Thread(target=keepalive, daemon=True).start()
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(ADDR)
    srv.listen(1)
    print("logged in to %s; bridge on %s:%d" % (HOST, *ADDR), flush=True)
    while True:
        c, _ = srv.accept()
        data = b""
        while not data.endswith(b"\n\x00"):
            chunk = c.recv(65536)
            if not chunk:
                break
            data += chunk
        cmd = data.rstrip(b"\x00").decode().rstrip("\n")
        with lock:
            if cmd == "__QUIT__":
                s.sendall(b"exit\r\n")
                time.sleep(1)
                s.close()
                c.sendall(b"logged out\n")
                c.close()
                return
            try:
                res = run_on(s, cmd)
            except Exception as e:
                res = "BRIDGE ERROR: %s" % e
        c.sendall(res.encode())
        c.close()


def client(cmd):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    c = socket.create_connection(ADDR, timeout=10)
    c.settimeout(120)
    c.sendall(cmd.encode() + b"\n\x00")
    out = b""
    while True:
        chunk = c.recv(65536)
        if not chunk:
            break
        out += chunk
    print(out.decode("utf-8", "replace"))


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "serve":
        serve()
    elif len(sys.argv) == 3 and sys.argv[1] == "run":
        client(sys.argv[2])
    elif len(sys.argv) == 2 and sys.argv[1] == "quit":
        client("__QUIT__")
    else:
        sys.exit(__doc__)
