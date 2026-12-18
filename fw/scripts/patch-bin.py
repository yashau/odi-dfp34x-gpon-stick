"""Apply a byte patch (fw/image/patches/*.patch) to a file of the rootfs.

    patch-bin.py <spec> <root>          write <root>/<out> from <root>/<in>
    patch-bin.py --check <spec> <root>  only check <root>/<out>'s md5

A spec has one "key value" per line (# comments): in, out (paths under
the root), md5 (of in), offset, old and new (hex bytes, the same length)
and md5_out (of the result). Fails, writing nothing, when in's md5 or
the bytes at offset are not the spec's, or the result's md5 is not
md5_out: a different stock build must never be patched blindly.
"""
import hashlib
import os
import sys

KEYS = ("in", "out", "md5", "offset", "old", "new", "md5_out")


def die(msg):
    sys.stderr.write("patch-bin: %s\n" % msg)
    sys.exit(1)


def spec_read(path):
    s = {}
    with open(path) as f:
        for n, line in enumerate(f, 1):
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            parts = line.split()
            if len(parts) != 2 or parts[0] not in KEYS or parts[0] in s:
                die("%s:%d: want one of %s, once, and a value" % (path, n, " ".join(KEYS)))
            s[parts[0]] = parts[1]
    missing = [k for k in KEYS if k not in s]
    if missing:
        die("%s: missing %s" % (path, " ".join(missing)))
    for k in ("in", "out"):
        if s[k].startswith("/") or ".." in s[k].split("/"):
            die("%s: %s must be a path under the root" % (path, k))
    try:
        s["offset"] = int(s["offset"], 0)
        s["old"] = bytes.fromhex(s["old"])
        s["new"] = bytes.fromhex(s["new"])
    except ValueError:
        die("%s: offset, old or new is not a number" % path)
    if not s["old"] or len(s["old"]) != len(s["new"]):
        die("%s: old and new must be the same, nonzero length" % path)
    return s


def md5(b):
    return hashlib.md5(b).hexdigest()


def main(argv):
    check = argv[:1] == ["--check"]
    if check:
        argv = argv[1:]
    if len(argv) != 2:
        die("usage: patch-bin.py [--check] <spec> <root>")
    s = spec_read(argv[0])
    root = argv[1]
    if check:
        try:
            with open(os.path.join(root, s["out"]), "rb") as f:
                got = md5(f.read())
        except OSError as e:
            die("%s: %s" % (s["out"], e.strerror))
        if got != s["md5_out"]:
            die("%s: md5 %s, want %s" % (s["out"], got, s["md5_out"]))
        return
    try:
        with open(os.path.join(root, s["in"]), "rb") as f:
            data = bytearray(f.read())
    except OSError as e:
        die("%s: %s" % (s["in"], e.strerror))
    if md5(data) != s["md5"]:
        die("%s: md5 %s, want %s (not the stock build this patch is for)" % (s["in"], md5(data), s["md5"]))
    o, n = s["offset"], len(s["old"])
    if bytes(data[o:o + n]) != s["old"]:
        die("%s: bytes at 0x%x are %s, want %s" % (s["in"], o, data[o:o + n].hex(), s["old"].hex()))
    data[o:o + n] = s["new"]
    if md5(data) != s["md5_out"]:
        die("%s: patched md5 %s, want %s" % (s["in"], md5(data), s["md5_out"]))
    out = os.path.join(root, s["out"])
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(data)
    os.chmod(out, 0o755)
    print("patch-bin: %s -> %s (%d bytes at 0x%x)" % (s["in"], s["out"], n, o))


if __name__ == "__main__":
    main(sys.argv[1:])
