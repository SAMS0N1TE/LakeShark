"""Compare single-sweep peaks and repeat observations in paired full-band LR2021 captures."""
import argparse
import json
import math
from pathlib import Path
from statistics import median

GRID = list(range(2402000000, 2480000001, 1000000))
BOARDS = ("COM19", "COM20")
CHANNELS = ((1, 2412), (6, 2437), (11, 2462))


def compare_rows(levels, sweeps, threshold):
    """Group successive readings at each frequency on a single receiver."""
    rows, remainder = divmod(len(levels[0]), sweeps)
    if not rows:
        raise ValueError("fewer sweeps than one complete row")
    counts = []
    for hz, series in zip(GRID, levels):
        peak_hits = mean_hits = 0
        for start in range(0, rows*sweeps, sweeps):
            samples = series[start:start+sweeps]
            peak = max(samples)
            relative_power = sum(10**((value-peak)/10) for value in samples) / sweeps
            mean = peak + 10*math.log10(relative_power)
            peak_hits += peak >= threshold
            mean_hits += mean >= threshold
        counts.append({"mhz": hz//1000000, "peak_hits": peak_hits, "mean_hits": mean_hits})
    return {"sweeps_per_row": sweeps, "rows": rows, "unused_sweeps": remainder,
            "bin_rows": rows*len(levels), "peak_hits": sum(b["peak_hits"] for b in counts),
            "mean_hits": sum(b["mean_hits"] for b in counts), "bins": counts}


def summarize(path, threshold, row_sweeps=None):
    if row_sweeps is not None and row_sweeps < 1:
        raise ValueError("sweeps per row must be positive")
    if not math.isfinite(threshold):
        raise ValueError("threshold must be finite")
    levels = {b: [[] for _ in GRID] for b in BOARDS}
    times = {b: [] for b in BOARDS}
    recovered = set()
    ends = {}
    first_start = None
    rounds = 0
    with path.open(encoding="utf-8") as source:
        for line in source:
            row = json.loads(line)
            if row["phase"] == "final":
                if "loaded=0 " in row["stats"] and "last=ESP_OK" in row["stats"]:
                    recovered.add(row["board"])
                continue
            if row["phase"] != "sample" or row["mode"] != "full-pair":
                continue
            if recovered or row["pair"] != rounds:
                raise ValueError("capture is incomplete or rounds are out of order")
            pair = row["receivers"]
            if len(pair) != 2 or {r["board"] for r in pair} != set(BOARDS):
                raise ValueError("expected one full sweep from each receiver")
            for sweep in pair:
                board = sweep["board"]
                points = sweep["points"]
                if [f for f, _ in points] != GRID:
                    raise ValueError(f"{board} frequency grid is incomplete or out of order")
                start, end = sweep["start_ns"], sweep["end_ns"]
                if end <= start or start < ends.get(board, start):
                    raise ValueError(f"{board} sweep time is invalid")
                first_start = start if first_start is None else min(first_start, start)
                ends[board] = end
                times[board].append((end-start)/1e6)
                for samples, (_, level) in zip(levels[board], points):
                    if not math.isfinite(level):
                        raise ValueError(f"{board} non-finite RSSI")
                    samples.append(level)
            rounds += 1
    if not rounds or recovered != set(BOARDS):
        raise ValueError("missing full-band pair or final radio recovery")
    result = {"threshold_dbm": threshold, "rounds": rounds,
              "elapsed_s": (max(ends.values())-first_start)/1e9, "receivers": {}}
    for board in BOARDS:
        bins = [{"mhz": hz//1000000, "hits": sum(v >= threshold for v in samples),
                 "peak_dbm": max(samples), "median_dbm": median(samples)}
                for hz, samples in zip(GRID, levels[board])]
        windows = []
        for channel, center in CHANNELS:
            subset = [b for b in bins if center-10 <= b["mhz"] < center+10]
            hits = sum(b["hits"] for b in subset)
            windows.append({"channel": channel, "first_mhz": subset[0]["mhz"],
                            "last_mhz": subset[-1]["mhz"], "hits": hits,
                            "samples": len(subset)*rounds, "peak_dbm": max(b["peak_dbm"] for b in subset),
                            "bins_ever_above": sum(b["hits"] > 0 for b in subset),
                            "bins_at_least_half": sum(b["hits"] * 2 >= rounds for b in subset)})
        result["receivers"][board] = {"median_sweep_host_ms": median(times[board]),
                                     "bins": bins, "wifi_reference_windows": windows}
        if row_sweeps is not None:
            result["receivers"][board]["row_comparison"] = compare_rows(levels[board], row_sweeps, threshold)
    return result


def print_table(report):
    print(f"{report['rounds']} sweeps per radio over {report['elapsed_s']:.2f} s. "
          f"Hit = sampled RSSI >= {report['threshold_dbm']:g} dBm.")
    for board, values in report["receivers"].items():
        title = "Handheld LR2021" if board == "COM19" else "Desktop Core2021"
        print(f"\n{title} / {values['median_sweep_host_ms']:.1f} ms median host sweep")
        print(" Wi-Fi  Sampled MHz   Hits/samples    Hit %   Peak dBm   Bins ever / >=half")
        for w in values["wifi_reference_windows"]:
            fraction = 100*w["hits"]/w["samples"]
            print(f" {w['channel']:>5}  {w['first_mhz']}-{w['last_mhz']}   "
                  f"{w['hits']:>5}/{w['samples']:<6}   {fraction:5.1f}   {w['peak_dbm']:8.1f}   "
                  f"{w['bins_ever_above']:>7} / {w['bins_at_least_half']}")
        if "row_comparison" in values:
            r = values["row_comparison"]
            print(f" {r['sweeps_per_row']} sweeps per row, {r['bin_rows']} frequency/row pairs: "
                  f"peak >= threshold {r['peak_hits']}, mean power >= threshold {r['mean_hits']}; "
                  f"{r['unused_sweeps']} trailing sweeps excluded.")
    print("\nEach window contains 20 narrowband samples per sweep. Hit % measures the share of "
          "sampled RSSI readings meeting the threshold. Packet airtime and source are unknown.")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("capture", type=Path, help="JSONL from the full-pair sweep bench")
    p.add_argument("--threshold", type=float, default=-75, help="inclusive RSSI threshold in dBm (default -75)")
    p.add_argument("--row-sweeps", type=int, help="compare peak and mean power across this many consecutive sweeps")
    p.add_argument("--json", action="store_true", help="include per-frequency results in machine-readable form")
    args = p.parse_args()
    try:
        report = summarize(args.capture, args.threshold, args.row_sweeps)
        if args.json:
            print(json.dumps(report, indent=2, allow_nan=False))
        else:
            print_table(report)
    except (OSError, KeyError, ValueError, TypeError) as exc:
        p.exit(2, f"{p.prog}: {exc}\n")
