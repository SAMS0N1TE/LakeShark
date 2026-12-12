"""Phase 6.5 audit: for a heard frequency, what the board can name offline today, and with the ULS packs (kind LIC).

usage: python -I uls_audit.py <text packs dir> <uls out dir> <sigid pack> <freqs builtin csv> <result dir>

Mirrors the firmware: text packs here (box holds the position, or within 0.5 deg), the 32 nearest systems of each kind,
the 10 nearest of those within 80 km, a frequency within 3 kHz (main/ls_sigid_ctx.c); service names from sigid rows
that list channels or a span of at most 1 MHz, and FREQS' built-in set; ULS packs here, nearest licence within 80 km
and 3 kHz (core/ls_uls.c). Writes <result dir>/audit.json, audit.md and one known-licence list per city for the
firmware host test (LS_ULS_LIST: hz lat lon call).
"""
import bisect
import json
import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import uls_lic as u

CITIES = [("Miami FL", 25.7743, -80.1937), ("Chicago IL", 41.8781, -87.6298), ("Los Angeles CA", 34.0522, -118.2437),
          ("Dallas TX", 32.7767, -96.7970), ("Seattle WA", 47.6062, -122.3321), ("Billings MT", 45.7833, -108.5007)]
COMMON = [151.625, 151.955, 151.82, 151.88, 151.94, 154.57, 154.6, 464.5, 464.55, 467.7625, 467.8125, 469.5, 469.55,
          462.5625, 462.675, 467.5625, 154.54, 155.34, 155.475, 154.28, 154.265, 154.295, 156.8, 157.1, 156.45, 161.975,
          162.4, 162.475, 162.55, 160.92, 161.37, 121.5, 122.8, 123.45, 152.24, 152.48, 157.74, 158.1, 929.6125, 931.9375,
          851.0125, 453.4, 460.5, 146.52, 144.39, 446.0, 27.185, 433.92, 915.0, 158.985]
NEAR_HZ = 3000
LICENSED_KM = 80.0
SYSTEMS = 10
PER_KIND = 32
KINDS = ["P25", "DMR", "NXDN", "FM", "AIR", "WX", "MAR", "HAM", "BC"]


def km(a_lat, a_lon, b_lat, b_lon):
    k = math.pi / 180
    dlat, dlon = (b_lat - a_lat) * k, (b_lon - a_lon) * k
    h = math.sin(dlat / 2) ** 2 + math.cos(a_lat * k) * math.cos(b_lat * k) * math.sin(dlon / 2) ** 2
    return 2 * 6371 * math.asin(min(1, math.sqrt(h)))


def box_near(box, lat, lon, margin):
    w, s, e, n = box
    return w - margin <= lon <= e + margin and s - margin <= lat <= n + margin


def load_text_packs(pdir, catalog):
    packs = {}
    for line in catalog.read_text(encoding="ascii").splitlines():
        f = line.split(" ")
        if len(f) == 8 and f[0] == "pack" and f[6].endswith(".txt"):
            packs[f[1]] = tuple(float(x) for x in f[3].split(","))
    return packs


def systems_of(path):
    sysd = {}
    order = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        v = line.split("|")
        if v[0] == "S" and len(v) >= 7 and v[2] in KINDS:
            try:
                s = {"id": v[1], "kind": v[2], "name": v[3], "lat": float(v[4]), "lon": float(v[5]),
                     "extra": v[7] if len(v) > 7 else "", "freqs": []}
            except ValueError:
                continue
            sysd[v[1]] = s
            order.append(s)
        elif v[0] == "F" and len(v) >= 5 and v[1] in sysd:
            try:
                sysd[v[1]]["freqs"].append((int(v[2]), v[4], v[5] if len(v) > 5 else ""))
            except ValueError:
                pass
    return order


