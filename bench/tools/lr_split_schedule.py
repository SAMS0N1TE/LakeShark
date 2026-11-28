"""Audit handheld FFT revisits and concurrent desktop callback spans in a two-radio BLE-center trial."""

import argparse
from collections import Counter
from itertools import permutations
import json
from pathlib import Path
import re
import shutil
from statistics import median
import sys
import time

from lr_chip_frames import OWNER
from lr_ble_queue import change, depth
from lr_rotation import CENTERS, event_us, journal


# Expected desktop frame count and dispatch delay (ms) for each recorded mode.
PARKED_BURSTS = {
    "split": (128, 0), "split256": (256, 0), "split288": (288, 0),
    "early272": (272, 0), "delay272": (272, 91),
    "midshot": (272, 91), "endshot": (272, 91), "mid312": (312, 91),
    "midqueue": (272, 91), "queue280": (280, 91),
}


def host_ns(us, ppm):
    """Allow one microsecond for timer quantization, then bound host duration."""
    return max(0, us - 1) * 1_000_000_000 // (1_000_000 + ppm)


def desktop_span(row, ppm):
    # The stock summary prints (frames - 1) / callback duration to 0.1 Hz.
    m = re.search(r"\bfps=(\d+)\.(\d)\b", row["reply"])
    if not m or row["frames"] < 2:
        raise ValueError("missing desktop callback rate")
    tenths = 10 * int(m[1]) + int(m[2])
    if tenths == 0:
        raise ValueError("zero desktop callback rate")
    min_us = (row["frames"] - 1) * 20 * 1_000_000 // (2 * tenths + 1)
    return host_ns(min_us, ppm)


def min_overlap(a, b):
    """Minimum overlap of two spans of at least d ns inside [s,e] host windows."""
    sa, ea, da = a
    sb, eb, db = b
    if da < 0 or db < 0 or da > ea - sa or db > eb - sb:
        raise ValueError("callback duration exceeds host command interval")
    return max(0, min(da, db, sa + da - (eb - db), sb + db - (ea - da)))


def timeline_bar(visits, start, end, columns, until, ppm):
    """Mark only entire displayed cells that fit inside a guaranteed callback window."""
    cells = [" "] * columns
    for r in visits:
        s, e = r["sent_ns"], r["end_ns"]
        d = 0
        if r["kind"] in ("hand", "desk") and r["result"] == "ESP_OK":
            d = host_ns(r["last_us"] - r["first_us"], ppm) if r["kind"] == "hand" else desktop_span(r, ppm)
        for i in range(columns):
            left = start + (end - start) * i // columns
            right = start + (end - start) * (i + 1) // columns
            if right > until or left >= e or right <= s:
                continue
            if r["kind"] == "screen":
                cells[i] = "+"
            elif r["kind"] == "status":
                cells[i] = "?"
            elif e - d <= left and right <= s + d:
                cells[i] = "="
            elif cells[i] == " ":
                cells[i] = "."
    return "".join(cells)


