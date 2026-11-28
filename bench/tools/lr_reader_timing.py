"""Audit handheld passive BLE reader cadence during equal-frame FFT workloads."""
import argparse
from collections import Counter, defaultdict
from itertools import permutations
import json
from math import ceil
from pathlib import Path
from statistics import median

MODES = ("idle", "burst", "sustained")
FRAMES = {"idle": [], "pause": [], "burst": [32]*4, "sustained": [128]}


def visit(row):
    rows = row["rows"]
    if not 2 <= len(rows) < 256:
        raise ValueError("invalid or possibly truncated draw trace")
    mode = row["mode"]
    commands = row["commands"]
    if ([c["frames"] for c in commands] != FRAMES[mode] or
            any(not 0 < c["ms"] < 4000 or not 0 < c["fps"] < 1000 for c in commands)):
        raise ValueError("incomplete or incorrect FFT workload")
    gaps = []
    counts = Counter()
    missing = 0
    first = last = previous = None
    for values in rows:
        if len(values) != 9 or any(type(x) is not int or x < 0 for x in values):
            raise ValueError("expected two draw checkpoints and their validity flags")
        a, b, flags = values[:4], values[4:8], values[8]
        if flags > 3 or a[0] > b[0] or a[3] > b[3]:
            raise ValueError("invalid draw")
        missing += flags != 3
        for sample, valid in ((a, flags & 1), (b, flags & 2)):
            if not valid:
                continue
            t, accepted, lost, read = sample
            if not 0 <= accepted-read <= 8 or (last and any(x < y for x, y in zip(sample, last))):
                raise ValueError("queue depth or cumulative counters inconsistent")
            if first is None:
                first = sample
            last = sample
        if flags == 3:
            counts["loss_during_drain"] += b[2] - a[2]
        if previous:
            prev, prev_valid = previous
            gap = a[0]-prev[0]
            if gap < 0 or a[3] != prev[3]:
                raise ValueError("nonconsecutive drain passes")
            loss = offered = None
            if prev_valid and flags & 1:
                loss = a[2]-prev[2]
                offered = a[1]-prev[1]+loss
                counts["loss_between_drains"] += loss
                # During this interval the app made no reads. Reports above
                # the free slot count could not all have fit in this SDK queue.
                counts["beyond_free_slots"] += max(0, offered - (8 - (prev[1]-prev[3])))
            gaps.append((gap, offered, loss))
        previous = b, flags & 2
    if missing != row["missed"] or first is None or last[0] <= first[0]:
        raise ValueError("missing status count mismatch or no measured interval")
    measured_ms = last[0]-first[0]
    if not 3600 <= measured_ms <= 4400:
        raise ValueError("incomplete four-second observation")
    counts.update(accepted=last[1]-first[1], lost=last[2]-first[2], ms=measured_ms,
                  draws=len(rows), incomplete_status_draws=missing)
    counts["unlocated_losses"] = counts["lost"] - counts["loss_between_drains"] - counts["loss_during_drain"]
    if counts["unlocated_losses"] < 0 or counts["beyond_free_slots"] > counts["loss_between_drains"]:
        raise ValueError("inconsistent attribution")
    return counts, gaps, sum(c["ms"] for c in commands)


def summarize(records):
    initial, *rows, final = records
    if (initial["phase"] != "initial" or initial["usb"] != "5B91081095" or initial["board"] != "COM19"
            or "board=T-Display-P4" not in initial["version"] or initial["caps"] != "lora: chip LR2021, caps 0xFFB"
            or final["phase"] != "final" or final["dice"] is not True):
        raise ValueError("unverified receiver or incomplete session")
    design = [(block, mode) for block, order in enumerate(permutations(MODES)) for mode in order] + [(6, "pause")]
    if ([(r["block"], r["mode"]) for r in rows] != design or any(r["phase"] != "visit" for r in rows)
            or len({r["lease"] for r in rows}) != 1 or rows[0]["lease"] <= 0):
        raise ValueError("incomplete workload sequence or changed BLE lease")
    before, after = initial["stats"], final["stats"]
    if any(s["loaded"] != "0" or s["last"] != "ESP_OK" for s in (before, after)):
        raise ValueError("unsuccessful radio recovery")
    for key, delta in (("sessions", 30), ("uploads", 30), ("fail", 0), ("frames", 1536)):
        if int(after[key])-int(before[key]) != delta:
            raise ValueError("incorrect radio counter "+key)
    groups = defaultdict(list)
    for row in rows:
        groups[row["mode"]].append(visit(row))
    result = {}
    for mode, visits in groups.items():
        counts = Counter()
        gaps, elapsed = [], []
        for count, intervals, work in visits:
            counts.update(count)
            gaps.extend(intervals)
            elapsed.append(work)
        times = sorted(g[0] for g in gaps)
        bands = {}
        for label, low, high in (("up_to_50_ms", -1, 50), ("51_to_80_ms", 50, 80), ("over_80_ms", 80, float("inf"))):
            band = [g for g in gaps if low < g[0] <= high]
            known = [(offered, lost) for _, offered, lost in band if lost is not None]
            bands[label] = dict(intervals=len(band), with_status=len(known), offered=sum(v for v, _ in known),
                                lost=sum(v for _, v in known), intervals_with_loss=sum(v > 0 for _, v in known))
        result[mode] = dict(counts, visits=len(visits), offered_per_s=1000*(counts["accepted"]+counts["lost"])/counts["ms"],
                            median_command_ms=median(elapsed), median_gap_ms=median(times),
                            p95_gap_ms=times[ceil(.95*len(times))-1], max_gap_ms=max(times), gap_bands=bands)
    return result


