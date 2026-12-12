"""Stage 1b: FCC ULS licensee packs (kind LIC): <out>/packs/uls-us-<st>[-n].bin and <out>/index.json.

One record per licensed transmit frequency and site of an active licence: base, fixed and other station classes
at their fixed locations, plus each licence's mobile-only frequencies at its mobile area (or its first site).
Sources: FCC ULS public access files l_LMpriv.zip, l_LMcomm.zip, l_paging.zip (public domain). No third-party data.
Left out: GMRS and amateur (personal licences, not in these files, and refused by service code if ever present).
Individual licensees: no name and no callsign, only the service code.

usage: python -I uls_lic.py <dl dir> <out dir> [<previous out dir>]
       python -I uls_lic.py --check <pack.bin>...      re-read packs and print their records (round trip)
       python -I uls_lic.py --merge <out dir> <v1 dir>   put the packs and their rows into v1/index.json (refresh.ps1)

File format (little-endian), PACK_SPEC.md section 3d:
  header 64 B  "LSUL" u8 version=1 u8 page_shift=8 u16 64 u32 date u32 n_rec u32 n_site u32 n_lic u32 str_bytes
               u32 off_page u32 n_page u32 off_rec u32 off_site u32 off_lic u32 off_str u32 0 u32 0 u32 0
  page index   n_page x u32: the frequency of the first record of each 256-record page
  records      n_rec x 12 B, sorted by frequency then position: u32 hz, i16 lat*100, i16 lon*100,
               u32 site | mode << 20 | class << 24
  sites        n_site x 16 B: i32 lat*1e5, i32 lon*1e5, u32 licence | radius_km << 20, u32 city string
  licences     n_lic x 20 B: char call[10], char svc[2], u8 flags (1 individual), u8 0, u32 name string, u16 0
  strings      NUL-terminated ASCII; offset 0 is the empty string
"""
import json
import math
import re
import struct
import sys
import time
import zipfile
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import box_check as bc

FILES = ("l_LMpriv.zip", "l_LMcomm.zip", "l_paging.zip")
FMIN, FMAX = 25_000_000, 1_000_000_000
EXCLUDE_SVC = {"ZA", "HA", "HV", "HB"}
PAGING_SVC = {"CD", "CG", "CR", "CB", "CO", "CP", "GS"}
MODES = ["", "NFM", "P25", "P25P2", "DMR", "NXDN", "DATA", "AM", "FM", "DIG", "PAGER"]
CLASSES = ["base", "fixed", "mobile", "other"]
MAX_BYTES = 1_500_000
LIMIT_W, LIMIT_H = 40.0, 30.0
LINK_DEG = 8
PAGE_SHIFT = 8
HEADER = struct.Struct("<4sBBHIIIIIIIIIIIIII")
REC = struct.Struct("<IhhI")
SITE = struct.Struct("<iiII")
LIC = struct.Struct("<10s2sBBI2x")
US_STATES = set("AL AK AZ AR CA CO CT DE DC FL GA HI ID IL IN IA KS KY LA ME MD MA MI MN MS MO MT NE NV NH NJ NM NY NC ND "
                "OH OK OR PA RI SC SD TN TX UT VT VA WA WV WI WY PR VI GU AS MP".split())

P25_PHASE1 = {"8K10F1E", "8K10F1D", "8K10F1W", "8K70D1W", "8K70D1E", "8K70D1D"}
P25_PHASE2 = {"9K80D7W", "9K80D7E", "9K80D7D"}
DMR_RE = re.compile(r"7K60F[17X][EDW]")
NXDN_RE = re.compile(r"(?:4K00|8K30)F[17][EDW]|4K00F2D")
F3E_RE = re.compile(r"(\d{1,3})K(\d{1,2})F3E")
AM_RE = re.compile(r"\d{1,3}[HK]\d{0,2}A3E")
DIG_RE = re.compile(r"\d{1,3}K\d{1,2}(?:D7|D1|G7|G1|F7|F1|FX|DX)[EWX]")
DATA_RE = re.compile(r"\d{1,3}K\d{1,2}[FGDA][127X]D")


