"""Run the code a byte patch changes, stock and patched, under Unicorn.

    patch-emu.py <spec> <root>   after patch-bin.py wrote <root>/<out>

The spec's emu key names the test. Each test loads the real file (in, then
out) as the stick's loader would (a shared object's segments and GOT, a
module's section and its relocations), calls the patched code with fake
inputs, stubs the functions it calls, and checks what it passes on. Each
test must pass on out and fail on in (the stock code has the fault the
patch fixes); either one going the other way fails the build. Needs
python3-unicorn (the builder image has it).
"""
import importlib.util
import os
import struct
import sys

try:
    import unicorn as uc
    from unicorn import mips_const as M
except ImportError:
    sys.stderr.write("patch-emu: python3-unicorn is not installed\n")
    sys.exit(1)

STACK, STACK_SIZE = 0x7f000000, 0x100000
STUBS = 0x60000000     # one 8-byte "jr ra; nop" per stubbed function
DATA = 0x50000000      # sections, undefined data, the tests' buffers
SENTINEL = 0x5ff00000  # the return address the calls come back to
JR_RA_NOP = bytes.fromhex("03e0000800000000")
REG = {n: getattr(M, "UC_MIPS_REG_" + n.upper()) for n in (
    "zero at v0 v1 a0 a1 a2 a3 t0 t1 t2 t3 t4 t5 t6 t7 s0 s1 s2 s3 s4 s5 s6 s7 "
    "t8 t9 gp sp fp ra pc").split()}


def die(msg):
    sys.stderr.write("patch-emu: %s\n" % msg)
    sys.exit(1)


def load(name):
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), name + ".py")
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class Fail(Exception):
    pass


def check(cond, msg):
    if not cond:
        raise Fail(msg)


class Machine:
    """A big-endian MIPS32 Unicorn with stubs and a bump allocator."""

    def __init__(self, elf):
        self.elf, self.e = elf, elf.e
        self.u = uc.Uc(uc.UC_ARCH_MIPS, uc.UC_MODE_MIPS32 + uc.UC_MODE_BIG_ENDIAN)
        self.u.mem_map(STACK - STACK_SIZE, STACK_SIZE)
        self.u.mem_map(STUBS, 0x10000)
        self.u.mem_map(DATA, 0x1000000)
        self.u.mem_map(SENTINEL, 0x1000)
        self.next_data, self.next_stub = DATA, STUBS
        self.stubs = {}           # address -> (name, python function)
        self.u.hook_add(uc.UC_HOOK_CODE, self._stub_hook, begin=STUBS, end=STUBS + 0xffff)

    def alloc(self, n, data=b""):
        a = self.next_data
        self.next_data = (a + max(n, 4) + 15) & ~15
        self.u.mem_write(a, bytes(data) + bytes(n - len(data)))
        return a

    def stub(self, name, fn=None):
        a = self.next_stub
        self.next_stub += 8
        self.u.mem_write(a, JR_RA_NOP)
        self.stubs[a] = (name, fn)
        return a

    def _stub_hook(self, u, addr, size, _):
        if addr in self.stubs:
            name, fn = self.stubs[addr]
            u.reg_write(REG["v0"], fn(self) & 0xffffffff if fn else 0)

    def r(self, n):
        return self.u.reg_read(REG[n])

    def w(self, n, v):
        self.u.reg_write(REG[n], v & 0xffffffff)

    def rd32(self, a):
        return struct.unpack(">I", self.u.mem_read(a, 4))[0]

    def wr32(self, a, v):
        self.u.mem_write(a, struct.pack(">I", v & 0xffffffff))

    def rd16(self, a):
        return struct.unpack(">H", self.u.mem_read(a, 2))[0]

    def call(self, pc, args, until=SENTINEL, regs=None, sp=STACK - 0x1000, count=50000000):
        for k, v in zip(("a0", "a1", "a2", "a3"), args):
            self.w(k, v)
        for k, v in (regs or {}).items():
            self.w(k, v)
        self.w("sp", sp)
        self.w("ra", SENTINEL)
        self.w("t9", pc)
        try:
            self.u.emu_start(pc, until, count=count)
        except uc.UcError as e:
            raise Fail("emulation stopped at 0x%x: %s" % (self.r("pc"), e))
        check(self.r("pc") == until, "did not reach 0x%x (stopped at 0x%x)" % (until, self.r("pc")))


