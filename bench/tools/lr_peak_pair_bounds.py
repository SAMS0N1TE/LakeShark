"""Bound paired handheld peak and desktop sweep RSSI readings using one host clock."""
import argparse
from itertools import permutations
import json
import re
from pathlib import Path
from statistics import median

from lr_rssi_pair_bounds import BOARDS, CENTERS, separation


def elapsed_ns(delta_us, ppm, lower):
    """Round outward for any board rate within +/- ppm relative to the host."""
    numerator = delta_us * 1_000_000_000
    denominator = 1_000_000 + (ppm if (delta_us >= 0) == lower else -ppm)
    return numerator // denominator if lower else -(-numerator // denominator)


def envelope(row, anchors, ppm):
    """The third peak's register reads are after close 2 and before close 3."""
    def at(stamp):
        start, end = row["sent_ns"], row["end_ns"]
        for anchor in anchors:
            # Close 2 and close 3 follow the request. Allow a whole microsecond
            # of relative quantization between target and anchor timestamps.
            dt = stamp - anchor["t2_us"] - 1
            start = max(start, anchor["sent_ns"] + elapsed_ns(dt, ppm, True))
            dt = stamp - anchor["t3_us"] + 1
            end = min(end, anchor["end_ns"] + elapsed_ns(dt, ppm, False))
        if end < start:
            raise ValueError("inconsistent clock anchors or rate allowance")
        return start, end
    return at(row["t2_us"])[0], at(row["t3_us"])[1]



def audit(rows, ppm):
    if not isinstance(ppm, int) or not 0 <= ppm < 1_000_000:
        raise ValueError("invalid clock rate allowance")
    counts = {}
    for board in BOARDS:
        start, = [r for r in rows if r["board"] == board and r["kind"] == "start"]
        end, = [r for r in rows if r["board"] == board and r["kind"] == "end"]
        if (start["screen"] != end["screen"] or not end["absent"] or
                start["correction"] != end["correction"] or
                any("loaded=0 " not in r["stats"] for r in (start, end))):
            raise ValueError("restoration check failed")
        counts[board] = [dict(re.findall(r"(\w+)=(\d+)\b", r["stats"])) for r in (start, end)]
    h, d = BOARDS
    peaks = [r for r in rows if r["kind"] == "peak"]
    stock = [r for r in rows if r["kind"] == "stock"]
    tunes = [r for r in rows if r["kind"] == "tune"]
    visits = [(b, s, hz) for b, order in enumerate(permutations(CENTERS)) for s, hz in enumerate(order)]
    if (len(peaks) != 54 or len(stock) != 54 or any(r["board"] != h for r in tunes)
            or [(r["block"], r["slot"], r["hz"]) for r in tunes] != visits):
        raise ValueError("incomplete capture")
    if any(before["fail"] != after["fail"] for before, after in counts.values()):
        raise ValueError("chip failure counters changed")
    before, after = counts[d]
    for field in ("points", "sweep_passes"):
        if int(after[field])-int(before[field]) != len(stock):
            raise ValueError("stock sweep counter mismatch")
    modes = list(permutations(("immediate", "centered", "separated")))
    delays = {r["delay_ms"] for r in peaks+stock}
    if len(delays) != 1 or min(delays) < 0:
        raise ValueError("inconsistent configured delay")
    results = []
    last_end = last_stamp = 0
    for i, (a, b) in enumerate(zip(peaks, stock)):
        block, slot, hz = visits[i // 3]
        mode = modes[(block+slot) % 6][i % 3]
        if any((r["block"], r["slot"], r["hz"], r["mode"]) != (block, slot, hz, mode)
               or r["sent_ns"] < last_end or r["sent_ns"] >= r["end_ns"] for r in (a, b)):
            raise ValueError("invalid paired visit or order")
        if (a["board"] != h or b["board"] != d or a["ordinal"] != i+1 or
                not last_stamp < a["t1_us"] < a["t2_us"] < a["t3_us"] or
                not 1 <= a["reads"] <= 65535 or not -32768 < a["db10"] <= 32767 or
                not b["sent_ns"] <= b["point_ns"] <= b["end_ns"] or
                not b["reply"].endswith("result=ESP_OK recovery=ESP_OK")):
            raise ValueError("invalid register-read evidence")
        last_end, last_stamp = max(a["end_ns"], b["end_ns"]), a["t3_us"]
        if mode == "separated":
            early, late = (a, b) if (block+slot) % 2 else (b, a)
            if late["sent_ns"] - early["end_ns"] < 75_000_000:
                raise ValueError("invalid separation control")
        desktop = b["sent_ns"], b["point_ns"]
        direct = separation((a["sent_ns"], a["end_ns"]), desktop)
        aligned = separation(envelope(a, peaks, ppm), desktop)
        results.append(dict(block=block, hz=hz, mode=mode, host_ns=direct, bounded_ns=aligned,
                            dispatch_offset_ns=a["sent_ns"]-b["sent_ns"]))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--rate-ppm", type=int, default=1000)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        rows = [json.loads(s) for s in args.capture.read_text(encoding="utf-8-sig").splitlines()]
        results = audit(rows, args.rate_ppm)
    except (OSError, KeyError, ValueError, TypeError) as error:
        parser.exit(2, f"Cannot audit peak readings: {error}\n")
    if args.json:
        print(json.dumps(dict(rate_ppm=args.rate_ppm, pairs=results), indent=2))
        return
    print(f"[ LR / PAIRED PEAK RSSI ]  board rate allowance +/-{args.rate_ppm} ppm")
    print("Schedule    Bounds    Pairs   Min lower ms  Median max ms  Worst max ms   Within 100 / 125 / 150 ms")
    for mode in ("immediate", "centered", "separated"):
        for field, label in (("host_ns", "host"), ("bounded_ns", "clock")):
            bounds = [r[field][1]/1e6 for r in results if r["mode"] == mode]
            minimum = min(r[field][0]/1e6 for r in results if r["mode"] == mode)
            counts = [sum(v <= limit for v in bounds) for limit in (100, 125, 150)]
            print(f"{mode:11} {label:7} {len(bounds):5} {minimum:14.2f} {median(bounds):14.2f} {max(bounds):13.2f}"
                  f"   {counts[0]:5} {counts[1]:4} {counts[2]:5}")


if __name__ == "__main__":
    main()