def classify(designator):
    e = designator.strip().upper()
    if e in P25_PHASE2:
        return 3, 9
    if e in P25_PHASE1:
        return 2, 8
    if DMR_RE.fullmatch(e):
        return 4, 7
    if NXDN_RE.fullmatch(e):
        return 5, 6
    m = F3E_RE.fullmatch(e)
    if m:
        return (1, 4) if int(m.group(1)) <= 20 else (8, 3)
    if AM_RE.fullmatch(e):
        return 7, 3
    if DATA_RE.fullmatch(e):
        return 6, 2
    if DIG_RE.fullmatch(e):
        return 9, 2
    return 0, 0


def station_class(code):
    c = code.strip().upper()
    if c.startswith("FB"):
        return 0
    if c.startswith("FX"):
        return 1
    if c.startswith("MO") or c.startswith("MR"):
        return 2
    return 3


def ascii_clean(s, n):
    s = s.encode("ascii", "ignore").decode()
    s = re.sub(r"[|=;\r\n\t#\x00-\x1f]", " ", s)
    s = re.sub(r"\s+", " ", s).strip()
    return s[:n].strip()


ABBR = [("BOARD OF COUNTY COMMISSIONERS", "BOCC"), ("DEPARTMENT", "DEPT"), ("CORPORATION", "CORP"),
        ("INCORPORATED", "INC"), ("ASSOCIATION", "ASSN"), ("DISTRICT", "DIST"), ("AUTHORITY", "AUTH"),
        ("COMMUNICATIONS", "COMM"), ("UNIVERSITY", "UNIV"), ("INTERNATIONAL", "INTL"), ("SERVICES", "SVCS"),
        ("TRANSPORTATION", "TRANSP"), ("MUNICIPAL", "MUNI"), ("EMERGENCY", "EMERG"), ("MANAGEMENT", "MGMT"),
        ("COMPANY", "CO"), ("LIMITED LIABILITY COMPANY", "LLC")]


def abbr(name):
    up = name.upper()
    m = re.match(r"^(.*), (STATE|COUNTY|CITY|TOWN|VILLAGE) OF$", up)
    if m:
        up = "%s %s" % (m.group(1), m.group(2))
    for a, b in ABBR:
        up = re.sub(r"\b" + a + r"\b", b, up)
    return up


def deg(d, m, s, hemi):
    try:
        v = float(d or 0) + float(m or 0) / 60 + float(s or 0) / 3600
    except ValueError:
        return None
    return -v if hemi in ("S", "W") else v


def hz_of(txt):
    try:
        return int(round(float(txt) * 1_000_000))
    except ValueError:
        return 0


def default_radius(cls, hz):
    if cls == 1:
        return 15
    if hz < 300_000_000:
        return 40
    return 30 if hz < 700_000_000 else 25


def rows(zf, name):
    with zf.open(name) as f:
        for ln in f:
            yield ln.decode("latin1").rstrip("\r\n").split("|")