def replay(rows, report, block):
    live = sys.stdout.isatty()
    width = min(90, max(12, shutil.get_terminal_size((80, 24)).columns - 15))
    labels = {
        "solo": "Handheld only",
        "split": "Desktop 2 x 128",
        "split256": "Desktop 1 x 256",
        "split288": "Desktop 1 x 288",
        "early272": "Desktop 272, immediate",
        "delay272": "Desktop 272, +91 ms",
        "midshot": "Desktop 272, mid-pass screen",
        "endshot": "Desktop 272, end-of-pass screen",
        "mid312": "Desktop 312, mid-pass screen",
        "midqueue": "Desktop 272, mid-pass queue status",
        "queue280": "Desktop 280, mid-pass queue status",
    }
    if live:
        print("\x1b[?1049h\x1b[?25l", end="", flush=True)
    try:
        for p in report["passes"]:
            if p["block"] != block:
                continue
            visits = [r for r in rows if r.get("block") == block and r["mode"] == p["mode"]]
            start, end = min(r["sent_ns"] for r in visits), max(r["end_ns"] for r in visits)
            groups = {(r["kind"], r.get("hz")) for r in visits}
            began = time.monotonic_ns()
            if live:
                print("\x1b[2J", end="")
            while True:
                until = min(end, start + time.monotonic_ns() - began) if live else end
                lines = [
                    f"[ BLE / SPLIT RX ]  BLOCK {block+1}",
                    f"{labels[p['mode']]}   {(until-start)/1e9:.1f}/{(end-start)/1e9:.1f} s",
                ]
                for kind, hz in sorted(groups, key=lambda g: (("hand", "desk", "screen", "status").index(g[0]), g[1])):
                    selected = [r for r in visits if (r["kind"], r.get("hz")) == (kind, hz)]
                    bar = timeline_bar(
                        selected, start, end, width, until, report["assumed_clock_rate_error_ppm"]
                    )
                    label = {"hand": "Handheld", "desk": "Desktop", "screen": "Screen", "status": "Queue"}[kind]
                    channel = str(37 + CENTERS.index(hz)) if hz is not None else "  "
                    lines.append(f"{label:8} {channel} [{bar}]")
                legend = ". host command   = bounded callback span"
                if ("screen", None) in groups:
                    legend += "   + screen read"
                if ("status", None) in groups:
                    legend += "   ? queue query"
                    if until >= p["queue_status"]["end_ns"]:
                        q = p["queue_status"]
                        if q["available"]:
                            lines.append(f"Queue {q['pending']}/8 pending   owner journal {q['values']['held']}")
                        else:
                            lines.append("Queue status unavailable")
                lines += [legend, ""]
                print(("\x1b[H" if live else "") + "\n".join(lines), flush=True)
                if until == end:
                    break
                time.sleep(0.075)
    finally:
        if live:
            print("\x1b[?25h\x1b[?1049l", end="", flush=True)


def owner_inside_desktop(event, hand, desk, ppm):
    # Bound both ends of the floored BLE millisecond using the handheld command
    # edges. The desktop span must contain [desktop end - d, desktop start + d].
    first, last = hand["first_us"], hand["last_us"]
    if not first + 1 <= event <= event + 1000 <= last:
        return False
    early = hand["sent_ns"] + host_ns(event - first, ppm)
    late = hand["end_ns"] - host_ns(last - event - 1000, ppm)
    s, e, d = desk
    return e - d <= early and late <= s + d


def validate(rows):
    def select(kind):
        return [r for r in rows if r["kind"] == kind]

    hands, desks = select("hand"), select("desk")
    starts, ends = select("board"), select("end")
    holds, opened = select("hold"), select("start")
    if len(holds) != 1 or len(opened) != 1 or opened[0]["queue"]["lease"] != holds[0]["queue"]["lease"]:
        raise ValueError("missing or changed BLE observer")
    design = opened[0].get("design", "baseline")
    if design not in ("baseline", "batches", "offset", "screen", "screenfit", "status", "statusfit"):
        raise ValueError("unknown split schedule design")
    counts = {"batches": (108, 24), "screen": (108, 18), "status": (108, 18)}.get(design, (72, 12))
    boards = {"COM19", "COM20"}
    if (
        len(starts) != 2
        or len(ends) != 2
        or {r["board"] for r in starts} != boards
        or {r["board"] for r in ends} != boards
        or (len(hands), len(desks)) != counts
    ):
        raise ValueError("incomplete two-receiver run")
    for name, series in (("COM19", hands), ("COM20", desks)):
        before = next(r["counters"] for r in starts if r["board"] == name)
        after = next(r["counters"] for r in ends if r["board"] == name)
        previous = 0
        for r in series:
            count = 32 if name == "COM19" else r.get("requested", 128)
            if (
                not previous <= r["sent_ns"] < r["end_ns"]
                or r["recovery"] != "ESP_OK"
                or not 0 <= r["frames"] <= count
                or (r["result"] == "ESP_OK" and r["frames"] != count)
            ):
                raise ValueError("inconsistent visit receipt")
            previous = r["end_ns"]
        if before["loaded"] != "0" or after["loaded"] != "0":
            raise ValueError("patch active at run boundary")
        upload_failures = int(after["fail"]) - int(before["fail"])
        if (
            not sum(r["result"] == "ESP_ERR_INVALID_CRC" for r in series)
            <= upload_failures
            <= sum(r["result"] != "ESP_OK" for r in series)
        ):
            raise ValueError(f"{name} upload failures disagree with visit receipts")
        for key, delta in (
            ("sessions", len(series)),
            ("uploads", len(series)),
            ("frames", sum(r["frames"] for r in series)),
        ):
            if int(after[key]) - int(before[key]) != delta:
                raise ValueError(f"{name} {key} counter mismatch")

    lines = [holds[0]["line"]]
    for p in select("page"):
        lines.extend(p["owners"])
        lines.append(p["line"])
    owner_total = journal(lines)
    events = [(m[1], int(m[2])) for line in lines if (m := OWNER.search(line))]
    return design, hands, desks, events, owner_total


