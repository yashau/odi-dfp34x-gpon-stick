"""Apply a byte patch (fw/image/patches/*.patch) to a file of the rootfs.

    patch-bin.py <spec> <root>          write <root>/<out> from <root>/<in>
    patch-bin.py --check <spec> <root>  only check <root>/<out>'s md5
    patch-bin.py --proof <spec>         print in and out, then what
                                        fw/scripts/patch-proof.sh disassembles

A spec has one "key value" per line (# comments): in, out (paths under
the root), md5 (of in), md5_out (of the result), once each, and one or
more hunks: offset, then old and new (hex bytes, the same length). Hunks
may not overlap.

Optional, once each: size, the result's length, when it is longer than
in (the new bytes are zeros until a copy or a hunk fills them); emu, the
functional test fw/scripts/patch-emu.py runs; and proof_section, an ELF
section whose code fw/scripts/patch-proof.sh disassembles (objdump -drz)
in in and out and diffs. Optional and repeatable: proof, "start:length", a file range it disassembles raw in
both instead; copy, "from:length:to", a copy of in's bytes at from into
the grown part (to at or past the end of in). Copies come first, then the
hunks, whose old bytes are checked against the stock bytes, the copies
and the zeros.

Fails, writing nothing, when in's md5 or the bytes at any hunk's offset
are not the spec's, or the result's md5 is not md5_out: a different
stock build must never be patched blindly.
"""
import hashlib
import os
import sys

ONCE = ("in", "out", "md5", "md5_out")
OPT = ("size", "proof_section", "emu")
HUNK = ("offset", "old", "new")
KEYS = ONCE + OPT + HUNK + ("copy", "proof")


def die(msg):
    sys.stderr.write("patch-bin: %s\n" % msg)
    sys.exit(1)


def nums(path, n, v, count):
    try:
        r = [int(x, 0) for x in v.split(":")]
    except ValueError:
        r = []
    if len(r) != count or min(r) < 0:
        die("%s:%d: want %d numbers separated by ':', not %s" % (path, n, count, v))
    return r


def spec_read(path):
    s, hunks, copies, proofs = {}, [], [], []
    with open(path) as f:
        for n, line in enumerate(f, 1):
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            parts = line.split()
            k = parts[0]
            if len(parts) != 2 or k not in KEYS:
                die("%s:%d: want one of %s and a value" % (path, n, " ".join(KEYS)))
            if k == "copy":
                copies.append(nums(path, n, parts[1], 3))
                continue
            if k == "proof":
                proofs.append(nums(path, n, parts[1], 2))
                continue
            if k == "offset":
                hunks.append({"line": n})
            elif k in HUNK and not hunks:
                die("%s:%d: %s before any offset" % (path, n, k))
            d = hunks[-1] if k in HUNK else s
            if k in d:
                die("%s:%d: %s twice%s" % (path, n, k, " in one hunk" if k in HUNK else ""))
            d[k] = parts[1]
            if k == "size":
                s[k] = nums(path, n, parts[1], 1)[0]
    missing = [k for k in ONCE if k not in s]
    if missing or not hunks:
        die("%s: missing %s" % (path, " ".join(missing) or "a hunk (offset, old, new)"))
    if proofs and "proof_section" in s:
        die("%s: proof or proof_section, not both" % path)
    if copies and "size" not in s:
        die("%s: copy needs size" % path)
    for k in ("in", "out"):
        if s[k].startswith("/") or ".." in s[k].split("/"):
            die("%s: %s must be a path under the root" % (path, k))
    for h in hunks:
        if any(k not in h for k in HUNK):
            die("%s:%d: a hunk needs offset, old and new" % (path, h["line"]))
        try:
            h["offset"] = int(h["offset"], 0)
            h["old"] = bytes.fromhex(h["old"])
            h["new"] = bytes.fromhex(h["new"])
        except ValueError:
            die("%s:%d: offset, old or new is not a number" % (path, h["line"]))
        if not h["old"] or len(h["old"]) != len(h["new"]):
            die("%s:%d: old and new must be the same, nonzero length" % (path, h["line"]))
    hunks.sort(key=lambda h: h["offset"])
    for a, b in zip(hunks, hunks[1:]):
        if a["offset"] + len(a["old"]) > b["offset"]:
            die("%s: hunks at 0x%x and 0x%x overlap" % (path, a["offset"], b["offset"]))
    copies.sort(key=lambda c: c[2])
    for a, b in zip(copies, copies[1:]):
        if a[2] + a[1] > b[2]:
            die("%s: copies to 0x%x and 0x%x overlap" % (path, a[2], b[2]))
    s["hunks"], s["copies"], s["proofs"] = hunks, copies, proofs
    return s


def md5(b):
    return hashlib.md5(b).hexdigest()


def build(s, data):
    """The patched bytes from in's (whose md5 is checked first)."""
    if md5(data) != s["md5"]:
        die("%s: md5 %s, want %s (not the stock build this patch is for)" % (s["in"], md5(data), s["md5"]))
    stock = bytes(data)
    if "size" in s:
        if s["size"] < len(stock):
            die("%s: size 0x%x is shorter than the file (0x%x)" % (s["in"], s["size"], len(stock)))
        data += bytes(s["size"] - len(stock))
    for frm, n, to in s["copies"]:
        if not n or frm + n > len(stock):
            die("%s: copy of 0x%x bytes at 0x%x is not inside the file" % (s["in"], n, frm))
        if to < len(stock) or to + n > len(data):
            die("%s: copy to 0x%x is not in the grown part (0x%x..0x%x)" % (s["in"], to, len(stock), len(data)))
        data[to:to + n] = stock[frm:frm + n]
    for h in s["hunks"]:
        o, n = h["offset"], len(h["old"])
        if o + n > len(data):
            die("%s: hunk at 0x%x is past the end (0x%x)" % (s["in"], o, len(data)))
        if bytes(data[o:o + n]) != h["old"]:
            die("%s: bytes at 0x%x are %s, want %s" % (s["in"], o, data[o:o + n].hex(), h["old"].hex()))
        data[o:o + n] = h["new"]
    if md5(data) != s["md5_out"]:
        die("%s: patched md5 %s, want %s" % (s["in"], md5(data), s["md5_out"]))
    return data


def main(argv):
    if argv[:1] == ["--proof"] and len(argv) == 2:
        s = spec_read(argv[1])
        print(s["in"])
        print(s["out"])
        if "proof_section" in s:
            print("section %s" % s["proof_section"])
        for a, n in s["proofs"]:
            print("range 0x%x 0x%x" % (a, a + n))
        return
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
    data = build(s, data)
    out = os.path.join(root, s["out"])
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(data)
    os.chmod(out, 0o755)
    total = sum(len(h["old"]) for h in s["hunks"]) + sum(c[1] for c in s["copies"])
    where = ", ".join("0x%x" % h["offset"] for h in s["hunks"])
    print("patch-bin: %s -> %s (%d bytes at %s)" % (s["in"], s["out"], total, where))


if __name__ == "__main__":
    main(sys.argv[1:])