def load(path, out, stats):
    zf = zipfile.ZipFile(path)
    act = {}
    for p in rows(zf, "HD.dat"):
        if len(p) > 6 and p[5] == "A" and p[4] and p[1].isdigit():
            if p[6] in EXCLUDE_SVC:
                stats["excluded licences " + p[6]] += 1
                continue
            act[int(p[1])] = (sys.intern(p[4].strip()), sys.intern(p[6].strip()))
    fr = {}
    for p in rows(zf, "FR.dat"):
        if len(p) < 11 or not p[1].isdigit():
            continue
        usi = int(p[1])
        if usi not in act:
            continue
        hz = hz_of(p[10])
        if not FMIN <= hz <= FMAX:
            continue
        try:
            ln_ = int(p[6] or 0)
        except ValueError:
            continue
        if not 0 <= ln_ < 65536:
            continue
        v = ln_ << 2 | station_class(p[8])
        k = usi << 31 | hz
        old = fr.get(k)
        if old is None:
            fr[k] = v
        elif isinstance(old, int):
            if old != v:
                fr[k] = (old, v)
        elif v not in old:
            fr[k] = old + (v,)
    mode = {}
    cache = {}
    for p in rows(zf, "EM.dat"):
        if len(p) < 10 or not p[1].isdigit():
            continue
        k = int(p[1]) << 31 | hz_of(p[7])
        if k not in fr:
            continue
        m = cache.get(p[9])
        if m is None:
            m = cache[p[9]] = classify(p[9])
        old = mode.get(k)
        if old is None or m[1] > old[1]:
            mode[k] = m
    want = set()
    for k, v in fr.items():
        usi = k >> 31
        for x in ((v,) if isinstance(v, int) else v):
            want.add(usi << 16 | x >> 2)
    usis = {k >> 31 for k in fr}
    loc = {}
    first_fixed = {}
    for p in rows(zf, "LO.dat"):
        if len(p) < 27 or not p[1].isdigit() or not p[19]:
            continue
        usi = int(p[1])
        if usi not in usis:
            continue
        try:
            ln_ = int(p[8] or 0)
        except ValueError:
            continue
        lk = usi << 16 | ln_
        fixed = p[6].strip() != "M"
        if lk not in want and not fixed:
            continue
        la, lo = deg(p[19], p[20], p[21], p[22]), deg(p[23], p[24], p[25], p[26])
        if la is None or lo is None or not (-90 <= la <= 90 and -180 <= lo <= 180) or (la == 0 and lo == 0):
            continue
        try:
            rad = float(p[15]) if p[15] else 0.0
        except ValueError:
            rad = 0.0
        if fixed and (usi not in first_fixed or ln_ < first_fixed[usi]):
            first_fixed[usi] = ln_
        if lk in want or first_fixed.get(usi) == ln_:
            loc[lk] = (la, lo, sys.intern((p[12] or p[13]).strip()), sys.intern(p[14].strip()), rad, fixed)
    del want
    ent = {}
    for p in rows(zf, "EN.dat"):
        if len(p) < 24 or p[5] != "L" or not p[1].isdigit():
            continue
        usi = int(p[1])
        if usi in usis:
            ent[usi] = (p[7].strip(), p[23] == "I" or bool(p[8].strip()), sys.intern(p[17].strip()))
    n = 0
    for k, v in fr.items():
        usi, hz = k >> 31, k & 0x7FFFFFFF
        call, svc = act[usi]
        name, indiv, est = ent.get(usi, ("", True, ""))
        m = mode.get(k, (0, 0))[0]
        if svc in PAGING_SVC and m not in (2, 3, 4, 5):
            m = 10
        locs = sorted((v,) if isinstance(v, int) else v)
        has_base = any(x & 3 != 2 for x in locs)
        done = set()
        for x in locs:
            ln_, cls = x >> 2, x & 3
            if cls == 2 and has_base:
                continue
            L = loc.get(usi << 16 | ln_)
            rad = 0
            if L is None or (cls != 2 and not L[5]):
                if cls != 2:
                    stats["rows without a fixed place"] += 1
                    continue
                L = loc.get(usi << 16 | first_fixed.get(usi, -1)) if usi in first_fixed else None
                if L is None:
                    stats["mobile rows without a place"] += 1
                    continue
            elif L[4] > 0:
                rad = L[4]
            key = (round(L[0], 4), round(L[1], 4))
            if key in done:
                continue
            done.add(key)
            st = (L[3] or est).upper()
            out[st].append((L[0], L[1], hz, m, cls, call, "" if indiv else name, indiv, svc, L[2],
                            int(min(255, max(1, round(rad)))) if rad else default_radius(cls, hz)))
            n += 1
    stats["records " + path.name] = n
    stats["licences " + path.name] = len(act)
    return n


class Site:
    __slots__ = ("lat", "lon", "lic", "city", "rad", "recs")

    def __init__(self, lat, lon, lic, city, rad):
        self.lat, self.lon, self.lic, self.city, self.rad, self.recs = lat, lon, lic, city, rad, []

    def cost(self):
        return SITE.size + REC.size * len(self.recs) + 16


OUTLIERS = []


