"""Round trip of uls_lic.py on a synthetic FCC ULS file set (no download): every rule checked on known licences.

usage: python -I test_uls_lic.py [<fixture out path>]
With a path, writes the Florida pack it builds there (the firmware host test reads it: bench/fixtures/uls_fixture.bin).
"""
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import box_check as bc
import uls_lic as u


def dms(v, pos, neg):
    a = abs(v)
    d = int(a)
    m = int((a - d) * 60)
    s = round(((a - d) * 60 - m) * 60, 1)
    return [str(d), str(m), str(s), pos if v >= 0 else neg]


def lo_row(usi, call, num, typ, lat, lon, city, st, rad=""):
    p = [""] * 30
    p[0], p[1], p[4], p[6], p[8], p[12], p[14], p[15] = "LO", str(usi), call, typ, str(num), city, st, rad
    p[19:23] = dms(lat, "N", "S")
    p[23:27] = dms(lon, "E", "W")
    return "|".join(p)


def fr_row(usi, call, loc, cls, mhz):
    p = [""] * 30
    p[0], p[1], p[4], p[6], p[8], p[10] = "FR", str(usi), call, str(loc), cls, "%.8f" % mhz
    return "|".join(p)


def em_row(usi, call, loc, mhz, em):
    p = [""] * 15
    p[0], p[1], p[4], p[5], p[7], p[9] = "EM", str(usi), call, str(loc), "%.8f" % mhz, em
    return "|".join(p)


def hd_row(usi, call, status, svc):
    p = [""] * 60
    p[0], p[1], p[4], p[5], p[6] = "HD", str(usi), call, status, svc
    return "|".join(p)


def en_row(usi, call, name, first, st, kind):
    p = [""] * 30
    p[0], p[1], p[4], p[5], p[7], p[8], p[17], p[23] = "EN", str(usi), call, "L", name, first, st, kind
    return "|".join(p)


LICENCES = [
    (1001, "WQAA001", "A", "PW", "ORANGE COUNTY BOARD OF COUNTY COMMISSIONERS", "", "G",
     [(1, "F", 28.54, -81.38, "ORLANDO", "FL", "")],
     [(1, "FB8", 851.0125, "8K10F1E"), (1, "FB8", 852.0125, "9K80D7W")]),
    (1002, "WQAA002", "A", "IG", "ACME SECURITY INCORPORATED", "", "C",
     [(1, "F", 28.60, -81.20, "OVIEDO", "FL", ""), (2, "M", 28.60, -81.20, "OVIEDO", "FL", "30")],
     [(1, "FB2", 464.5, "11K2F3E"), (2, "MO", 469.5, "11K2F3E"), (2, "MO", 464.5, "11K2F3E")]),
    (1003, "WQAA003", "A", "IG", "SMITH", "JOHN", "I",
     [(1, "F", 28.50, -81.40, "ORLANDO", "FL", "")],
     [(1, "FB", 464.5, "11K2F3E")]),
    (1004, "WQAA004", "A", "ZA", "GMRS FAMILY", "JANE", "I",
     [(1, "F", 28.54, -81.38, "ORLANDO", "FL", "")],
     [(1, "FB", 462.5625, "11K2F3E")]),
    (1005, "WQAA005", "A", "IG", "FAR AWAY TRUCKING CO", "", "C",
     [(1, "F", 30.33, -81.65, "JACKSONVILLE", "FL", "")],
     [(1, "FB", 464.5, "11K2F3E")]),
    (1006, "WQAA006", "A", "IG", "FLIPPED SIGN LLC", "", "C",
     [(1, "F", 28.40, 81.30, "KISSIMMEE", "FL", "")],
     [(1, "FB", 151.625, "11K2F3E")]),
    (1007, "WQAA007", "A", "IG", "WRONG STATE CORPORATION", "", "C",
     [(1, "F", 31.0, -100.0, "NOWHERE", "FL", "")],
     [(1, "FB", 154.54, "11K2F3E")]),
    (1009, "WQAA009", "E", "IG", "EXPIRED INC", "", "C",
     [(1, "F", 28.54, -81.38, "ORLANDO", "FL", "")],
     [(1, "FB", 154.6, "11K2F3E")]),
    (1010, "WQAA010", "A", "PW", "ORLANDO, CITY OF", "", "G",
     [(1, "F", 28.55, -81.37, "ORLANDO", "FL", "")],
     [(1, "FB2", 453.1, "7K60FXE"), (1, "FX1", 458.1, "7K60FXE")]),
]
PAGING = [
    (1008, "KNKA008", "A", "CD", "GULF PAGING COMPANY", "", "C",
     [(1, "F", 28.55, -81.35, "ORLANDO", "FL", "")],
     [(1, "FBB", 152.24, "15K0F2D")]),
]


