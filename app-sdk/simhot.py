"""Swap a running app's code in the simulator and keep what it was doing.

The simulator runs an app as a DLL (simapp.py). After an edit there are
two of them: the one running and the one just built. This module reads both
files' debug information (PE + DWARF 4/5, nothing else needed) and writes a
plan the simulator carries out between two frames:

    every variable the app keeps (globals, statics, statics inside functions,
    the SDK libraries' own) moves to its place in the new code by name, field
    by field, so a struct that gained a member keeps the others;
    a starting value you changed in the source takes effect at once instead;
    pointers into the old code (functions, tables, texts) follow to the new.

A struct that changed while the app holds memory of its own (malloc) cannot be
carried, since nothing says what that memory is: Plan.fresh names it and the
simulator then starts the app again.

It also turns an address inside an app DLL into a file and line, for crash
reports and for "which line drew this".
"""
import struct
from pathlib import Path

DW_FORM = {0x01: "addr", 0x03: "block2", 0x04: "block4", 0x05: "data2", 0x06: "data4", 0x07: "data8", 0x08: "string",
           0x09: "block", 0x0a: "block1", 0x0b: "data1", 0x0c: "flag", 0x0d: "sdata", 0x0e: "strp", 0x0f: "udata",
           0x10: "ref_addr", 0x11: "ref1", 0x12: "ref2", 0x13: "ref4", 0x14: "ref8", 0x15: "ref_udata", 0x17: "sec_offset",
           0x18: "exprloc", 0x19: "flag_present", 0x1a: "strx", 0x1b: "addrx", 0x1e: "data16", 0x1f: "line_strp",
           0x20: "ref_sig8", 0x21: "implicit_const", 0x22: "loclistx", 0x23: "rnglistx"}
(T_ARRAY, T_ENUM, T_POINTER, T_CU, T_STRUCT, T_SUBROUTINE, T_TYPEDEF, T_UNION, T_SUBRANGE, T_BASE, T_CONST, T_FUNC,
 T_VAR, T_VOLATILE, T_MEMBER) = (0x01, 0x04, 0x0f, 0x11, 0x13, 0x15, 0x16, 0x17, 0x21, 0x24, 0x26, 0x2e, 0x34, 0x35, 0x0d)
A_NAME, A_SIZE, A_STMT, A_LOW, A_HIGH, A_DECL, A_ENC, A_TYPE, A_LOC, A_MEMLOC, A_UPPER, A_COUNT, A_ORIGIN, A_SPEC, A_BITS, A_CDIR = (
    0x03, 0x0b, 0x10, 0x11, 0x12, 0x3c, 0x3e, 0x49, 0x02, 0x38, 0x2f, 0x37, 0x31, 0x47, 0x0d, 0x1b)
SIB = {T_CU}


class HotError(Exception):
    pass


def _uleb(b, i):
    r = s = 0
    while True:
        c = b[i]
        i += 1
        r |= (c & 127) << s
        s += 7
        if c < 128:
            return r, i


def _sleb(b, i):
    r = s = 0
    while True:
        c = b[i]
        i += 1
        r |= (c & 127) << s
        s += 7
        if c < 128:
            return (r - (1 << s) if c & 64 else r), i


def _cstr(b, i):
    e = b.index(b"\0", i)
    return b[i:e].decode("utf-8", "replace"), e + 1


class Die:
    __slots__ = ("tag", "at", "kids", "off")

    def __init__(self, tag, at, off):
        self.tag, self.at, self.kids, self.off = tag, at, [], off