def make_sites(pid, recs, ref, stats):
    key = "us-" + pid.rsplit("-", 1)[1]
    sites = {}
    for lat, lon, hz, m, cls, call, name, indiv, svc, city, rad in recs:
        la, lo, how = ref.fix(key, lat, lon) if ref.has(key) else (lat, lon, "ok")
        if how == "out":
            tag = ("drop", call, round(lat, 4), round(lon, 4))
            if tag not in OUTLIERS_SEEN:
                OUTLIERS_SEEN.add(tag)
                OUTLIERS.append("%s dropped %.5f %.5f %s outside the region" % (pid, lat, lon, call))
            stats["dropped outside region"] += 1
            continue
        if how == "fixed":
            tag = ("fix", call, round(lat, 4), round(lon, 4))
            if tag not in OUTLIERS_SEEN:
                OUTLIERS_SEEN.add(tag)
                OUTLIERS.append("%s fixed %.5f %.5f -> %.5f %.5f (sign) %s" % (pid, lat, lon, la, lo, call))
            stats["fixed sign"] += 1
        lic = (call if not indiv else "", svc, 1 if indiv else 0, ascii_clean(abbr(name), 31) if not indiv else "")
        k = (lic, round(la, 5), round(lo, 5))
        s = sites.get(k)
        if s is None:
            s = sites[k] = Site(la, lo, lic, ascii_clean(city.upper(), 20), rad)
        s.rad = max(s.rad, rad)
        s.recs.append((hz, m, cls))
    for s in sites.values():
        s.recs = sorted(set(s.recs))
    return list(sites.values())


OUTLIERS_SEEN = set()


def clusters(sites):
    cells = defaultdict(list)
    for s in sites:
        cells[(math.floor(s.lat), math.floor(s.lon))].append(s)
    parent = {c: c for c in cells}

    def find(c):
        while parent[c] != c:
            parent[c] = parent[parent[c]]
            c = parent[c]
        return c
    for (a, b) in cells:
        for da in range(-LINK_DEG, LINK_DEG + 1):
            for db in range(-LINK_DEG, LINK_DEG + 1):
                o = (a + da, b + db)
                if o in cells:
                    parent[find(o)] = find((a, b))
    groups = defaultdict(list)
    for c, lst in cells.items():
        groups[find(c)].extend(lst)
    return sorted(groups.values(), key=len, reverse=True)