# ---- shared objects: segments, GOT, R_MIPS_REL32 -----------------------

DT_PLTGOT, DT_SYMTAB, DT_STRTAB = 3, 6, 5
DT_MIPS_LOCAL_GOTNO, DT_MIPS_SYMTABNO, DT_MIPS_GOTSYM = 0x7000000a, 0x70000011, 0x70000013
SO_BASE = 0x10000000


def cstr(d, o):
    return d[o:d.index(b"\0", o)].decode()


def load_so(path, elfmod, imports):
    """A Machine with the shared object at SO_BASE; imports maps an
    undefined symbol's name to a python stub (a function) or a size (data,
    zeroed). Other undefined functions return 0. Returns (machine,
    {name: address} of its dynamic symbols)."""
    with open(path, "rb") as f:
        d = f.read()
    elf = elfmod.Elf(os.path.basename(path), d)
    m = Machine(elf)
    top = max(p[2] + p[5] for p in elf.ph if p[0] == 1)
    m.u.mem_map(SO_BASE, (top + 0xffff) & ~0xffff)
    dyn = {}
    for p in elf.ph:
        if p[0] == 1:
            m.u.mem_write(SO_BASE + p[2], d[p[1]:p[1] + p[4]])
        if p[0] == 2:
            for k in range(p[4] // 8):
                t, v = struct.unpack_from(">ii", d, p[1] + 8 * k)
                dyn.setdefault(t & 0xffffffff, v & 0xffffffff)

    def off(vaddr):
        for p in elf.ph:
            if p[0] == 1 and p[2] <= vaddr < p[2] + p[4]:
                return p[1] + vaddr - p[2]
        die("%s: vaddr 0x%x not in the file" % (path, vaddr))

    symtab, strtab = off(dyn[DT_SYMTAB]), off(dyn[DT_STRTAB])
    nsym, gotsym, local = dyn[DT_MIPS_SYMTABNO], dyn[DT_MIPS_GOTSYM], dyn[DT_MIPS_LOCAL_GOTNO]
    syms, addr = [], {}
    for k in range(nsym):
        st_name, st_value, st_size, st_info, _, st_shndx = struct.unpack_from(">IIIBBH", d, symtab + 16 * k)
        name = cstr(d, strtab + st_name)
        if st_shndx:
            a = SO_BASE + st_value
        elif name in imports:
            v = imports[name]
            a = m.alloc(v) if isinstance(v, int) else m.stub(name, v)
        elif name and st_info & 0xf == 2:           # FUNC: returns 0
            a = m.stub(name)
        elif name:                                  # data: zeros
            a = m.alloc(64)
        else:
            a = 0
        syms.append(a)
        if name:
            addr[name] = a
    got = SO_BASE + dyn[DT_PLTGOT]
    for k in range(local):
        if k >= 2:
            m.wr32(got + 4 * k, m.rd32(got + 4 * k) + SO_BASE)
    for k in range(gotsym, nsym):
        m.wr32(got + 4 * (local + k - gotsym), syms[k])
    for s in elf.sh:
        if s[1] == 9 and s[2] & 2:          # SHT_REL, allocated (.rel.dyn)
            for k in range(s[5] // 8):
                r_off, info = struct.unpack_from(">II", d, s[4] + 8 * k)
                if info & 0xff == 3:        # R_MIPS_REL32
                    a = SO_BASE + r_off
                    m.wr32(a, m.rd32(a) + (syms[info >> 8] if info >> 8 else SO_BASE))
    return m, addr


# ---- relocatable objects (kernel modules): one section -------------------

R_MIPS_32, R_MIPS_26, R_MIPS_HI16, R_MIPS_LO16 = 2, 4, 5, 6
KO_TEXT = 0x00400000


def load_ko_section(path, elfmod, secname, imports):
    """A Machine with the named section at KO_TEXT, relocated as Linux 2.6.30
    (arch/mips/kernel/module.c) does: the other sections it refers to in
    DATA (their bytes, zeros for NOBITS), undefined symbols as in load_so."""
    with open(path, "rb") as f:
        d = f.read()
    elf = elfmod.Elf(os.path.basename(path), d)
    m = Machine(elf)
    shstr = elf.sh[struct.unpack_from(">H", d, 0x32)[0]]
    names = [cstr(d, shstr[4] + s[0]) for s in elf.sh]
    if names.count(secname) != 1:
        die("%s: %d sections named %s" % (path, names.count(secname), secname))
    idx = names.index(secname)
    sec = elf.sh[idx]
    m.u.mem_map(KO_TEXT, (sec[5] + 0xffff) & ~0xffff)
    m.u.mem_write(KO_TEXT, d[sec[4]:sec[4] + sec[5]])
    symsec = next(s for s in elf.sh if s[1] == 2)
    strsec = elf.sh[symsec[6]]
    placed = {idx: KO_TEXT}

    def section_addr(i):
        if i not in placed:
            s = elf.sh[i]
            placed[i] = m.alloc(s[5], b"" if s[1] == 8 else d[s[4]:s[4] + s[5]])
        return placed[i]

    undef = {}

    def sym_addr(k):
        st_name, st_value, _, st_info, _, st_shndx = struct.unpack_from(">IIIBBH", d, symsec[4] + 16 * k)
        name = cstr(d, strsec[4] + st_name)
        if st_shndx and st_shndx < 0xff00:
            return section_addr(st_shndx) + st_value, name
        if name not in undef:
            v = imports.get(name)
            undef[name] = m.alloc(v) if isinstance(v, int) else m.stub(name, v)
        return undef[name], name

    hi = []
    for s in elf.sh:
        if s[1] != 9 or s[7] != idx:
            continue
        for k in range(s[5] // 8):
            r_off, info = struct.unpack_from(">II", d, s[4] + 8 * k)
            t, (sv, _) = info & 0xff, sym_addr(info >> 8)
            p = KO_TEXT + r_off
            insn = m.rd32(p)
            if t == R_MIPS_32:
                m.wr32(p, insn + sv)
            elif t == R_MIPS_26:
                v = ((insn & 0x03ffffff) << 2) + sv
                check((v & 0xf0000000) == ((p + 4) & 0xf0000000), "R_MIPS_26 out of range")
                m.wr32(p, (insn & ~0x03ffffff) | ((v >> 2) & 0x03ffffff))
            elif t == R_MIPS_HI16:
                hi.append((p, sv))
            elif t == R_MIPS_LO16:
                lo = insn & 0xffff
                lo = lo - 0x10000 if lo & 0x8000 else lo
                for hp, hsv in hi:
                    check(hsv == sv, "R_MIPS_HI16 at 0x%x without its LO16" % (hp - KO_TEXT))
                    hinsn = m.rd32(hp)
                    val = ((hinsn & 0xffff) << 16) + lo + sv
                    m.wr32(hp, (hinsn & 0xffff0000) | (((val + 0x8000) >> 16) & 0xffff))
                hi = []
                m.wr32(p, (insn & 0xffff0000) | ((lo + sv) & 0xffff))
            else:
                die("%s: relocation type %d not handled" % (path, t))
    check(not hi, "R_MIPS_HI16 without a LO16")
    return m, placed, undef


# ---- the tests -----------------------------------------------------------

def test_pf_rg_untag(path, elfmod):
    """omci_MaintainVlanTable from its delete loop to its frees (0xa0..
    0x7a0), run several times against a fake RG: per run, what each VID is
    left with after the OLT's rule list changes.

    The fake RG keeps RG's customer-VLAN flag as the SDK's RG core does
    (rtk_rg_apollo_cvlan_add/_del/_get; the 2IY3's RG core is not in the
    dumps, so this part is inferred): an add that creates a VLAN sets
    addedAsCustomerVLAN, an add to an existing VLAN keeps its flag, a get
    returns it (struct +24), a del refuses a VLAN without it and drops the
    entry. pf_rg deletes every VLAN with the flag first (0xbc..0x148), so the
    VLANs it created are rebuilt from a zeroed struct on every run."""
    PON, EXT, LAN, CPU = 2, 0x40, 0x01, 0x08
    SYSTEM = (4001,)                                 # an add here fails (VLAN_USED_BY_SYSTEM)
    rg = {4009: [0x19, LAN | CPU, 0],                # RG's untagged LAN interface
          300: [0x19, CPU, 0],                       # RG's tagged one (management.vlan)
          4001: [0x08, CPU, 0]}
    calls = {"del": [], "add": 0}

    def memset(m):
        m.u.mem_write(m.r("a0"), bytes([m.r("a1") & 0xff]) * m.r("a2"))
        return m.r("a0")

    def cvlan_get(m):
        a = m.r("a0")
        vid = m.rd32(a)
        if vid not in rg:
            return 0x10003      # any RG error
        m.wr32(a + 8, rg[vid][0])
        m.wr32(a + 12, rg[vid][1])
        m.wr32(a + 24, rg[vid][2])
        return 0

    def cvlan_del(m):
        vid = m.r("a0")
        if vid not in rg or not rg[vid][2]:
            return 0x10004
        del rg[vid]
        calls["del"].append(vid)
        return 0

    def cvlan_add(m):
        a = m.r("a0")
        vid = m.rd32(a)
        calls["add"] += 1
        if vid in SYSTEM:
            return 0x10005
        flag = rg[vid][2] if vid in rg else 1
        rg[vid] = [m.rd32(a + 8), m.rd32(a + 12), flag]
        return 0

    imports = {"memset": memset, "rtk_rg_cvlan_get": cvlan_get, "rtk_rg_cvlan_add": cvlan_add,
               "rtk_rg_cvlan_del": cvlan_del, "rtk_rg_portBasedCVlanId_get": lambda m: 1,
               "gDrvCtrl": 4}
    m, placed, _ = load_ko_section(path, elfmod, ".text.omci_MaintainVlanTable", imports)
    bss = next(a for i, a in placed.items() if elfmod_name(m.elf, i) == ".bss")
    plat = bss + 12             # gPlatformDb: the rule list's head at +0
    m.wr32(plat + 168, PON)
    m.wr32(plat + 184, 0)       # allPortMin
    m.wr32(plat + 188, 3)       # allPortMax
    m.wr32(plat + 204, EXT)
    m.wr32(plat + 284, 0)

    def rule(cfilter, cact, cvid, fvid):
        # l2_service_t: filter mode +44 (5: extended VLAN), C filter mode
        # +76 (4: untagged, 8: VID), filter C VID +64, C action +108 (1:
        # add), its VID +124, the UNI mask +172, the list node +176
        e = m.alloc(256)
        for o, v in ((44, 5), (76, cfilter), (64, fvid), (108, cact), (124, cvid), (172, LAN)):
            m.wr32(e + o, v)
        return e

    def run(rules, adds=4093):
        prev = plat
        m.wr32(plat, plat)
        for e in rules:
            m.wr32(prev if prev == plat else prev + 176, e + 176)
            prev = e
        m.wr32(prev if prev == plat else prev + 176, plat)
        del calls["del"][:]
        calls["add"] = 0
        mem, unt = m.alloc(4 * 4096), m.alloc(4 * 4096)
        m.call(KO_TEXT + 0xa0, [], until=KO_TEXT + 0x7a0,
               regs={"s0": 0, "s1": unt, "s2": mem, "v0": 1, "fp": 0})
        check(m.r("s1") == unt and m.r("s2") == mem, "the arrays' registers differ at the end")
        # once per VID 0..4094 but 4002 and 4008; none with no rules
        check(calls["add"] == adds, "rtk_rg_cvlan_add called %d times, want %d" % (calls["add"], adds))

    def want(step, vid, member, untag):
        check(vid in rg, "%s: VID %d is gone" % (step, vid))
        got = tuple(rg[vid][:2])
        check(got == (member, untag), "%s: VID %d member 0x%x untag 0x%x, want 0x%x 0x%x" % (
            (step, vid) + got + (member, untag)))

    add66 = rule(4, 1, 66, 0)           # untagged in, add C-VID 66
    add300 = rule(4, 1, 300, 0)         # untagged in, add C-VID 300 (RG's VLAN)
    f10 = rule(8, 0, 0, 10)             # C-VID 10 in, kept
    f66 = rule(8, 0, 0, 66)             # C-VID 66 in, kept: 66 now tagged
    out = []

    run([add66, f10, add300])
    want("rules added", 66, EXT | LAN | 1 << PON, LAN)
    want("rules added", 10, EXT | LAN | 1 << PON, 0)
    want("rules added", 4009, 0x19 | 1 << PON, LAN | CPU)
    want("rules added", 300, 0x19 | 1 << PON, LAN | CPU)
    want("rules added", 200, EXT | 1 << PON, 0)
    out.append("added: 66 untag 0x%x" % rg[66][1])

    run([f10])
    check(66 in calls["del"] and 10 in calls["del"] and 4009 not in calls["del"],
          "the run did not delete pf_rg's VLANs (66, 10) alone")
    want("rule 66 removed", 66, EXT | 1 << PON, 0)
    want("rule 66 removed", 4009, 0x19 | 1 << PON, LAN | CPU)
    # RG's own VLAN is never deleted: a LAN bit the OR put there stays
    # until reboot (docs/custom-firmware.md, The untag sets)
    want("rule 66 removed", 300, 0x19 | 1 << PON, LAN | CPU)
    out.append("removed: 0x%x" % rg[66][1])

    run([add66, f10])
    want("rule 66 back", 66, EXT | LAN | 1 << PON, LAN)
    run([f10, f66])
    want("66 tagged", 66, EXT | LAN | 1 << PON, 0)
    out.append("back: 0x%x, tagged: 0x%x" % (LAN, rg[66][1]))

    run([], adds=0)
    check(66 not in rg and 10 not in rg and 4009 in rg and 300 in rg,
          "no rules: pf_rg's VLANs are not all deleted, or RG's are")
    out.append("no rules: pf_rg's VLANs deleted, 4009 0x%x" % rg[4009][1])
    return ", ".join(out)


def elfmod_name(elf, i):
    d = elf.d
    shstr = elf.sh[struct.unpack_from(">H", d, 0x32)[0]]
    return cstr(d, shstr[4] + elf.sh[i][0])


def test_rate_limiter_pir(path, elfmod):
    """dot1_rate_limiter_drv_cfg_handler (0x2508), op 4 (set), with three
    Traffic Descriptor rows per call: what omci_wrapper_setDot1RateLimiter
    gets for each (port mask, type, rate, burst)."""
    cases = [  # (CIR, PIR, CBS, PBS) for the three rows of one call
        [(0, 3000, 0, 1500), (5000, 2000, 800, 100), (0, 0, 0, 0)],
        [(1000, 1000, 64, 64), (100, 200000, 9000, 10), (0xffffffff, 1, 1, 0xffffffff)],
    ]
    rows, sets = {}, []

    def td(m):
        tid = m.r("a0") & 0xffff
        if tid not in rows:
            return 1
        cir, pir, cbs, pbs = rows[tid]
        m.u.mem_write(m.r("a1"), struct.pack(">HHIIII", tid, 0, cir, pir, cbs, pbs))
        return 0

    def mask(m):
        m.wr32(m.r("a1"), 0x1)
        return 0

    def setrl(m):
        a = m.r("a0")
        sets.append(tuple(m.rd32(a + k) for k in (0, 4, 8, 12)))
        return 0

    imports = {"omci_is_traffic_descriptor_existed": td, "omci_wrapper_setDot1RateLimiter": setrl,
               "omci_get_pptp_eth_uni_port_mask_in_bridge": mask,
               "omci_get_eth_uni_port_mask_behind_veip": mask}
    m, addr = load_so(path, elfmod, imports)
    fn = addr["dot1_rate_limiter_drv_cfg_handler"]
    out = []
    for c in cases:
        rows.clear()
        del sets[:]
        for k, r in enumerate(c):
            rows[0x100 + k] = r
        new = m.alloc(16, struct.pack(">HHBBHHH", 1, 0x201, 1, 0, 0x100, 0x101, 0x102))
        old = m.alloc(16)
        m.call(fn, [old, new, 4, 0])
        check(len(sets) == 3, "%d calls to omci_wrapper_setDot1RateLimiter, want 3" % len(sets))
        for k, (r, s) in enumerate(zip(c, sets)):
            want = (0x1, k, max(r[0], r[1]), max(r[2], r[3]))
            check(s == want, "row %d CIR %d PIR %d CBS %d PBS %d: got port 0x%x type %d rate %d burst %d, "
                  "want rate %d burst %d" % ((k,) + r + s + want[2:]))
        out.append(" ".join("%d/%d" % (s[2], s[3]) for s in sets))
    return "rate/burst " + ", ".join(out)


def test_ext_vlan_off(path, elfmod):
    """ExtVlanTagOperCfgDataConnCheck (0x2bb0) with an Extended VLAN ME
    (171) row that matches the connection: the 2C3's returns 0 without
    attaching it (conn +48 untouched)."""
    row = {}

    def search(m):
        # MIB_AvlTreeSearch(class, 3): a tree with one node whose entry's
        # row is an ME 171 associated with the connection's ME (type 0:
        # association type 2, associated ME 0x101 at +28)
        if m.r("a1") != 3:
            return 0
        return row["tree"]

    imports = {"MIB_AvlTreeSearch": search}
    m, addr = load_so(path, elfmod, imports)
    r = m.alloc(64)
    m.u.mem_write(r + 2, b"\x02")
    m.u.mem_write(r + 28, struct.pack(">H", 0x101))
    entry = m.alloc(16)
    m.wr32(entry + 8, r)
    node = m.alloc(16)
    m.wr32(node, entry)
    tree = m.alloc(16)
    m.wr32(tree + 8, node)
    row["tree"] = tree
    me = m.alloc(16, struct.pack(">I", 171))
    conn = m.alloc(64)
    m.call(addr["ExtVlanTagOperCfgDataConnCheck"], [me, conn, 0x101, 0])
    check(m.r("v0") == 0, "returned %d, want 0" % m.r("v0"))
    check(m.rd32(conn + 48) == 0, "attached the ME 171 row (conn +48 = 0x%x)" % m.rd32(conn + 48))
    check(m.rd32(conn + 44) == 0, "wrote conn +44")
    return "returns 0, conn +44/+48 untouched"


TESTS = {"pf-rg-untag": test_pf_rg_untag, "rate-limiter-pir": test_rate_limiter_pir,
         "ext-vlan-off": test_ext_vlan_off}


def main(argv):
    if len(argv) != 2:
        die("usage: patch-emu.py <spec> <root>")
    pb, pe = load("patch-bin"), load("patch-elf")
    s = pb.spec_read(argv[0])
    name = s.get("emu")
    if name not in TESTS:
        die("%s: emu %s is not a test here (%s)" % (argv[0], name, " ".join(sorted(TESTS))))
    bad = 0
    for k, want in (("out", True), ("in", False)):
        path = os.path.join(argv[1], s[k])
        try:
            what, ok = TESTS[name](path, pe), True
        except Fail as e:
            what, ok = str(e), False
        if ok == want:
            print("patch-emu: %s: %s %s: %s" % (name, s[k], "passes" if ok else "fails, as it must", what))
        else:
            bad = 1
            sys.stderr.write("patch-emu: %s: %s %s: %s\n" % (
                name, s[k], "fails" if want else "passes, so the test does not catch the fault", what))
    sys.exit(bad)


if __name__ == "__main__":
    main(sys.argv[1:])
