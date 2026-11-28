"""Summarize passive BLE SDK queue counters in the handheld FFT and reader-pause trials."""
import argparse
from collections import Counter, defaultdict
from itertools import permutations
import json
from pathlib import Path
from statistics import median


def depth(snapshot):
    pending = snapshot["accepted"] - snapshot["read"]
    if not 0 <= pending <= 8 or snapshot["held"] > snapshot["read"]:
        raise ValueError("invalid SDK queue or owner journal counts")
    return pending


def change(a, b):
    if a["lease"] <= 0 or a["lease"] != b["lease"]:
        raise ValueError("scan lease changed")
    delta = {k: b[k]-a[k] for k in ("ms", "accepted", "lost", "read", "held", "full")}
    if any(v < 0 for v in delta.values()) or delta["held"] + delta["full"] > delta["read"]:
        raise ValueError("regressing or inconsistent counters")
    depth(a)
    depth(b)
    return delta


def load(path, phase):
    records = [json.loads(s) for s in path.read_text(encoding="utf-8-sig").splitlines()]
    if len(records) < 3:
        raise ValueError("incomplete acquisition")
    initial, *rows, final = records
    if (initial["phase"] != "initial" or initial["board"] != "COM19" or initial["usb"] != "5B91081095"
            or "board=T-Display-P4" not in initial["version"] or initial["caps"] != "lora: chip LR2021, caps 0xFFB"
            or final["phase"] != "final" or final["dice"] is not True or any(r["phase"] != phase for r in rows)):
        raise ValueError("invalid hardware identity, ordering or completion")
    before, after = initial["stats"], final["stats"]
    sessions = 12 if phase == "visit" else 0
    if any(s["loaded"] != "0" or s["last"] != "ESP_OK" for s in (before, after)):
        raise ValueError("radio busy or unsuccessful recovery")
    for k, expected in (("sessions", sessions), ("uploads", sessions), ("frames", sessions*32), ("fail", 0)):
        if int(after[k])-int(before[k]) != expected:
            raise ValueError(f"inconsistent LR counter {k}")
    for prev, curr in zip(rows, rows[1:]):
        change(prev.get("recovered", prev["after"]), curr["before"])
    return rows


def workloads(rows):
    modes = ("idle", "summary", "bins")
    design = [(i, mode) for i, order in enumerate(permutations(modes)) for mode in order]
    if [(r["block"], r["mode"]) for r in rows] != design:
        raise ValueError("incomplete or unbalanced workload sequence")
    totals = defaultdict(Counter)
    durations = defaultdict(list)
    peak_losses = Counter()
    for r in rows:
        mode = r["mode"]
        result = r["result"]
        delta = change(r["before"], r["after"])
        if (not 3800 <= delta["ms"] <= 4500 or not 0 <= r["work_ms"] <= delta["ms"]
                or r["mhz"] != 2426 or (mode == "idle" and result)
                or (mode != "idle" and result["frames"] != 32)
                or (mode == "bins" and (result["chunks"] != 128 or result["callback_span_us"] <= 0))
                or (mode == "summary" and result["fps"] <= 0)):
            raise ValueError("visit differs from the benchmark workload")
        totals[mode].update(delta)
        durations[mode].append(r["work_ms"])
        peak_losses[mode] = max(peak_losses[mode], delta["lost"])
    result = {}
    for mode, counts in totals.items():
        offered = counts["accepted"] + counts["lost"]
        result[mode] = dict(counts, accounted=offered, visits=len(durations[mode]),
                            loss_percent=100*counts["lost"]/offered if offered else None,
                            max_lost_in_visit=peak_losses[mode], median_work_ms=median(durations[mode]))
    return result


def pauses(rows):
    values = defaultdict(list)
    for r in rows:
        wait = r["requested_ms"]
        a, b, c = r["before"], r["after"], r["recovered"]
        delta, resumed = change(a, b), change(b, c)
        if (wait not in (250, 500) or delta["ms"] < wait or delta["read"] or not resumed["read"]
                or delta["accepted"] > 8-depth(a)):
            raise ValueError("invalid paused-read control or missing recovery")
        values[wait].append((delta, depth(b), depth(c)))
    if {k: len(v) for k, v in values.items()} != {250: 6, 500: 6}:
        raise ValueError("incomplete reader-pause controls")
    report = {}
    for wait, items in values.items():
        durations = [delta["ms"] for delta, _, _ in items]
        report[wait] = dict(visits=len(items), duration_ms=[min(durations), max(durations)],
                            accepted=sum(delta["accepted"] for delta, _, _ in items),
                            lost=sum(delta["lost"] for delta, _, _ in items),
                            full_at_resume=sum(at_resume == 8 for _, at_resume, _ in items),
                            max_depth_after_recovery=max(recovered for _, _, recovered in items))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fft_trial", type=Path)
    parser.add_argument("pause_trial", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(dict(workloads=workloads(load(args.fft_trial, "visit")),
                              paused_reads=pauses(load(args.pause_trial, "pause"))), indent=2))
    except (ValueError, KeyError, OSError) as error:
        parser.exit(2, f"Cannot summarize queue measurements: {error}\n")
