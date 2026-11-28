"""Map P4-local BLE arrival and LR FFT callback timestamps to the handheld's reported UTC."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re

from lr_chip_frames import read
from lr_wall_clock import quantized_clock_bounds

MS_NS = 1_000_000
MS_WRAP = 1 << 32
ANCHOR = re.compile(r"anchor (before|after) (up|utc) (\d+) (\d+) (\d+)")


def bridge(anchors, operations, ppm):
    if not operations or any(a >= b for a, b in operations):
        raise ValueError("missing or reversed acquisition interval")
    if any(prev[1] > curr[0] for prev, curr in zip(operations, operations[1:])):
        raise ValueError("overlapping acquisition intervals")
    start, end = operations[0][0], operations[-1][1]
    bounds, counts = {}, {}
    for clock in ("up", "utc"):
        samples = []
        counts[clock] = {}
        for phase in ("before", "after"):
            probes = [p for side, name, *p in anchors if side == phase and name == clock]
            if len(probes) < 2 or probes[-1][2] <= probes[0][2]:
                raise ValueError(f"{clock}: need a clock transition {phase} acquisition")
            if ((phase == "before" and probes[-1][1] > start)
                    or (phase == "after" and probes[0][0] < end)):
                raise ValueError("references must bracket the complete acquisition")
            samples.extend(probes)
            counts[clock][phase] = len(probes)
        for prev, curr in zip(samples, samples[1:]):
            if prev[1] > curr[0] or prev[2] > curr[2]:
                raise ValueError(f"{clock}: clock discontinuity")
        bounds[clock] = quantized_clock_bounds(samples, start, end, ppm)
    a, b = bounds["up"]
    c, d = bounds["utc"]
    return (a-d, b-c), bounds, counts


def report(path, ppm):
    runs, owners = read(path)
    anchors, operations, counter_gaps, totals = [], [], Counter(), {}
    hold = None
    page_end = 0
    evidence = path.read_text(encoding="ascii").splitlines()
    for line in evidence:
        if line.startswith("anchor "):
            m = ANCHOR.fullmatch(line)
            if not m:
                raise ValueError("malformed clock probe")
            anchors.append((m[1], m[2], int(m[3]), int(m[4]), int(m[5])))
        elif line.startswith("operation "):
            a, b = map(int, line.split()[1:])
            operations.append((a, b))
        elif m := re.fullmatch(r"journal hold stored=(\d+) dropped=(\d+)", line):
            if hold is not None:
                raise ValueError("duplicate journal freeze")
            hold = {"retained": int(m[1]), "dropped_full": int(m[2])}
        elif m := re.fullmatch(r"journal page end=(\d+) stored=(\d+)", line):
            if (hold is None or int(m[2]) != hold["retained"]
                    or int(m[1]) != min(page_end+6, hold["retained"]) or int(m[1]) <= page_end):
                raise ValueError("inconsistent journal page")
            page_end = int(m[1])
        elif m := re.search(r"bench peer=(printer|flipper|strip) .* total=(\d+)$", line):
            if "[app lr_clock_bench]" in line and hold is None:
                raise ValueError("buffered owner report before freeze")
            peer, total = m[1], int(m[2])
            last = totals.get(peer, 0)
            if total <= last:
                raise ValueError("owner observation counter regressed")
            counter_gaps[peer] += total-last-1
            totals[peer] = total
    if (len(operations) != len(runs) or len(runs) != 6 or sum(len(r[2]) for r in runs) != 768
            or evidence[-1] != "complete sessions=6 frames=768 idle=1 dice=1"):
        raise ValueError("incomplete handheld trial")
    if hold is not None and (len(owners) != hold["retained"] or page_end != len(owners)
                             or any(counter_gaps.values())):
        raise ValueError("incomplete journal export")
    (low, high), bounds, counts = bridge(anchors, operations, ppm)
    low_us, high_us = low//1000, -(-high//1000)
    windows = []
    matched = []
    for (center, segments, frames), (a, b) in zip(runs, operations):
        first, last = frames[0][0], frames[-1][0]
        if first*1000 + bounds["up"][1] < a or last*1000 + bounds["up"][0] > b:
            raise ValueError("callback timestamps inconsistent with command timing")
        window = dict(center_hz=center, frames=len(frames), segments=segments,
                      first_callback_us=first, last_callback_us=last,
                      first_utc_us=[first + low_us, first + high_us],
                      last_utc_us=[last + low_us, last + high_us])
        windows.append(window)
        for name, ms in owners:
            base = first//1000
            at_us = 1000 * (base + (ms-base) % MS_WRAP)
            if first <= at_us and at_us+1000 <= last:
                matched.append(dict(peer=name, window=len(windows)-1, arrival_ms=ms,
                                    utc_us=[at_us + low_us, at_us+1000 + high_us]))
    return dict(clock="handheld reported UTC", assumed_max_rate_error_ppm_per_clock=ppm,
                probes=counts, acquisition_span_s=(operations[-1][1]-operations[0][0])/1e9,
                utc_minus_uptime_us=[low_us, high_us],
                utc_mapping_width_ms=(high-low)/MS_NS,
                host_minus_uptime_width_ms=(bounds["up"][1]-bounds["up"][0])/MS_NS,
                host_minus_utc_width_ms=(bounds["utc"][1]-bounds["utc"][0])/MS_NS,
                windows=windows, owner_reports_inside_callback_intervals=matched,
                owner_reports_logged=len(owners), journal=hold, owner_report_counter_gaps=dict(counter_gaps))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--ppm", type=int, default=100)
    args = parser.parse_args()
    try:
        print(json.dumps(report(args.log, args.ppm), indent=2))
    except (ValueError, OSError) as exc:
        parser.exit(2, f"Cannot map timestamps: {exc}\n")
