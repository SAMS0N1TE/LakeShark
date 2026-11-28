"""Measure handheld RSSI timing from the three-mark Wi-Fi center trial."""
import argparse
from itertools import permutations
import json
from pathlib import Path
from statistics import median

from lr_peak_pair_bounds import envelope
from lr_rssi_pair_bounds import CENTERS


def measure(rows, ppm):
    if type(ppm) is not int or not 0 <= ppm < 1_000_000:
        raise ValueError("invalid clock rate allowance")
    start, *records, end = rows
    if (start["kind"] != "start" or end["kind"] != "end"
            or any(r["board"] != "COM19" for r in rows)
            or start["usb"] != "5B91081095" or "board=T-Display-P4 " not in start["version"]
            or "chip LR2021," not in start["caps"] or end["absent"] is not True
            or any(start[k] != end[k] for k in ("screen", "stats", "correction"))):
        raise ValueError("handheld identity or restoration check failed")
    schedule = [(block, slot, hz) for block, order in enumerate(permutations(CENTERS))
                for slot, hz in enumerate(order)]
    if len(records) != 4 * len(schedule):
        raise ValueError("incomplete handheld clock trial")
    peaks = []
    last_host = last_local = 0
    for visit, (block, slot, hz) in enumerate(schedule):
        tune, *marks = records[4*visit:4*visit+4]
        if (tune["kind"] != "tune" or any((r["block"], r["slot"], r["hz"]) != (block, slot, hz)
                                            for r in (tune, *marks))):
            raise ValueError("inconsistent tune schedule")
        for repeat, r in enumerate(marks):
            if (r["kind"] != "peak" or r["ordinal"] != len(peaks)+1 or r["repeat"] != repeat
                    or not last_local < r["t1_us"] < r["t2_us"] < r["t3_us"]
                    or not last_host <= r["sent_ns"] < r["end_ns"]
                    or not 1 <= r["reads"] <= 65535 or not -32768 < r["db10"] <= 32767):
                raise ValueError("invalid RSSI timing receipt")
            peaks.append(r)
            last_host, last_local = r["end_ns"], r["t3_us"]

    # The first and last mark in each visit calibrate the clock. The middle
    # mark contributes no calibration constraint and has its own host bracket.
    anchors = [r for r in peaks if r["repeat"] != 1]
    results = []
    for r in peaks:
        if r["repeat"] != 1:
            continue
        host = r["sent_ns"], r["end_ns"]
        target = dict(r, sent_ns=peaks[0]["sent_ns"], end_ns=peaks[-1]["end_ns"])
        # Predict from the independent anchors before using the target receipt.
        predicted_close = envelope(dict(target, t2_us=r["t3_us"]), anchors, ppm)
        predicted_peak = envelope(target, anchors, ppm)
        close = envelope(dict(r, t2_us=r["t3_us"]), anchors, ppm)
        peak = envelope(r, anchors, ppm)
        results.append(dict(block=r["block"], slot=r["slot"], hz=r["hz"], reads=r["reads"],
                            peak_dbm=r["db10"]/10, host_ns=host, predicted_close_ns=predicted_close,
                            predicted_peak_ns=predicted_peak, close_ns=close, peak_ns=peak,
                            closes_apart_us=r["t3_us"]-r["t2_us"], receipt_replayed=r["replayed"]))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--rate-ppm", type=int, default=1000)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        rows = [json.loads(s) for s in args.capture.read_text(encoding="utf-8-sig").splitlines()]
        visits = measure(rows, args.rate_ppm)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(2, f"Cannot audit handheld clock trial: {exc}\n")
    if args.json:
        print(json.dumps(dict(rate_ppm=args.rate_ppm, visits=visits), indent=2))
        return
    print(f"[ HANDHELD LR / WI-FI TIMING ]   +/-{args.rate_ppm} ppm   {len(visits)} held-out marks")
    print("Interval width (ms)        minimum   median   maximum   within 2 ms")
    for name, label in (("host_ns", "Host request/reply"), ("predicted_close_ns", "Close, anchors alone"),
                        ("close_ns", "Close with receipt"), ("predicted_peak_ns", "Peak, anchors alone"),
                        ("peak_ns", "Peak with receipt")):
        widths = [(v[name][1] - v[name][0])/1e6 for v in visits]
        print(f"{label:<25} {min(widths):8.2f} {median(widths):8.2f} {max(widths):9.2f}"
              f" {sum(w <= 2 for w in widths):13}")


if __name__ == "__main__":
    main()