def regionize(pid, sites):
    sides = [sites]
    if any(s.lon > 90 for s in sites) and any(s.lon < -90 for s in sites):
        sides = [[s for s in sites if s.lon >= 0], [s for s in sites if s.lon < 0]]
    out = []
    for side in sides:
        comps = clusters(side)
        total = len(side)
        for i, c in enumerate(comps):
            if i and len(c) <= max(3, total // 200):
                for s in c:
                    OUTLIERS.append("%s dropped %.5f %.5f %s stray cluster" % (pid, s.lat, s.lon, s.lic[0]))
                continue
            out.append(c)
    return out


def extent(sites):
    la = [s.lat for s in sites]
    lo = [s.lon for s in sites]
    return max(lo) - min(lo), max(la) - min(la)


def split_sites(sites, limit):
    size = sum(s.cost() for s in sites) + 4096
    w, h = extent(sites)
    too_wide = w > LIMIT_W or h > LIMIT_H
    if (size <= limit and not too_wide) or len(sites) < 2:
        return [sites]
    la = [s.lat for s in sites]
    use_lon = (w / LIMIT_W >= h / LIMIT_H) if too_wide else (w * math.cos(math.radians(sum(la) / len(la))) >= h)
    ordered = sorted(sites, key=(lambda s: s.lon) if use_lon else (lambda s: s.lat))
    half, acc, cut = size / 2, 0, 1
    for i, s in enumerate(ordered):
        acc += s.cost()
        if acc >= half:
            cut = max(1, min(len(ordered) - 1, i + 1))
            break
    return split_sites(ordered[:cut], limit) + split_sites(ordered[cut:], limit)


def bbox_of(sites):
    w = s_ = 1e9
    e = n = -1e9
    for s in sites:
        dlat = s.rad / 111.0
        dlon = s.rad / (111.0 * max(0.2, math.cos(math.radians(s.lat))))
        w, e = min(w, s.lon - dlon), max(e, s.lon + dlon)
        s_, n = min(s_, s.lat - dlat), max(n, s.lat + dlat)
    return (max(-180, round(w, 2)), max(-90, round(s_, 2)), min(180, round(e, 2)), min(90, round(n, 2)))


def render(sites, date):
    strings = bytearray(b"\0")
    soff = {"": 0}

    def sref(t):
        if t not in soff:
            soff[t] = len(strings)
            strings.extend(t.encode("ascii") + b"\0")
        return soff[t]
    sites = sorted(sites, key=lambda s: (round(s.lat, 2), round(s.lon, 2), s.lic, s.city))
    lics, lidx = [], {}
    for s in sites:
        if s.lic not in lidx:
            lidx[s.lic] = len(lics)
            lics.append(s.lic)
    recs = []
    for i, s in enumerate(sites):
        for hz, m, cls in s.recs:
            recs.append((hz, int(round(s.lat * 100)), int(round(s.lon * 100)), i | m << 20 | cls << 24))
    recs.sort()
    assert len(sites) < (1 << 20) and len(lics) < (1 << 20)
    site_b = b"".join(SITE.pack(int(round(s.lat * 1e5)), int(round(s.lon * 1e5)), lidx[s.lic] | s.rad << 20,
                                sref(s.city)) for s in sites)
    lic_b = b"".join(LIC.pack(c.encode("ascii")[:10], svc.encode("ascii")[:2].ljust(2), fl, 0, sref(name))
                     for c, svc, fl, name in lics)
    rec_b = b"".join(REC.pack(*r) for r in recs)
    n_page = (len(recs) + (1 << PAGE_SHIFT) - 1) >> PAGE_SHIFT
    page_b = b"".join(struct.pack("<I", recs[i << PAGE_SHIFT][0]) for i in range(n_page))
    off_page = HEADER.size
    off_rec = off_page + len(page_b)
    off_site = off_rec + len(rec_b)
    off_lic = off_site + len(site_b)
    off_str = off_lic + len(lic_b)
    head = HEADER.pack(b"LSUL", 1, PAGE_SHIFT, HEADER.size, int(date), len(recs), len(sites), len(lics), len(strings),
                       off_page, n_page, off_rec, off_site, off_lic, off_str, 0, 0, 0)
    return head + page_b + rec_b + site_b + lic_b + bytes(strings), len(recs), len(lics)


def read_pack(data):
    (magic, ver, shift, hsize, date, n_rec, n_site, n_lic, n_str, off_page, n_page, off_rec, off_site, off_lic, off_str,
     *_r) = HEADER.unpack_from(data, 0)
    assert magic == b"LSUL" and ver == 1 and hsize == HEADER.size

    def s_at(o):
        return data[off_str + o:data.index(b"\0", off_str + o)].decode("ascii")
    sites = [SITE.unpack_from(data, off_site + i * SITE.size) for i in range(n_site)]
    lics = [LIC.unpack_from(data, off_lic + i * LIC.size) for i in range(n_lic)]
    out = []
    last = 0
    for i in range(n_rec):
        hz, la, lo, meta = REC.unpack_from(data, off_rec + i * REC.size)
        assert hz >= last
        last = hz
        if i % (1 << shift) == 0:
            assert struct.unpack_from("<I", data, off_page + (i >> shift) * 4)[0] == hz
        si = meta & 0xFFFFF
        slat, slon, sl, city = sites[si]
        assert abs(la - slat / 1000) <= 1 and abs(lo - slon / 1000) <= 1, (la, slat, lo, slon)
        call, svc, fl, _p, name = lics[sl & 0xFFFFF]
        out.append((hz, slat / 1e5, slon / 1e5, MODES[(meta >> 20) & 15], CLASSES[(meta >> 24) & 3],
                    call.rstrip(b"\0").decode(), svc.decode().strip(), fl, s_at(name), s_at(city), sl >> 20))
    return date, out


def write_packs(per_state, out_dir, prev_dir, ref, stats):
    packs = out_dir / "packs"
    packs.mkdir(parents=True, exist_ok=True)
    date = time.strftime("%Y%m%d")
    index = []
    for st in sorted(per_state):
        if st not in US_STATES:
            stats["rows outside US states"] += len(per_state[st])
            continue
        pid = "uls-us-" + st.lower()
        sites = make_sites(pid, per_state[st], ref, stats)
        if not sites:
            continue
        parts = []
        for comp in regionize(pid, sites):
            parts += split_sites(comp, MAX_BYTES)
        sized = []
        while parts:
            part = parts.pop()
            if len(part) > 1 and len(render(part, date)[0]) > MAX_BYTES:
                parts += split_sites(part, sum(x.cost() for x in part) // 2 + 4096)
            else:
                sized.append(part)
        parts = sized
        parts.sort(key=lambda p: (round(sum(s.lon for s in p) / len(p), 1), round(sum(s.lat for s in p) / len(p), 1)))
        was_split = prev_dir and not (prev_dir / "packs" / (pid + ".bin")).exists() and \
            (prev_dir / "packs" / (pid + "-1.bin")).exists()
        for i, part in enumerate(parts):
            name = pid if len(parts) == 1 and not was_split else "%s-%d" % (pid, i + 1)
            body, n_rec, n_lic = render(part, date)
            if prev_dir:
                old = prev_dir / "packs" / (name + ".bin")
                if old.exists():
                    ob = old.read_bytes()
                    odate = struct.unpack_from("<I", ob, 8)[0]
                    if ob[:8] + ob[12:] == body[:8] + body[12:]:
                        body = ob
                        date_used = str(odate)
                    else:
                        date_used = date
                else:
                    date_used = date
            else:
                date_used = date
            (packs / (name + ".bin")).write_bytes(body)
            box = bbox_of(part)
            why = bc.row_problems(name, ["LIC"], box, ref)
            if why:
                sys.exit("refusing %s %s: %s" % (name, box, "; ".join(why)))
            index.append({"id": name, "kinds": ["LIC"], "bbox": box, "bytes": len(body), "date": date_used,
                          "file": name + ".bin", "records": n_rec, "sites": len(part), "licences": n_lic})
    return index


def check(paths):
    for p in paths:
        date, recs = read_pack(Path(p).read_bytes())
        print("%s date %d records %d" % (p, date, len(recs)))
        for r in recs:
            print("%d %.5f %.5f %s %s %s %s %d %s|%s %d" % r)


def merge(udir, v1):
    lic = json.loads((udir / "index.json").read_text(encoding="utf-8"))
    index = json.loads((v1 / "index.json").read_text(encoding="utf-8"))
    taken = {e["id"] for e in index if e["kinds"] != ["LIC"]}
    clash = [e["id"] for e in lic if e["id"] in taken or not e["id"].startswith("uls-")]
    if clash:
        sys.exit("LIC ids clash with other packs: %s" % ", ".join(clash))
    names = {e["file"] for e in lic}
    for old in (v1 / "packs").glob("uls-*.bin"):
        if old.name not in names:
            old.unlink()
    rows = []
    for e in lic:
        data = (udir / "packs" / e["file"]).read_bytes()
        if len(data) != e["bytes"] or read_pack(data)[0] != int(e["date"]):
            sys.exit("%s: bytes or date do not match its index row" % e["id"])
        (v1 / "packs" / e["file"]).write_bytes(data)
        rows.append({k: e[k] for k in ("id", "kinds", "bbox", "bytes", "date", "file", "records", "sites", "licences")})
    keep = [e for e in index if e["kinds"] != ["LIC"]]
    (v1 / "index.json").write_text(json.dumps(sorted(keep + rows, key=lambda x: x["id"]), indent=1), encoding="utf-8")
    print("LIC packs:", len(rows), sum(r["bytes"] for r in rows), "bytes")


def main():
    if sys.argv[1] == "--check":
        check(sys.argv[2:])
        return
    if sys.argv[1] == "--merge":
        merge(Path(sys.argv[2]), Path(sys.argv[3]))
        return
    dl, out_dir = Path(sys.argv[1]), Path(sys.argv[2])
    prev_dir = Path(sys.argv[3]) if len(sys.argv) > 3 else None
    t0 = time.time()
    stats = defaultdict(int)
    per_state = defaultdict(list)
    for name in FILES:
        if (dl / name).exists():
            load(dl / name, per_state, stats)
            print(name, "%.0fs" % (time.time() - t0), flush=True)
        else:
            print("missing", name, flush=True)
    ref = bc.Ref()
    index = write_packs(per_state, out_dir, prev_dir, ref, stats)
    (out_dir / "index.json").write_text(json.dumps(index, indent=1), encoding="utf-8")
    (out_dir / "outliers.log").write_text("\n".join(OUTLIERS) + "\n", encoding="utf-8")
    total = sum(e["bytes"] for e in index)
    stats["packs"] = len(index)
    stats["bytes"] = total
    stats["records"] = sum(e["records"] for e in index)
    (out_dir / "stats.json").write_text(json.dumps(dict(sorted(stats.items())), indent=1), encoding="utf-8")
    print(json.dumps(dict(sorted(stats.items())), indent=1))
    print("%d packs, %d bytes, %.0fs" % (len(index), total, time.time() - t0))


if __name__ == "__main__":
    main()
