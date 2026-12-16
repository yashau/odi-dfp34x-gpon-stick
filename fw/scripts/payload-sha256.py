#!/usr/bin/env python3
"""sha256 of a rootfs tree's payload: every entry except etc/odi/manifest.

    payload-sha256.py <root>

The hash is over one line per entry, entries sorted by their path relative to
<root> (bytewise, no leading slash; <root> itself is not listed):

    d <mode> <path>\\n             directory
    f <mode> <path> <sha256>\\n    regular file, sha256 of its content
    l <path> <target>\\n           symbolic link

<mode> is the permission bits (st_mode & 07777) as 4 octal digits. Anything
else (device, fifo, socket) is an error: the image's device nodes are mksquashfs
pseudo files, added after this. The image manifest (/etc/odi/manifest) records
the result as payload_sha256; check-image.sh recomputes it from the image.
"""
import hashlib
import os
import stat
import sys

EXCLUDE = b"etc/odi/manifest"


def entries(root):
    out = []
    for d, dirs, files in os.walk(root):
        for name in dirs + files:
            full = os.path.join(d, name)
            out.append(os.path.relpath(full, root))
    return sorted(out)


def main():
    root = os.fsencode(sys.argv[1])
    h = hashlib.sha256()
    for rel in entries(root):
        if rel == EXCLUDE:
            continue
        full = os.path.join(root, rel)
        st = os.lstat(full)
        mode = b"%04o" % stat.S_IMODE(st.st_mode)
        if stat.S_ISLNK(st.st_mode):
            line = b"l " + rel + b" " + os.readlink(full) + b"\n"
        elif stat.S_ISDIR(st.st_mode):
            line = b"d " + mode + b" " + rel + b"\n"
        elif stat.S_ISREG(st.st_mode):
            with open(full, "rb") as f:
                digest = hashlib.sha256(f.read()).hexdigest().encode()
            line = b"f " + mode + b" " + rel + b" " + digest + b"\n"
        else:
            sys.exit("payload-sha256: %s: not a file, directory or link" % rel.decode(errors="replace"))
        h.update(line)
    print(h.hexdigest())


if __name__ == "__main__":
    main()
