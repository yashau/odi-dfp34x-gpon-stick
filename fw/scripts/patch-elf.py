"""Check a byte patch's result as an ELF file (fw/image/patches/*.patch).

    patch-elf.py <spec> <root>   after patch-bin.py wrote <root>/<out>

Fails unless, in <out>:
- the section and program header tables parse, every section's bytes
  are inside the file, and no two sections (nor a section and the ELF
  header or a header table) share a byte;
- every hunk is in a header table, or in code: an executable section
  (relocatable files) or an executable PT_LOAD segment (shared objects);
- no hunk touches a word a relocation writes (each relocation's 4 bytes;
  for a relocatable file, in the section the relocation section applies
  to, sh_info);
- every relocation and symbol of the stock file is there unchanged, each
  relocation inside the section it applies to.
Prints one line per hunk saying where it is.
"""
import importlib.util
import os
import struct
import sys

ET_REL, ET_DYN = 1, 3
SHT_NOBITS, SHT_REL, SHT_RELA, SHT_SYMTAB, SHT_DYNSYM = 8, 9, 4, 2, 11
SHF_ALLOC, SHF_EXECINSTR = 2, 4
PT_LOAD, PF_X = 1, 1


def die(msg):
    sys.stderr.write("patch-elf: %s\n" % msg)
    sys.exit(1)


def load_patch_bin():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "patch-bin.py")
    spec = importlib.util.spec_from_file_location("patch_bin", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class Elf:
    def __init__(self, name, data):
        self.name, self.d = name, data
        if data[:4] != b"\x7fELF" or data[4] != 1:
            die("%s: not a 32-bit ELF file" % name)
        self.e = ">" if data[5] == 2 else "<"
        (self.type, _, _, _, self.phoff, self.shoff, _, _, self.phentsize, self.phnum,
         self.shentsize, self.shnum, _) = self.u("HHIIIIIHHHHHH", 16)
        if self.shnum and self.shentsize != 40 or self.phnum and self.phentsize != 32:
            die("%s: odd header table entry size" % name)
        self.sh = [self.u("10I", self.shoff + 40 * i) for i in range(self.shnum)]
        self.ph = [self.u("8I", self.phoff + 32 * i) for i in range(self.phnum)]
        self.tables = [(0, 52, "the ELF header")]
        if self.shnum:
            self.tables.append((self.shoff, 40 * self.shnum, "the section header table"))
        if self.phnum:
            self.tables.append((self.phoff, 32 * self.phnum, "the program header table"))
        for o, n, what in self.tables:
            if o + n > len(data):
                die("%s: %s is past the end of the file" % (name, what))

    def u(self, fmt, off):
        fmt = self.e + fmt
        if off + struct.calcsize(fmt) > len(self.d):
            die("%s: a header at 0x%x is past the end of the file" % (self.name, off))
        return struct.unpack_from(fmt, self.d, off)

    def relocs(self):
        """{(target section or None, offset, type and symbol)} of every relocation."""
        out = []
        for i, s in enumerate(self.sh):
            if s[1] not in (SHT_REL, SHT_RELA):
                continue
            ent = 8 if s[1] == SHT_REL else 12
            if s[5] % ent:
                die("%s: relocation section %d's size is not a multiple of %d" % (self.name, i, ent))
            tgt = s[7] if self.type == ET_REL else None
            if tgt is not None and not 0 < tgt < self.shnum:
                die("%s: relocation section %d applies to section %d, which is not there" % (self.name, i, tgt))
            for k in range(s[5] // ent):
                r = self.u("II", s[4] + k * ent)
                out.append((tgt, r[0], r[1]))
        return out

    def symbols(self):
        out = []
        for s in self.sh:
            if s[1] in (SHT_SYMTAB, SHT_DYNSYM):
                out += [self.u("IIIBBH", s[4] + k * 16) for k in range(s[5] // 16)]
        return out


def check_layout(f):
    spans = list(f.tables)
    for i, s in enumerate(f.sh):
        if i == 0 or s[1] == SHT_NOBITS or not s[5]:
            continue
        if s[4] + s[5] > len(f.d):
            die("%s: section %d (0x%x, 0x%x bytes) is past the end of the file" % (f.name, i, s[4], s[5]))
        spans.append((s[4], s[5], "section %d" % i))
    spans.sort()
    for a, b in zip(spans, spans[1:]):
        if a[0] + a[1] > b[0]:
            die("%s: %s and %s share bytes at 0x%x" % (f.name, a[2], b[2], b[0]))


def where(f, off, n):
    """(section index or None, offset in it or vaddr, description)."""
    for o, size, what in f.tables:
        if o <= off and off + n <= o + size:
            return None, None, what
    if f.type == ET_REL:
        for i, s in enumerate(f.sh):
            if i and s[1] != SHT_NOBITS and s[4] <= off and off + n <= s[4] + s[5]:
                if s[2] & (SHF_ALLOC | SHF_EXECINSTR) != SHF_ALLOC | SHF_EXECINSTR:
                    die("%s: hunk at 0x%x is in section %d, which is not code" % (f.name, off, i))
                return i, off - s[4], "section %d +0x%x" % (i, off - s[4])
    else:
        for p in f.ph:
            if p[0] == PT_LOAD and p[1] <= off and off + n <= p[1] + p[4]:
                if not p[6] & PF_X:
                    die("%s: hunk at 0x%x is in a segment that is not executable" % (f.name, off))
                return None, p[2] + off - p[1], "vaddr 0x%x" % (p[2] + off - p[1])
    die("%s: hunk at 0x%x (0x%x bytes) is in no code" % (f.name, off, n))


def main(argv):
    if len(argv) != 2:
        die("usage: patch-elf.py <spec> <root>")
    pb = load_patch_bin()
    s = pb.spec_read(argv[0])
    files = {}
    for k in ("in", "out"):
        try:
            with open(os.path.join(argv[1], s[k]), "rb") as fh:
                files[k] = Elf(s[k], fh.read())
        except OSError as e:
            die("%s: %s" % (s[k], e.strerror))
    i, o = files["in"], files["out"]
    check_layout(o)
    rel = o.relocs()
    if sorted(rel, key=repr) != sorted(i.relocs(), key=repr):
        die("%s: its relocations are not the stock file's" % o.name)
    if o.symbols() != i.symbols():
        die("%s: its symbols are not the stock file's" % o.name)
    for tgt, off, _ in rel:
        if tgt is not None and off + 4 > o.sh[tgt][5]:
            die("%s: a relocation at 0x%x is past the end of section %d" % (o.name, off, tgt))
    for h in s["hunks"]:
        n = len(h["new"])
        sec, at, what = where(o, h["offset"], n)
        if at is not None:
            for tgt, off, info in rel:
                if tgt == sec and off < at + n and at < off + 4:
                    die("%s: hunk at 0x%x (%s) overwrites the word a relocation (type %d) writes at 0x%x" %
                        (o.name, h["offset"], what, info & 0xff, off))
        print("patch-elf: %s 0x%x: %s, no relocation" % (o.name, h["offset"], what))


if __name__ == "__main__":
    main(sys.argv[1:])