def console_duration(row, hands, slot, kind):
    if row is None or (
        row["after_slot"] != slot
        or not hands[slot]["end_ns"] <= row["sent_ns"] < row["end_ns"]
        or (slot + 1 < len(hands) and row["end_ns"] > hands[slot + 1]["sent_ns"])
    ):
        raise ValueError(f"missing or invalid {kind} receipt")
    return (row["end_ns"] - row["sent_ns"]) / 1e6


def analyze(rows, ppm=1000):
    if not 0 <= ppm <= 100000:
        raise ValueError("expected clock tolerance of 0..100000 ppm")
    design, hands, desks, owner, totals = validate(rows)
    usable = [r for r in hands if r["result"] == "ESP_OK"]
    if not usable:
        raise ValueError("no complete handheld visits")
    anchor = usable[0]["first_us"]
    previous = -1
    for r in usable:
        if not previous < r["first_us"] < r["last_us"]:
            raise ValueError("handheld clock discontinuity")
        previous = r["last_us"]
    if previous - anchor >= (1 << 31) * 1000:
        raise ValueError("ambiguous BLE uptime epoch")
    events = [(peer, event_us(ms, anchor)) for peer, ms in owner]
    result = []
    receipts = {}
    previous_queue = next(r["queue"] for r in rows if r["kind"] == "start")
    for r in rows:
        if r["kind"] in ("screen", "status"):
            key = (r["block"], r["mode"], r["kind"])
            if key in receipts:
                raise ValueError(f"duplicate {r['kind']} receipt")
            receipts[key] = r
    hi = di = previous_host_end = 0
    for block, order in enumerate(permutations(CENTERS)):
        modes = ("solo", "split") if block % 2 == 0 else ("split", "solo")
        if design == "batches":
            modes = list(permutations(("split", "split256", "split288")))[block]
        elif design == "offset":
            modes = ("early272", "delay272") if block % 2 == 0 else ("delay272", "early272")
        elif design == "screen":
            modes = list(permutations(("delay272", "midshot", "endshot")))[block]
        elif design == "screenfit":
            modes = ("midshot", "mid312") if block % 2 == 0 else ("mid312", "midshot")
        elif design == "status":
            modes = list(permutations(("delay272", "midqueue", "midshot")))[block]
        elif design == "statusfit":
            modes = ("midqueue", "queue280") if block % 2 == 0 else ("queue280", "midqueue")
        for mode in modes:
            h = hands[hi : hi + 6]
            hi += 6
            sequence = order * 2 if mode == "solo" else order[:2] * 3
            for i, r in enumerate(h):
                if (r["block"], r["mode"], r["slot"], r["hz"]) != (block, mode, i, sequence[i]):
                    raise ValueError("handheld schedule mismatch")
            batch = []
            if mode != "solo":
                n = 2 if mode == "split" else 1
                batch = desks[di : di + n]
                di += n
            last_by_hz = {}
            revisits, gaps, overlaps, skews = [], [], [], []
            desktop_windows = []
            inside, joint = Counter(), Counter()
            width = 6 if len(batch) == 1 else 3
            for half, first_slot in enumerate(range(0, 6, width)):
                group = h[first_slot : first_slot + width]
                ds = None
                first, last = group[0]["sent_ns"], group[-1]["end_ns"]
                if batch:
                    d = batch[half]
                    if (d["block"], d["mode"], d["half"], d["hz"]) != (block, mode, half, order[2]):
                        raise ValueError("desktop schedule mismatch")
                    if (d.get("requested", 128), d.get("delay_ms", 0)) != PARKED_BURSTS[mode]:
                        raise ValueError("unexpected parked frame count or dispatch delay")
                    skews.append((d["sent_ns"] - first) / 1e6)
                    first, last = min(first, d["sent_ns"]), max(last, d["end_ns"])
                    if d["result"] == "ESP_OK":
                        ds = (d["sent_ns"], d["end_ns"], desktop_span(d, ppm))
                        if ds[2] > ds[1] - ds[0]:
                            raise ValueError("desktop callback duration exceeds command")
                        desktop_windows.append(ds)
                if first < previous_host_end:
                    raise ValueError("overlapping schedule groups")
                previous_host_end = last
                for r in group:
                    if r["result"] != "ESP_OK":
                        if batch:
                            overlaps.append(0.0)
                        continue
                    hz = r["hz"]
                    if hz in last_by_hz and hz in order[:2]:
                        old = last_by_hz[hz]
                        revisits.append((r["first_us"] - old["first_us"]) / 1000)
                        gaps.append((r["first_us"] - old["last_us"]) / 1000)
                    last_by_hz[hz] = r
                    hw = (r["sent_ns"], r["end_ns"], host_ns(r["last_us"] - r["first_us"], ppm))
                    if hw[2] > hw[1] - hw[0]:
                        raise ValueError("handheld callback duration exceeds command")
                    if batch:
                        overlaps.append(min_overlap(hw, ds) / 1e6 if ds else 0.0)
                    for peer, t in events:
                        if r["first_us"] + 1 <= t and t + 1000 <= r["last_us"]:
                            inside[peer] += 1
                            if ds and owner_inside_desktop(t, r, ds, ppm):
                                joint[peer] += 1
            desk_gap = None
            if len(desktop_windows) == 2:
                (a, b, x), (c, d, y) = desktop_windows
                desk_gap = [(c - b) / 1e6, (d - y - (a + x)) / 1e6]
            starts = [r["sent_ns"] for r in [*h, *batch]]
            radio_end = previous_host_end
            screen_ms = None
            queue_status = None
            if mode in ("midshot", "endshot", "mid312"):
                screen = receipts.pop((block, mode, "screen"), None)
                screen_ms = console_duration(screen, h, 5 if mode == "endshot" else 2, "screen")
                if (screen["observer"] is not True or min(screen["rows"], screen["cols"]) < 1
                        or screen["grid_bytes"] < screen["rows"] * screen["cols"]):
                    raise ValueError("invalid screen receipt")
                previous_host_end = max(previous_host_end, screen["end_ns"])
            if mode in ("midqueue", "queue280"):
                status = receipts.pop((block, mode, "status"), None)
                duration = console_duration(status, h, 2, "status")
                values = status["values"]
                queue_status = dict(duration_ms=duration, end_ns=status["end_ns"],
                                    available=status["available"], values=values)
                if status["available"] is True:
                    queue_status["since_previous_status"] = change(previous_queue, values)
                    queue_status["pending"] = depth(values)
                    previous_queue = values
                elif status["available"] is not False or set(values) != {"rc", "state", "error"}:
                    raise ValueError("invalid queue status receipt")
            result.append(
                dict(
                    block=block,
                    mode=mode,
                    parked_hz=order[2] if batch else None,
                    host_elapsed_ms=(previous_host_end - min(starts)) / 1e6,
                    radio_elapsed_ms=(radio_end - min(starts)) / 1e6,
                    screen_ms=screen_ms,
                    queue_status=queue_status,
                    revisit_ms=revisits,
                    between_visits_ms=gaps,
                    minimum_overlap_ms=overlaps,
                    desktop_start_offset_ms=skews,
                    desktop_interburst_gap_bounds_ms=desk_gap,
                    owners_inside_handheld=inside,
                    owners_definitely_inside_both=joint,
                    complete_handheld_visits=sum(r["result"] == "ESP_OK" for r in h),
                    complete_desktop_visits=sum(r["result"] == "ESP_OK" for r in batch),
                )
            )
    if receipts:
        raise ValueError("unexpected console receipt")
    if design in ("status", "statusfit"):
        change(previous_queue, next(r["queue"] for r in rows if r["kind"] == "hold"))
    return dict(
        design=design,
        assumed_clock_rate_error_ppm=ppm,
        owner_journal=totals,
        passes=result,
        handheld_failed=sum(r["result"] != "ESP_OK" for r in hands),
        desktop_failed=sum(r["result"] != "ESP_OK" for r in desks),
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--ppm", type=int, default=1000)
    parser.add_argument("--format", choices=("ascii", "json", "replay"), default="ascii")
    parser.add_argument(
        "--block",
        type=int,
        choices=range(6),
        default=0,
        help="recorded block to animate in replay mode (0..5)",
    )
    args = parser.parse_args()
    try:
        rows = [json.loads(line) for line in args.log.read_text(encoding="ascii").splitlines()]
        d = analyze(rows, args.ppm)
    except (OSError, ValueError, TypeError, KeyError) as exc:
        parser.exit(2, f"Cannot audit split schedule: {exc}\n")
    if args.format == "json":
        print(json.dumps(d, indent=2))
        return
    if args.format == "replay":
        replay(rows, d, args.block)
        return
    print("[ BLE / SPLIT RECEIVERS ]")
    print("Mode       Revisits   Median revisit   Median gap   Median pass   Overlap >=   Owners in both")
    for mode in dict.fromkeys(p["mode"] for p in d["passes"]):
        passes = [p for p in d["passes"] if p["mode"] == mode]
        visits = [v for p in passes for v in p["revisit_ms"]]
        gaps = [v for p in passes for v in p["between_visits_ms"]]
        revisit = f"{median(visits):8.1f} ms" if visits else "unavailable"
        gap = f"{median(gaps):8.1f} ms" if gaps else "unavailable"
        overlap = sum(sum(p["minimum_overlap_ms"]) for p in passes) / 1000
        owners = sum(sum(p["owners_definitely_inside_both"].values()) for p in passes)
        print(
            f"{mode:9} {len(visits):8} {revisit:>16} {gap:>12} {median(p['host_elapsed_ms'] for p in passes):10.1f} ms"
            f" {overlap:9.3f} s {owners:16}"
        )
    print(f"Overlap sums use a maximum clock rate error of {args.ppm} ppm per P4 relative to the host.")
    for mode in dict.fromkeys(p["mode"] for p in d["passes"] if p["parked_hz"] is not None):
        bounds = [v for p in d["passes"] if p["mode"] == mode for v in p["minimum_overlap_ms"]]
        print(
            f"{mode:9}  positive overlap {sum(v>0 for v in bounds)}/{len(bounds)} visits; "
            f"{sum(v>=40 for v in bounds)}/{len(bounds)} at least 40 ms; smallest lower bound {min(bounds):.1f} ms"
        )
        durations = [p["screen_ms"] for p in d["passes"] if p["mode"] == mode and p["screen_ms"] is not None]
        if durations:
            print(f"           screen command median {median(durations):.1f} ms over {len(durations)} full reads")
        snapshots = [p["queue_status"] for p in d["passes"] if p["mode"] == mode and p["queue_status"]]
        if snapshots:
            print(f"           queue query median {median(q['duration_ms'] for q in snapshots):.1f} ms; "
                  f"{sum(q['available'] for q in snapshots)}/{len(snapshots)} returned counters")
    print(f"Failed visits: handheld {d['handheld_failed']}  desktop {d['desktop_failed']}")


if __name__ == "__main__":
    main()