def sigid_services(path):
    rows = []
    for line in Path(path).read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or "|" not in line:
            continue
        v = line.split("|")
        try:
            bw = max(float(x) for x in v[3].split("-")) if v[3] and v[3] != "*" else 25000
        except ValueError:
            bw = 25000
        for item in v[2].split(","):
            item = item.strip()
            if not item:
                continue
            try:
                if "-" in item:
                    a, b = (float(x) for x in item.split("-"))
                    if b - a <= 1.0:
                        rows.append((a * 1e6 - bw / 2, b * 1e6 + bw / 2, v[1]))
                else:
                    c = float(item) * 1e6
                    rows.append((c - max(bw / 2, NEAR_HZ), c + max(bw / 2, NEAR_HZ), v[1]))
            except ValueError:
                pass
    return rows


def builtin_names(path):
    out = []
    for line in Path(path).read_text(encoding="utf-8").splitlines()[1:]:
        v = line.split(",")
        try:
            out.append((float(v[0]) * 1e6, v[3]))
        except (ValueError, IndexError):
            pass
    return out


class UlsPacks:
    def __init__(self, udir):
        self.index = json.loads((udir / "index.json").read_text(encoding="utf-8"))
        self.udir = udir
        self.cache = {}

    def here(self, lat, lon):
        return [e for e in self.index if box_near(e["bbox"], lat, lon, 0)] or \
               [e for e in self.index if box_near(e["bbox"], lat, lon, 0.45)]

    def recs(self, pid):
        if pid not in self.cache:
            _d, recs = u.read_pack((self.udir / "packs" / (pid + ".bin")).read_bytes())
            self.cache[pid] = (recs, [r[0] for r in recs])
        return self.cache[pid]

    def find(self, hz, lat, lon, tol=NEAR_HZ, max_km=LICENSED_KM, cap=3):
        cands = []
        for e in self.here(lat, lon):
            recs, keys = self.recs(e["id"])
            i = bisect.bisect_left(keys, hz - tol)
            while i < len(recs) and recs[i][0] <= hz + tol:
                r = recs[i]
                d = km(lat, lon, r[1], r[2])
                if d <= max_km:
                    cands.append((d + abs(r[0] - hz) / 100.0, d, r))
                i += 1
        cands.sort(key=lambda c: c[0])
        out, seen = [], set()
        for _s, d, r in cands:
            key = (r[5], r[8], r[6], r[7])
            if key in seen:
                continue
            seen.add(key)
            out.append((d, r))
            if len(out) == cap:
                break
        return out, len(cands)


def text_named(systems, hz, lat, lon, per_kind=0):
    by_kind = {}
    for s in systems:
        by_kind.setdefault(s["kind"], []).append((km(lat, lon, s["lat"], s["lon"]), s))
    near = []
    for k, lst in by_kind.items():
        lst.sort(key=lambda x: x[0])
        if per_kind:
            near += [x for x in lst[:per_kind] if x[0] <= LICENSED_KM]
        else:
            near += lst[:PER_KIND]
    if not per_kind:
        near = sorted((x for x in near if x[0] <= LICENSED_KM), key=lambda x: x[0])[:SYSTEMS]
    for d, s in near:
        for f, mode, label in s["freqs"][:64]:
            if abs(f - hz) <= NEAR_HZ:
                return "%s (%s, %.0f km)" % (s["name"], s["kind"], d)
    return None


def service(hz, services, builtin):
    for a, b, label in services:
        if a <= hz <= b:
            return label
    for c, name in builtin:
        if abs(c - hz) <= NEAR_HZ:
            return name
    return None


