"""Audit two independent single-center LR RSSI readings bracketed by a common host clock."""

import argparse
from collections import Counter
from itertools import permutations
import json
import math
from pathlib import Path
from statistics import median


BOARDS = ("COM19", "COM20")
CENTERS = (2412000000, 2437000000, 2462000000)


def separation(a, b):
    """Smallest and largest possible separation for two times in closed intervals."""
    sa, ea = a
    sb, eb = b
    if sa > ea or sb > eb:
        raise ValueError("reversed measurement envelope")
    return max(0, sa-eb, sb-ea), max(ea-sb, eb-sa)


def analyze(rows, limit_ms):
    if not math.isfinite(limit_ms) or limit_ms < 0:
        raise ValueError("expected a nonnegative finite time budget")
    limit = limit_ms * 1e6
    points = {}
    for board in BOARDS:
        start, = [r for r in rows if r["kind"] == "start" and r["board"] == board]
        end, = [r for r in rows if r["kind"] == "end" and r["board"] == board]
        samples = [r for r in rows if r["kind"] == "point" and r["board"] == board]
        if len(samples) != 36 or start["counters"]["loaded"] != "0" or end["counters"]["loaded"] != "0":
            raise ValueError("incomplete run or active patch at boundary")
        for field, expected in (("sweep_passes", len(samples)), ("points", sum(r["points"] for r in samples))):
            if int(end["counters"][field]) - int(start["counters"][field]) != expected:
                raise ValueError(f"{board} {field} counter mismatch")
        previous_end = 0
        for r in samples:
            if not previous_end <= r["sent_ns"] < r["end_ns"] or r["recovery"] != "ESP_OK":
                raise ValueError("invalid command interval or failed recovery")
            previous_end = r["end_ns"]
            if r["result"] == "ESP_OK" and not (r["points"] == 1 and math.isfinite(r["dbm"])
                                                 and r["sent_ns"] <= r["point_ns"] <= r["end_ns"]):
                raise ValueError("invalid point receipt")
            key = (r["block"], r["slot"], r["mode"], board)
            if key in points:
                raise ValueError("duplicate point")
            points[key] = r
    pairs = []
    previous_pair_end = 0
    for block, order in enumerate(permutations(CENTERS)):
        for slot, hz in enumerate(order):
            modes = ("parallel", "separated") if (block+slot) % 2 == 0 else ("separated", "parallel")
            for mode in modes:
                a, b = [points[block, slot, mode, board] for board in BOARDS]
                if a["hz"] != hz or b["hz"] != hz:
                    raise ValueError("center mismatch")
                if min(a["sent_ns"], b["sent_ns"]) < previous_pair_end:
                    raise ValueError("out-of-order or overlapping paired visits")
                previous_pair_end = max(a["end_ns"], b["end_ns"])
                if mode == "separated":
                    first, last = (a, b) if (block+slot) % 2 == 0 else (b, a)
                    if last["sent_ns"] - first["end_ns"] < 75_000_000:
                        raise ValueError("missing 75 ms control interval")
                p = dict(block=block, hz=hz, mode=mode, category="failed")
                if a["result"] == b["result"] == "ESP_OK":
                    lo, hi = separation((a["sent_ns"], a["point_ns"]), (b["sent_ns"], b["point_ns"]))
                    category = "outside" if lo > limit else "within" if hi <= limit else "uncertain"
                    p.update(category=category, min_ms=lo/1e6, max_ms=hi/1e6,
                             desktop_minus_handheld_db=b["dbm"]-a["dbm"])
                pairs.append(p)
    return pairs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--within-ms", type=float, required=True)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        rows = [json.loads(line) for line in args.capture.read_text(encoding="utf-8-sig").splitlines()]
        pairs = analyze(rows, args.within_ms)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(2, f"Cannot audit RSSI pairs: {exc}\n")
    if args.json:
        print(json.dumps(dict(within_ms=args.within_ms, pairs=pairs), indent=2))
        return
    print(f"[ LR RSSI / PAIRED CENTERS ]   host time budget {args.within_ms:g} ms")
    print("Schedule     MHz   Within  Uncertain  Outside  Failed  Median dB within")
    for mode in ("parallel", "separated"):
        for hz in CENTERS:
            group = [p for p in pairs if p["mode"] == mode and p["hz"] == hz]
            counts = Counter(p["category"] for p in group)
            diffs = [p["desktop_minus_handheld_db"] for p in group if p["category"] == "within"]
            diff = f"{median(diffs):+.2f}" if diffs else "--"
            print(f"{mode:10} {hz//1000000:5} {counts['within']:8} {counts['uncertain']:10} "
                  f"{counts['outside']:8} {counts['failed']:7} {diff:>17}")


if __name__ == "__main__":
    main()