def write_zip(path, lics):
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("HD.dat", "\n".join(hd_row(a, c, s, v) for a, c, s, v, *_r in lics) + "\n")
        z.writestr("EN.dat", "\n".join(en_row(a, c, n, f, l[0][5], k) for a, c, _s, _v, n, f, k, l, _q in lics) + "\n")
        z.writestr("LO.dat", "\n".join(lo_row(a, c, *x) for a, c, *_m, l, _q in lics for x in l) + "\n")
        z.writestr("FR.dat", "\n".join(fr_row(a, c, lo, cl, f) for a, c, *_m, q in lics for lo, cl, f, _e in q) + "\n")
        z.writestr("EM.dat", "\n".join(em_row(a, c, lo, f, e) for a, c, *_m, q in lics for lo, _cl, f, e in q) + "\n")


def build(dl, out, prev=None):
    from collections import defaultdict
    stats = defaultdict(int)
    per = defaultdict(list)
    for name in u.FILES:
        if (dl / name).exists():
            u.load(dl / name, per, stats)
    index = u.write_packs(per, out, prev, bc.Ref(), stats)
    return index, stats


def main():
    tmp = Path(tempfile.mkdtemp(prefix="uls_lic_test_"))
    try:
        dl = tmp / "dl"
        dl.mkdir()
        write_zip(dl / "l_LMpriv.zip", LICENCES)
        write_zip(dl / "l_paging.zip", PAGING)
        index, stats = build(dl, tmp / "a")
        assert [e["id"] for e in index] == ["uls-us-fl"], index
        assert stats["excluded licences ZA"] == 1, stats
        assert stats["dropped outside region"] == 1 and stats["fixed sign"] == 1, stats
        data = (tmp / "a" / "packs" / "uls-us-fl.bin").read_bytes()
        assert len(data) == index[0]["bytes"]
        _date, recs = u.read_pack(data)
        got = {(r[0], r[5]): r for r in recs}
        calls = {r[5] for r in recs}
        assert "WQAA004" not in calls and "WQAA007" not in calls and "WQAA009" not in calls, calls
        assert "WQAA003" not in calls, "an individual keeps no callsign"
        r = got[(851012500, "WQAA001")]
        assert r[3] == "P25" and r[4] == "base" and r[8] == "ORANGE COUNTY BOCC" and r[9] == "ORLANDO", r
        assert got[(852012500, "WQAA001")][3] == "P25P2"
        r = got[(464500000, "WQAA002")]
        assert r[3] == "NFM" and r[4] == "base" and r[8] == "ACME SECURITY INC", r
        r = got[(469500000, "WQAA002")]
        assert r[4] == "mobile" and r[10] == 30, r
        ind = [x for x in recs if x[7] == 1]
        assert len(ind) == 1 and ind[0][0] == 464500000 and ind[0][5] == "" and ind[0][8] == "" and ind[0][6] == "IG", ind
        r = got[(151625000, "WQAA006")]
        assert abs(r[2] + 81.30) < 1e-4, r
        assert got[(152240000, "KNKA008")][3] == "PAGER"
        assert got[(453100000, "WQAA010")][3] == "DMR" and got[(458100000, "WQAA010")][4] == "fixed"
        assert sum(1 for x in recs if x[0] == 464500000) == 3, "the mobile copy of a base frequency is not a record"
        index2, _s = build(dl, tmp / "b")
        assert (tmp / "b" / "packs" / "uls-us-fl.bin").read_bytes() == data, "the build is deterministic"
        old = bytearray(data)
        old[8:12] = (20200101).to_bytes(4, "little")
        (tmp / "a" / "packs" / "uls-us-fl.bin").write_bytes(bytes(old))
        index3, _s = build(dl, tmp / "c", tmp / "a")
        assert index3[0]["date"] == "20200101", "unchanged content keeps its date and bytes"
        assert (tmp / "c" / "packs" / "uls-us-fl.bin").read_bytes() == bytes(old)
        assert not bc.row_problems("uls-us-fl", ["LIC"], tuple(index[0]["bbox"]), bc.Ref())
        assert bc.row_problems("uls-us-fl", ["LIC"], (100.0, 20.0, 110.0, 30.0), bc.Ref()), "wrong side of the world"
        assert bc.row_problems("uls-us-fl", ["LIC"], (-180.0, 20.0, 180.0, 30.0), bc.Ref()), "spans the world"
        if len(sys.argv) > 1:
            Path(sys.argv[1]).write_bytes(data)
        print("PASS uls_lic: %d records, %d bytes, exclusions, individual, sign fix, region drop, paging, mobile, "
              "determinism, date keeping, box refusals" % (len(recs), len(data)))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