def cost_estimate(timing, records):
    """Fit only the 2426 MHz training visits, then check the held-out acquisitions."""
    single = timing["sustained"]["median_command_ms"]
    four = timing["burst"]["median_command_ms"]
    # Each visit requested 128 frames. The four-command visit paid for three extra launches.
    fixed = (four-single)/3
    per_frame = (single-fixed)/128
    if fixed < 0 or per_frame <= 0:
        raise ValueError("training visits cannot determine a positive duration model")
    initial, *samples, final = records
    if (initial["phase"] != "initial" or initial["usb"] != "5B91081095" or initial["board"] != "COM19"
            or "board=T-Display-P4" not in initial["version"] or initial["caps"] != "lora: chip LR2021, caps 0xFFB"
            or final["phase"] != "final" or final["dice"] is not True):
        raise ValueError("unverified held-out run")
    for status in (initial["stats"], final["stats"]):
        if status["loaded"] != "0" or status["last"] != "ESP_OK":
            raise ValueError("unexpected final or initial radio state")
    expected = {(i, hz, n) for i in (0,1) for hz in (2402,2480) for n in (16,64,192,256)}
    if (len(samples) != len(expected) or {(r["cycle"], r["center_mhz"], r["frames"]) for r in samples} != expected
            or len({r["lease"] for r in samples}) != 1):
        raise ValueError("held-out grid or lease mismatch")
    for key, value in (("frames",2112), ("sessions",16), ("uploads",16), ("fail",0)):
        if int(final["stats"][key])-int(initial["stats"][key]) != value:
            raise ValueError("inconsistent held-out radio totals")
    checks = []
    for row in samples:
        actual = row["elapsed_ns"]/1e6
        if (row["phase"] != "sample" or row["segments"] != 4 or row["lease"] <= 0
                or not actual > 0 or not row["fps"] > 0 or not row["host_ms"] > 0):
            raise ValueError("invalid held-out command")
        predicted = fixed + row["frames"]*per_frame
        checks.append(dict(center_mhz=row["center_mhz"], frames=row["frames"], actual_ms=actual,
                           predicted_ms=predicted, error_ms=actual-predicted))
    absolute = [abs(c["error_ms"]) for c in checks]
    wait = initial.get("settle_ms", 0)
    if wait not in (0, 120):
        raise ValueError("unrecognized validation timing")
    return dict(pre_command_wait_ms=wait, fixed_ms_per_command=fixed, ms_per_frame=per_frame, median_abs_error_ms=median(absolute),
                max_abs_error_ms=max(absolute), max_abs_error_percent=max(
                    100*abs(c["error_ms"])/c["actual_ms"] for c in checks), validation=checks)


def fit_budget(cost, budget_ms):
    """Largest tested count that fit the budget on every held-out measurement."""
    if budget_ms <= 0:
        raise ValueError("budget must be positive")
    times = defaultdict(list)
    for sample in cost["validation"]:
        times[sample["frames"]].append(sample["actual_ms"])
    options = [{"frames": n, "worst_observed_ms_including_wait": max(times[n])+cost["pre_command_wait_ms"]}
               for n in sorted(times)]
    fitting = [r["frames"] for r in options if r["worst_observed_ms_including_wait"] <= budget_ms]
    return dict(budget_ms=budget_ms, largest_tested_count_that_fit=max(fitting, default=None), tested=options)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--validate-cost", type=Path, help="check estimated summary command duration against a held-out run")
    parser.add_argument("--budget-ms", type=int, help="with --validate-cost, find a tested frame count within this host time budget")
    args = parser.parse_args()
    try:
        records = [json.loads(s) for s in args.trace.read_text(encoding="utf-8-sig").splitlines()]
        summary = summarize(records)
        if args.budget_ms is not None and not args.validate_cost:
            raise ValueError("--budget-ms requires --validate-cost")
        if args.validate_cost:
            validation = [json.loads(s) for s in args.validate_cost.read_text(encoding="utf-8-sig").splitlines()]
            if not validation or records[0]["version"] != validation[0]["version"]:
                raise ValueError("firmware differs between training and validation")
            summary["fft_command_cost"] = cost_estimate(summary, validation)
            if args.budget_ms is not None:
                summary["frame_budget"] = fit_budget(summary["fft_command_cost"], args.budget_ms)
        print(json.dumps(summary, indent=2))
    except (ValueError, KeyError, TypeError, OSError) as exc:
        parser.exit(2, f"Cannot analyze reader timing: {exc}\n")