class Image:
    """One app DLL: its sections, variables, functions, types and lines."""

    def __init__(self, path):
        self.path = Path(path)
        self.data = d = self.path.read_bytes()
        if d[:2] != b"MZ":
            raise HotError("%s is not a Windows program" % path)
        pe = struct.unpack_from("<I", d, 0x3c)[0]
        nsec, _, symtab, nsyms, opt = struct.unpack_from("<HIIIH", d, pe + 6)
        o = pe + 24
        if struct.unpack_from("<H", d, o)[0] != 0x20B:
            raise HotError("only 64-bit simulator apps can be swapped")
        self.base = struct.unpack_from("<Q", d, o + 24)[0]
        self.size = struct.unpack_from("<I", d, o + 56)[0]
        strings = symtab + nsyms * 18
        self.sections, self.by = [], {}
        for k in range(nsec):
            h = o + opt + 40 * k
            name = d[h:h + 8].rstrip(b"\0").decode("latin1")
            if name.startswith("/") and symtab:
                name = _cstr(d, strings + int(name[1:]))[0]
            vsize, rva, rsize, raw = struct.unpack_from("<IIII", d, h + 8)
            s = (name, rva, vsize, rsize, raw)
            self.sections.append(s)
            self.by[name] = s
        if ".debug_info" not in self.by:
            raise HotError("%s has no debug information" % self.path.name)
        self.dies, self.vars, self.funcs, self.kinds = {}, {}, [], {}
        self._read_info()
        self._lines = None

    def section(self, name):
        s = self.by.get(name)
        return self.data[s[4]:s[4] + min(s[2], s[3])] if s else b""

    def bytes_at(self, rva, n):
        """What the file starts with at rva (zeros in .bss)."""
        for name, at, vsize, rsize, raw in self.sections:
            if at <= rva < at + max(vsize, rsize):
                k = rva - at
                got = self.data[raw + k:raw + min(k + n, rsize)] if rsize and raw and k < rsize else b""
                return got + b"\0" * (n - len(got))
        return None

    # ---- DWARF

    def _read_info(self):
        info, abbrev = self.section(".debug_info"), self.section(".debug_abbrev")
        strs, lstrs = self.section(".debug_str"), self.section(".debug_line_str")
        tables = {}

        def abbrevs(off):
            if off in tables:
                return tables[off]
            t, i = {}, off
            while True:
                code, i = _uleb(abbrev, i)
                if not code:
                    break
                tag, i = _uleb(abbrev, i)
                kids = abbrev[i]
                i += 1
                spec = []
                while True:
                    a, i = _uleb(abbrev, i)
                    f, i = _uleb(abbrev, i)
                    c = None
                    if f == 0x21:
                        c, i = _sleb(abbrev, i)
                    if not a and not f:
                        break
                    spec.append((a, DW_FORM.get(f), c))
                t[code] = (tag, kids, spec)
            tables[off] = t
            return t

        i, self.cus = 0, []
        while i + 11 < len(info):
            start = i
            length = struct.unpack_from("<I", info, i)[0]
            if not length or length >= 0xfffffff0:
                break
            end = i + 4 + length
            ver = struct.unpack_from("<H", info, i + 4)[0]
            if ver >= 5:
                asize, aoff = info[i + 7], struct.unpack_from("<I", info, i + 8)[0]
                i += 12
            else:
                aoff, asize = struct.unpack_from("<I", info, i + 6)[0], info[i + 10]
                i += 11
            tab, stack, cu = abbrevs(aoff), [], None
            while i < end:
                off = i
                code, i = _uleb(info, i)
                if not code:
                    if stack:
                        stack.pop()
                    if not stack:
                        break
                    continue
                tag, kids, spec = tab[code]
                at = {}
                for a, form, const in spec:
                    if form == "strp":
                        v = _cstr(strs, struct.unpack_from("<I", info, i)[0])[0]
                        i += 4
                    elif form in ("data1", "ref1", "flag"):
                        v = info[i]
                        i += 1
                    elif form in ("data2", "ref2"):
                        v = struct.unpack_from("<H", info, i)[0]
                        i += 2
                    elif form in ("data4", "ref4", "sec_offset", "ref_addr"):
                        v = struct.unpack_from("<I", info, i)[0]
                        i += 4
                    elif form == "addr":
                        v = struct.unpack_from("<Q" if asize == 8 else "<I", info, i)[0]
                        i += asize
                    elif form == "exprloc" or form == "block":
                        n, i = _uleb(info, i)
                        v = info[i:i + n]
                        i += n
                    elif form == "flag_present":
                        v = 1
                    elif form == "implicit_const":
                        v = const
                    elif form == "string":
                        v, i = _cstr(info, i)
                    elif form == "line_strp":
                        v = _cstr(lstrs, struct.unpack_from("<I", info, i)[0])[0]
                        i += 4
                    elif form in ("udata", "ref_udata", "strx", "addrx", "loclistx", "rnglistx"):
                        v, i = _uleb(info, i)
                    elif form == "sdata":
                        v, i = _sleb(info, i)
                    elif form in ("data8", "ref8", "ref_sig8"):
                        v = struct.unpack_from("<Q", info, i)[0]
                        i += 8
                    elif form == "data16":
                        v = info[i:i + 16]
                        i += 16
                    elif form in ("block1", "block2", "block4"):
                        w = int(form[5])
                        n = int.from_bytes(info[i:i + w], "little")
                        v = info[i + w:i + w + n]
                        i += w + n
                    else:
                        raise HotError("debug information in a form Studio does not read")
                    if form and form.startswith("ref") and form not in ("ref_addr", "ref_sig8"):
                        v += start
                    at[a] = v
                die = Die(tag, at, off)
                self.dies[off] = die
                if stack:
                    stack[-1].kids.append(die)
                elif cu is None:
                    cu = die
                    self.cus.append(cu)
                if kids:
                    stack.append(die)
                elif not stack:
                    break
            i = end
        for cu in self.cus:
            self._collect(cu, Path(cu.at.get(A_NAME, "?").replace("\\", "/")).name, "")

    def _name(self, die):
        for a in (A_NAME, A_ORIGIN, A_SPEC):
            if a in die.at:
                return die.at[a] if a == A_NAME else self._name(self.dies[die.at[a]])
        return ""

    def _attr(self, die, a):
        while die is not None:
            if a in die.at:
                return die.at[a]
            die = self.dies.get(die.at.get(A_ORIGIN, die.at.get(A_SPEC)))
        return None

    def _collect(self, node, unit, scope):
        for d in node.kids:
            if d.tag == T_FUNC:
                name = self._name(d)
                if A_LOW in d.at and A_HIGH in d.at:
                    hi = d.at[A_HIGH]
                    lo = d.at[A_LOW]
                    self.funcs.append((lo - self.base, hi if hi < lo else hi - lo, name, unit))
                self._collect(d, unit, name)
            elif d.tag == T_VAR:
                loc = d.at.get(A_LOC)
                if isinstance(loc, bytes) and len(loc) == 9 and loc[0] == 3:
                    rva = struct.unpack("<Q", loc[1:])[0] - self.base
                    t = self._attr(d, A_TYPE)
                    name = self._name(d)
                    if t is not None and name and 0 < rva < self.size:
                        # A variable inlined into several places is one variable.
                        self.vars.setdefault((unit, scope, name), (rva, t))
            elif d.kids:
                self._collect(d, unit, scope)

    # ---- types

    def strip(self, t):
        """Past typedef, const and volatile: the DIE that says what it is (None: void)."""
        while t is not None:
            d = self.dies[t]
            if d.tag not in (T_TYPEDEF, T_CONST, T_VOLATILE):
                return d
            t = d.at.get(A_TYPE)
        return None

    def is_const(self, t):
        while t is not None:
            d = self.dies[t]
            if d.tag == T_CONST:
                return True
            if d.tag not in (T_TYPEDEF, T_VOLATILE, T_ARRAY):
                return False
            t = d.at.get(A_TYPE)
        return False

    def counts(self, d):
        out = []
        for k in d.kids:
            if k.tag == T_SUBRANGE:
                out.append(k.at[A_COUNT] if A_COUNT in k.at else k.at.get(A_UPPER, -1) + 1 if isinstance(k.at.get(A_UPPER, -1), int) else 0)
        return out or [0]

    def sizeof(self, t):
        d = t if isinstance(t, Die) else self.strip(t)
        if d is None:
            return 0
        if d.tag == T_POINTER:
            return d.at.get(A_SIZE, 8)
        if d.tag == T_ARRAY:
            n = 1
            for c in self.counts(d):
                n *= c
            return n * self.sizeof(d.at.get(A_TYPE))
        return d.at.get(A_SIZE, 0)

    def shape(self, t, depth=0, seen=()):
        """The type's layout as text: equal text, equal meaning of its bytes."""
        d = t if isinstance(t, Die) else self.strip(t)
        if d is None:
            return "void"
        if depth == 0 and d.off in self.kinds:
            return self.kinds[d.off]
        if d.tag == T_BASE:
            s = "b%d.%d" % (d.at.get(A_ENC, 0), d.at.get(A_SIZE, 0))
        elif d.tag == T_ENUM:
            s = "b7.%d" % d.at.get(A_SIZE, 4)
        elif d.tag == T_POINTER:
            s = "p"
        elif d.tag == T_ARRAY:
            s = "a%s(%s)" % (self.counts(d), self.shape(d.at.get(A_TYPE), depth + 1, seen))
        elif d.tag in (T_STRUCT, T_UNION):
            if d.at.get(A_DECL):
                s = "opaque " + d.at.get(A_NAME, "?")
            else:
                s = ("s" if d.tag == T_STRUCT else "u") + "%d{" % d.at.get(A_SIZE, 0) + ";".join(
                    "%s@%s%s:%s" % (k.at.get(A_NAME, ""), k.at.get(A_MEMLOC, 0), "b%s.%s" % (k.at.get(0x6b, ""), k.at[A_BITS]) if A_BITS in k.at else "",
                                    self.shape(k.at.get(A_TYPE), depth + 1, seen)) for k in d.kids if k.tag == T_MEMBER) + "}"
        else:
            s = "code"
        if depth == 0:
            self.kinds[d.off] = s
        return s

    def named_structs(self):
        """Every struct and typedef'd struct the app's own files define: name -> shape."""
        out = {}
        for cu in self.cus:
            for d in cu.kids:
                if d.tag in (T_STRUCT, T_UNION) and d.at.get(A_NAME) and not d.at.get(A_DECL):
                    out["struct " + d.at[A_NAME]] = self.shape(d)
                elif d.tag == T_TYPEDEF and d.at.get(A_TYPE) is not None:
                    t = self.strip(d.at[A_TYPE])
                    if t is not None and t.tag in (T_STRUCT, T_UNION) and not t.at.get(A_DECL):
                        out[d.at[A_NAME]] = self.shape(t)
        return out

    # ---- address -> function and line

    def line_of(self, rva):
        """(file, line, function, column) of an address in the code, or None."""
        fn = next((n for lo, size, n, _ in self.funcs if lo <= rva < lo + size), None)
        if fn is None:
            return None
        if self._lines is None:
            self._read_lines()
        import bisect
        k = bisect.bisect_right(self._lines, (rva, 1 << 40, "")) - 1
        if k < 0 or not self._lines[k][1]:
            return None
        return self._lines[k][2], self._lines[k][1], fn, self._lines[k][3]

    def _read_lines(self):
        b, lstrs, strs = self.section(".debug_line"), self.section(".debug_line_str"), self.section(".debug_str")
        rows, i = [], 0
        while i + 10 < len(b):
            n = struct.unpack_from("<I", b, i)[0]
            end = i + 4 + n
            ver = struct.unpack_from("<H", b, i + 4)[0]
            j = i + 6 + (2 if ver >= 5 else 0)
            hlen = struct.unpack_from("<I", b, j)[0]
            j += 4
            prog = j + hlen
            minlen = b[j]
            j += 2 if ver >= 4 else 1
            line_base, line_range, opbase = struct.unpack_from("<bBB", b, j + 1)
            j += 4
            lens = b[j:j + opbase - 1]
            j += opbase - 1
            dirs, files = [], []
            if ver >= 5:
                for out in (dirs, files):
                    fmt = []
                    nf = b[j]
                    j += 1
                    for _ in range(nf):
                        ct, j = _uleb(b, j)
                        fm, j = _uleb(b, j)
                        fmt.append((ct, DW_FORM.get(fm)))
                    count, j = _uleb(b, j)
                    for _ in range(count):
                        name, di = "", 0
                        for ct, fm in fmt:
                            if fm in ("line_strp", "strp"):
                                v = _cstr(lstrs if fm == "line_strp" else strs, struct.unpack_from("<I", b, j)[0])[0]
                                j += 4
                            elif fm == "string":
                                v, j = _cstr(b, j)
                            elif fm == "udata":
                                v, j = _uleb(b, j)
                            elif fm == "data16":
                                v, j = None, j + 16
                            elif fm == "data1":
                                v, j = b[j], j + 1
                            elif fm == "data2":
                                v, j = struct.unpack_from("<H", b, j)[0], j + 2
                            else:
                                raise HotError("line table in a form Studio does not read")
                            if ct == 1:
                                name = v
                            elif ct == 2:
                                di = v
                        out.append((name, di))
                dirs = [x[0] for x in dirs]
            else:
                dirs, files = [""], [("", 0)]
                while b[j]:
                    s, j = _cstr(b, j)
                    dirs.append(s)
                j += 1
                while b[j]:
                    s, j = _cstr(b, j)
                    di, j = _uleb(b, j)
                    _, j = _uleb(b, j)
                    _, j = _uleb(b, j)
                    files.append((s, di))
            def full(k):
                if not 0 <= k < len(files):
                    return "?"
                nm, di = files[k]
                p = Path(nm)
                if p.is_absolute() or not 0 <= di < len(dirs):
                    return p.as_posix()
                q = Path(dirs[di]) / nm
                return (q if q.is_absolute() or not dirs[0] else Path(dirs[0]) / q).as_posix()
            names = {}
            addr, fi, line, col, j = 0, 1, 1, 0, prog

            def emit():
                if fi not in names:
                    names[fi] = full(fi)
                rows.append((addr - self.base, line, names[fi], col))
            while j < end:
                op = b[j]
                j += 1
                if op >= opbase:
                    k = op - opbase
                    addr += (k // line_range) * minlen
                    line += line_base + k % line_range
                    emit()
                elif op == 0:
                    n2, j = _uleb(b, j)
                    sub = b[j]
                    if sub == 1:
                        rows.append((addr - self.base, 0, "", 0))
                        addr, fi, line, col = 0, 1, 1, 0
                    elif sub == 2:
                        addr = struct.unpack_from("<Q", b, j + 1)[0]
                    j += n2
                elif op == 1:
                    emit()
                elif op == 2:
                    v, j = _uleb(b, j)
                    addr += v * minlen
                elif op == 3:
                    v, j = _sleb(b, j)
                    line += v
                elif op == 4:
                    fi, j = _uleb(b, j)
                elif op == 5:
                    col, j = _uleb(b, j)
                elif op == 8:
                    addr += ((255 - opbase) // line_range) * minlen
                elif op == 9:
                    addr += struct.unpack_from("<H", b, j)[0]
                    j += 2
                else:
                    for _ in range(lens[op - 1]):
                        _, j = _uleb(b, j)
            i = end
        rows.sort(key=lambda r: (r[0], r[1] != 0))         # a unit's end mark before what starts there; the last row at an address holds
        self._lines = rows


# ------------------------------------------------------------------ the plan

SCALAR = {1: "u", 2: "u", 4: "f", 5: "i", 6: "i", 7: "u", 8: "u", 0x10: "u"}


class Plan:
    def __init__(self, old, new):
        self.old, self.new = old, new
        self.ops, self.maps, self.notes, self.fresh = [], [], [], None
        self.kept, self.edited, self.reset = [], [], []

    def words(self):
        """The plan as the simulator reads it (bench/shims/ls_lap_hot.c)."""
        out = ["H " + self.fresh] if self.fresh else []
        out += ["C %x %x %x" % o for o in _join(self.ops) if len(o) == 3]
        out += ["N %x %x %s%d %s%d" % o for o in self.ops if len(o) == 6]
        out += ["M %x %x %x" % m for m in self.maps]
        return "\n".join(out) + "\n"

    def summary(self):
        bits = []
        if self.edited:
            bits.append(", ".join(self.edited[:3]) + (" and %d more" % (len(self.edited) - 3) if len(self.edited) > 3 else "") + " took the new starting value")
        if self.reset:
            bits.append(", ".join(self.reset[:3]) + (" and %d more" % (len(self.reset) - 3) if len(self.reset) > 3 else "") + " starts over")
        return "; ".join(bits)


def _join(ops):
    """Neighbouring copies as one."""
    out = []
    for o in sorted(o for o in ops if len(o) == 3):
        if out and o[0] == out[-1][0] + out[-1][2] and o[1] == out[-1][1] + out[-1][2]:
            out[-1] = (out[-1][0], out[-1][1], out[-1][2] + o[2])
        else:
            out.append(o)
    return out


def _start_equal(p, a, b, n):
    """The two files start this memory the same (pointers compared by what they point at)."""
    x, y = p.old.bytes_at(a, n), p.new.bytes_at(b, n)
    if x == y and not _has_pointer(p.old, x):
        return True
    if x is None or y is None:
        return False
    for k in range(0, n - 7, 8):
        if x[k:k + 8] == y[k:k + 8] and not _has_pointer(p.old, x[k:k + 8]):
            continue
        u, v = struct.unpack("<QQ", x[k:k + 8] + y[k:k + 8])
        if not (p.old.base <= u < p.old.base + p.old.size and p.new.base <= v < p.new.base + p.new.size):
            return False
        if not _same_target(p, u - p.old.base, v - p.new.base):
            return False
    t = n & ~7
    return x[t:] == y[t:]


def _has_pointer(img, b):
    return any(img.base <= struct.unpack_from("<Q", b, k)[0] < img.base + img.size for k in range(0, len(b) - 7, 8))


def _where(img, rva):
    """What stands at an address: ('fn', unit, name, 0), ('var', ..., offset) or None (a text)."""
    for lo, size, name, unit in img.funcs:
        if lo <= rva < lo + size:
            return "fn", unit, name, rva - lo
    for (unit, scope, name), (at, t) in img.vars.items():
        if at <= rva < at + max(1, img.sizeof(t)):
            return "var", unit, scope + "/" + name, rva - at
    return None


def _same_target(p, a, b):
    x, y = _where(p.old, a), _where(p.new, b)
    if x or y:
        return x == y
    s, t = p.old.bytes_at(a, 256), p.new.bytes_at(b, 256)
    if s is None or t is None:
        return False
    if s.split(b"\0")[0] != t.split(b"\0")[0]:
        return False
    p.maps.append((a, b, len(s.split(b"\0")[0]) + 1))
    return True


def _move(p, ot, oa, nt, na, name, budget):
    old, new = p.old, p.new
    od, nd = old.strip(ot), new.strip(nt)
    if od is None or nd is None:
        return
    budget[0] -= 1
    if budget[0] < 0:
        p.reset.append(name)
        return
    same = old.shape(od) == new.shape(nd)
    size = new.sizeof(nd)
    if same and size == old.sizeof(od) and _start_equal(p, oa, na, size):
        p.ops.append((oa, na, size))
        return
    if od.tag != nd.tag and not {od.tag, nd.tag} <= {T_BASE, T_ENUM}:
        p.reset.append(name)
        return
    if nd.tag == T_STRUCT:
        fields = {k.at.get(A_NAME): k for k in od.kids if k.tag == T_MEMBER}
        for k in nd.kids:
            if k.tag != T_MEMBER:
                continue
            f = k.at.get(A_NAME)
            o = fields.get(f)
            if o is None or f is None:
                continue
            if A_BITS in k.at or A_BITS in o.at:
                if not same:
                    p.reset.append(name + "." + f)
                continue
            _move(p, o.at.get(A_TYPE), oa + o.at.get(A_MEMLOC, 0), k.at.get(A_TYPE), na + k.at.get(A_MEMLOC, 0),
                  name + "." + f, budget)
        return
    if nd.tag == T_ARRAY:
        oc, nc = old.counts(od), new.counts(nd)
        if oc[1:] != nc[1:]:
            p.reset.append(name)
            return
        inner = 1
        for c in nc[1:]:
            inner *= c
        oe, ne = od.at.get(A_TYPE), nd.at.get(A_TYPE)
        ostep, nstep, n = old.sizeof(oe), new.sizeof(ne), min(oc[0], nc[0]) * inner
        if old.shape(oe) == new.shape(ne) and _start_equal(p, oa, na, n * nstep):
            p.ops.append((oa, na, n * nstep))
            return
        for k in range(n):
            if budget[0] < 0:
                p.reset.append(name)
                return
            _move(p, oe, oa + k * ostep, ne, na + k * nstep, "%s[%d]" % (name, k), budget)
        return
    if nd.tag in (T_BASE, T_ENUM):
        osz, nsz = old.sizeof(od), new.sizeof(nd)
        x, y = old.bytes_at(oa, osz), new.bytes_at(na, nsz)
        ok, nk = SCALAR.get(od.at.get(A_ENC, 7)), SCALAR.get(nd.at.get(A_ENC, 7))
        if ok is None or nk is None or osz > 8 or nsz > 8:
            p.reset.append(name)
        elif _value(ok, x) != _value(nk, y):
            p.edited.append("%s = %s" % (name, _show(_value(nk, y))))
        elif ok == nk and osz == nsz:
            p.ops.append((oa, na, nsz))
        else:
            p.ops.append((oa, na, ok, osz, nk, nsz))
        return
    if nd.tag == T_POINTER:
        text = _text(new, new.bytes_at(na, 8))
        p.edited.append(name + (' = "%s"' % text if text is not None else ""))
        return
    p.reset.append(name)


def _text(img, raw):
    v = struct.unpack("<Q", raw)[0]
    if not img.base <= v < img.base + img.size or _where(img, v - img.base):
        return None
    s = img.bytes_at(v - img.base, 40).split(b"\0")[0]
    return s.decode("latin1") if s and all(32 <= c < 127 for c in s) else None


def _value(kind, raw):
    if kind == "f":
        return struct.unpack("<f" if len(raw) == 4 else "<d", raw)[0]
    return int.from_bytes(raw, "little", signed=kind == "i")


def _show(v):
    return "%g" % v if isinstance(v, float) else str(v)


def plan(old_path, new_path):
    """What to carry from the running DLL to the new one."""
    old = old_path if isinstance(old_path, Image) else Image(old_path)
    new = new_path if isinstance(new_path, Image) else Image(new_path)
    p = Plan(old, new)
    a, b = old.named_structs(), new.named_structs()
    changed = sorted(n for n in b if n in a and a[n] != b[n])
    if changed:
        p.fresh = "%s changed and the app holds memory of its own" % " and ".join(changed[:2])
    for key, (na, nt) in new.vars.items():
        unit, scope, name = key
        got = old.vars.get(key)
        if got is None:                                 # moved to another file: the one of that name, if there is one
            same = [k for k in old.vars if k[1:] == key[1:] and k not in new.vars]
            if len(same) != 1:
                continue
            got = old.vars[same[0]]
        oa, ot = got
        n = new.sizeof(nt)
        if not n:
            continue
        p.maps.append((oa, na, min(n, old.sizeof(ot)) or 1))
        if new.is_const(nt):
            continue
        ro = new.by.get(".rdata")
        if ro and ro[1] <= na < ro[1] + ro[2]:
            continue                                    # never written: the new file's value stands
        _move(p, ot, oa, nt, na, scope + "/" + name if scope else name, [4096])
        p.kept.append(name)
    at = {(unit, name): (lo, size) for lo, size, name, unit in new.funcs}
    for lo, size, name, unit in old.funcs:
        if (unit, name) in at:
            p.maps.append((lo, at[(unit, name)][0], 1))
    p.maps = sorted(set(p.maps))
    return p


# ------------------------------------------------------------- where and what

def places(img, rvas, app):
    """App DLL addresses, innermost first, as [{path, file, line, fn, mine}]."""
    out, app = [], Path(app).resolve()
    for a in rvas:
        at = img.line_of(a)
        if not at:
            continue
        f = Path(at[0])
        try:
            path = f.resolve().relative_to(app).as_posix()
        except (ValueError, OSError):
            path = None
        out.append({"path": path, "file": str(f), "line": at[1], "fn": at[2], "col": at[3]})
    return out


def variables(img, app):
    """The app's own variables that change: [(unit, scope, name, rva, size, type)], in source order."""
    import lap
    own = {p.name for p in lap.project_sources(Path(app))}
    ro = img.by.get(".rdata")
    out = []
    for (unit, scope, name), (rva, t) in img.vars.items():
        if unit in own and not img.is_const(t) and not (ro and ro[1] <= rva < ro[1] + ro[2]):
            out.append((unit, scope, name, rva, img.sizeof(t), t))
    return out


def type_name(img, t):
    stars, dims = "", ""
    while t is not None:
        d = img.dies[t]
        if A_NAME in d.at:
            return ("struct " if d.tag == T_STRUCT else "") + d.at[A_NAME] + stars + dims
        if d.tag == T_POINTER:
            stars += "*"
        elif d.tag == T_ARRAY:
            dims += "".join("[%d]" % c for c in img.counts(d))
        elif d.tag in (T_STRUCT, T_UNION, T_ENUM, T_SUBROUTINE):
            return {T_STRUCT: "struct", T_UNION: "union", T_ENUM: "enum", T_SUBROUTINE: "function"}[d.tag] + stars + dims
        t = d.at.get(A_TYPE)
    return "void" + stars + dims


def look(img, t, raw, rva, name, open_paths, path="", base=0, depth=0):
    """One variable as the page shows it: {name, path, type, value?, kind, rva, size, items?}.
    Structs and arrays list their items only when their path is open."""
    d = img.strip(t)
    path = path + ("." if path and not name.startswith("[") else "") + name
    out = {"name": name, "path": path, "type": type_name(img, t), "rva": rva, "size": img.sizeof(t), "kind": "?"}
    if d is None:
        return out
    if d.tag in (T_BASE, T_ENUM):
        kind = SCALAR.get(d.at.get(A_ENC, 7), "?")
        if kind != "?" and len(raw) <= 8 and raw:
            v = _value(kind, raw)
            out["kind"] = "bool" if d.at.get(A_ENC) == 2 else kind
            out["value"] = v if v == v and abs(v) != float("inf") else str(v)
            if d.tag == T_ENUM:
                out["word"] = next((k.at.get(A_NAME) for k in d.kids if k.at.get(0x1c) == v), None)
        return out
    if d.tag == T_POINTER:
        v = int.from_bytes(raw, "little")
        out.update(kind="p", value="NULL" if not v else _pointee(img, v - base) or "0x%x" % v)
        return out
    if d.tag == T_ARRAY:
        counts, e = img.counts(d), d.at.get(A_TYPE)
        ed, step = img.strip(e), img.sizeof(e)
        if len(counts) == 1 and ed is not None and ed.tag == T_BASE and ed.at.get(A_ENC) in (6, 8) and step == 1 \
                and "uint8" not in type_name(img, e) and "unsigned" not in type_name(img, e):
            out.update(kind="s", value=raw.split(b"\0")[0].decode("utf-8", "replace"))
            return out
        out.update(kind="{", value="%d items" % counts[0])
        if path in open_paths and depth < 8:
            for c in counts[1:]:
                step *= c
            out["items"] = [look_part(img, d, e, counts, raw[k * step:(k + 1) * step], rva + k * step, "[%d]" % k,
                                      open_paths, path, base, depth) for k in range(min(counts[0], 128))]
        return out
    if d.tag in (T_STRUCT, T_UNION):
        members = [k for k in d.kids if k.tag == T_MEMBER]
        out.update(kind="{", value="%d fields" % len(members))
        if path in open_paths and depth < 8:
            out["items"] = []
            for k in members:
                at, n = k.at.get(A_MEMLOC, 0), img.sizeof(k.at.get(A_TYPE))
                if A_BITS in k.at:
                    bit = k.at.get(0x6b, 0)
                    v = int.from_bytes(raw, "little") >> bit & ((1 << k.at[A_BITS]) - 1)
                    out["items"].append({"name": k.at.get(A_NAME, ""), "path": path + "." + k.at.get(A_NAME, ""), "kind": "bits",
                                         "type": type_name(img, k.at.get(A_TYPE)) + ":%d" % k.at[A_BITS], "value": v})
                    continue
                out["items"].append(look(img, k.at.get(A_TYPE), raw[at:at + n], rva + at, k.at.get(A_NAME, "(unnamed)"),
                                         open_paths, path, base, depth + 1))
    return out


def look_part(img, d, e, counts, raw, rva, name, open_paths, path, base, depth):
    """One element of an array; a row of a two-dimensional one is an array itself."""
    if len(counts) == 1:
        return look(img, e, raw, rva, name, open_paths, path, base, depth + 1)
    here = path + name
    out = {"name": name, "path": here, "type": type_name(img, e) + "".join("[%d]" % c for c in counts[1:]), "rva": rva,
           "size": len(raw), "kind": "{", "value": "%d items" % counts[1]}
    if here in open_paths and depth < 8:
        step = len(raw) // max(1, counts[1])
        out["items"] = [look_part(img, d, e, counts[1:], raw[k * step:(k + 1) * step], rva + k * step, "[%d]" % k,
                                  open_paths, here, base, depth + 1) for k in range(min(counts[1], 128))]
    return out


def _pointee(img, rva):
    if not 0 <= rva < img.size:
        return None
    got = _where(img, rva)
    if got:
        return got[2].lstrip("/") + ("" if got[0] == "var" else "()")
    s = img.bytes_at(rva, 48)
    s = s.split(b"\0")[0] if s else b""
    return '"%s"' % s.decode("latin1") if s and all(32 <= c < 127 for c in s) else None


def poke(kind, size, value):
    """Hex for the simulator's poke, from what was typed."""
    if kind == "f":
        return struct.pack("<f" if size == 4 else "<d", float(value)).hex()
    if kind == "bool":
        return "01" if str(value).strip().lower() in ("1", "true", "on", "yes") else "00"
    if kind == "s":
        b = str(value).encode("utf-8")[:size - 1]
        return (b + b"\0" * (size - len(b))).hex()
    v = int(str(value).strip(), 0) if not isinstance(value, float) else int(value)
    lo, hi = (-(1 << size * 8 - 1), (1 << size * 8 - 1) - 1) if kind == "i" else (0, (1 << size * 8) - 1)
    return max(lo, min(hi, v)).to_bytes(size, "little", signed=kind == "i").hex()


if __name__ == "__main__":
    import sys
    import time
    t = time.time()
    q = plan(sys.argv[1], sys.argv[2])
    print(q.fresh or "", q.summary(), "%d variables, %d copies, %d pointers, %.2f s" % (len(q.kept), len(q.ops), len(q.maps), time.time() - t))