def main():
    pdir, udir, sig, builtin_csv, res = (Path(a) for a in sys.argv[1:6])
    res.mkdir(parents=True, exist_ok=True)
    text_boxes = load_text_packs(pdir, pdir.parent / "catalog.txt")
    services = sigid_services(sig)
    builtin = builtin_names(builtin_csv)
    uls = UlsPacks(udir)
    rng = random.Random(20_261_211)
    totals = {"A": {"n": 0, "named_before": 0, "service_before": 0, "unknown_before": 0, "named_after": 0,
                    "service_after": 0, "unknown_after": 0, "named_text_fix": 0},
              "B": {"n": 0, "named_before": 0, "service_before": 0, "unknown_before": 0, "named_after": 0,
                    "service_after": 0, "unknown_after": 0, "top1": 0, "top3": 0, "named_text_fix": 0}}
    rows_out = []
    for city, lat, lon in CITIES:
        here = [pid for pid, box in text_boxes.items()
                if not pid.startswith(("lang-",)) and (box_near(box, lat, lon, 0) and (box[2] - box[0]) < 60)]
        systems = []
        for pid in here:
            p = pdir / (pid + ".txt")
            if p.exists():
                systems += systems_of(p)
        ulist = []
        for e in uls.here(lat, lon):
            recs, _k = uls.recs(e["id"])
            ulist += [r for r in recs if r[4] == "base" and not r[7] and km(lat, lon, r[1], r[2]) <= 25]
        sample, seen = [], set()
        rng.shuffle(ulist)
        for r in ulist:
            if (r[0], r[5]) in seen or r[0] in {x[0] for x in sample}:
                continue
            seen.add((r[0], r[5]))
            sample.append(r)
            if len(sample) == 40:
                break
        with open(res / ("known_%s.txt" % city.split()[0].lower()), "w", encoding="ascii", newline="\n") as kf:
            for r in sample:
                kf.write("%d %.5f %.5f %s\n" % (r[0], lat, lon, r[5]))
        for part, freqs in (("A", [(int(round(m * 1e6)), None) for m in COMMON]), ("B", [(r[0], r) for r in sample])):
            for hz, truth in freqs:
                t = totals[part]
                t["n"] += 1
                named = text_named(systems, hz, lat, lon)
                svc = service(hz, services, builtin)
                before = "named" if named else "service" if svc else "unknown"
                hits, n_all = uls.find(hz, lat, lon)
                named2 = text_named(systems, hz, lat, lon, per_kind=4)
                t["named_text_fix"] += bool(named or named2)
                after = "named" if named or named2 or hits else before
                t[before + "_before"] += 1
                t[after + "_after"] += 1
                who = ""
                if hits:
                    d, r = hits[0]
                    who = "%s %s %.0f km (%d)" % (r[5] or "individual", r[8] or r[6], d, n_all)
                if truth is not None:
                    calls = [r[5] for _d, r in hits]
                    t["top1"] += bool(calls) and calls[0] == truth[5]
                    t["top3"] += truth[5] in calls
                rows_out.append({"city": city, "part": part, "mhz": hz / 1e6, "before": before,
                                 "before_label": named or svc or "", "after": after, "uls": who,
                                 "truth": truth[5] if truth else ""})
    (res / "audit.json").write_text(json.dumps({"totals": totals, "rows": rows_out}, indent=1), encoding="utf-8")
    md = ["| part | n | named before | service only before | unknown before | named, 4 per kind | named with ULS | unknown with ULS |",
          "|---|---|---|---|---|---|---|---|"]
    for part, t in totals.items():
        n = t["n"] or 1
        md.append("| %s | %d | %d (%.0f%%) | %d (%.0f%%) | %d (%.0f%%) | %d (%.0f%%) | %d (%.0f%%) | %d (%.0f%%) |" % (
            part, t["n"], t["named_before"], 100 * t["named_before"] / n, t["service_before"],
            100 * t["service_before"] / n, t["unknown_before"], 100 * t["unknown_before"] / n,
            t["named_text_fix"], 100 * t["named_text_fix"] / n, t["named_after"],
            100 * t["named_after"] / n, t["unknown_after"], 100 * t["unknown_after"] / n))
    b = totals["B"]
    md.append("")
    md.append("Part B licence found: top1 %d/%d, top3 %d/%d" % (b["top1"], b["n"], b["top3"], b["n"]))
    (res / "audit.md").write_text("\n".join(md) + "\n", encoding="utf-8")
    print("\n".join(md))


if __name__ == "__main__":
    main()
