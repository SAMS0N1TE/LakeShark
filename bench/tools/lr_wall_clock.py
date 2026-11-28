"""Bound two P4 wall clocks at one host instant using read-only date queries.

The result assumes each wall clock ran without steps over the measured
interval, within the supplied rate-error bound relative to the host.
"""
import argparse
import json
from pathlib import Path
from statistics import median

NS = 1_000_000_000
BOARDS = {"COM19": "5B91081095", "COM20": "5B91065109"}


def quantized_clock_bounds(probes, start, end, ppm):
    """Bounds on host minus board time over [start,end] from whole-second reads."""
    if type(ppm) is not int or ppm < 0 or ppm >= 1_000_000:
        raise ValueError("invalid assumed maximum relative clock rate error")
    if end < start:
        raise ValueError("invalid reference interval")
    lows, highs = [], []
    for a, b, second in probes:
        if any(type(x) is not int or x < 0 for x in (a, b, second)) or a >= b:
            raise ValueError("invalid probe")
        # Console returns floor(board time in seconds). Transport may be asymmetric.
        # Transport itself is bounded by the send/receive bracket, without assuming a midpoint.
        distance = max(abs(a - end), abs(b - start))
        drift = (distance * ppm + 999_999) // 1_000_000
        lows.append(a - (second + 1) * NS - drift)
        highs.append(b - second * NS + drift)
    if not lows or max(lows) > min(highs):
        raise ValueError("clock readings inconsistent with the assumed rate bound")
    return max(lows), min(highs)


def offset_bounds(rows, ref, ppm):
    """Bounds on host minus board clock in ns, at the specified host instant."""
    probes = ((r["sent_ns"], r["stamp_rx_ns"], r["wall_utc_s"]) for r in rows)
    return quantized_clock_bounds(probes, ref, ref, ppm)


def rollover_leads(rows):
    """Host-time difference between observed changes to the same UTC second."""
    boundaries = {}
    for name, group in rows.items():
        edges = {}
        for prev, curr in zip(group, group[1:]):
            if curr["wall_utc_s"] == prev["wall_utc_s"] + 1:
                edges[curr["wall_utc_s"]] = (prev["sent_ns"], curr["stamp_rx_ns"])
        boundaries[name] = edges
    handheld, desktop = boundaries["COM19"], boundaries["COM20"]
    result = []
    for second in sorted(handheld.keys() & desktop.keys()):
        h1, h2 = handheld[second]
        d1, d2 = desktop[second]
        result.append(dict(utc_s=second, desktop_lead_ms=[(h1-d2)/1e6, (h2-d1)/1e6]))
    return result


def measure(records, ppm):
    rows = {name: [] for name in BOARDS}
    initial, final = {}, {}
    for item in records:
        board, phase = item["board"], item["phase"]
        if board not in rows or board in final:
            raise ValueError("unexpected board or record after final status")
        if phase == "initial" and board not in initial:
            if item["usb"] != BOARDS[board] or item["stats"]["loaded"] != "0":
                raise ValueError("unrecognized or busy receiver")
            initial[board] = item["stats"]
        elif phase == "probe" and board in initial:
            group = rows[board]
            if (item["round"] != len(group)
                    or (group and (item["sent_ns"] < group[-1]["stamp_rx_ns"]
                                   or item["wall_utc_s"] < group[-1]["wall_utc_s"]))):
                raise ValueError("out-of-order or incomplete probe")
            group.append(item)
        elif phase == "final" and board in initial and item["stats"] == initial[board]:
            final[board] = item["stats"]
        else:
            raise ValueError("inconsistent radio status or record sequence")
    if final.keys() != rows.keys() or len(rows["COM19"]) != len(rows["COM20"]):
        raise ValueError("incomplete receiver pair")
    if any(len(group) < 4 for group in rows.values()):
        raise ValueError("too few clock probes")
    start = max(group[0]["stamp_rx_ns"] for group in rows.values())
    end = min(group[-1]["sent_ns"] for group in rows.values())
    if start >= end:
        raise ValueError("no shared bracket")
    ref = (start + end) // 2
    boards = {}
    for name, group in rows.items():
        low, high = offset_bounds(group, ref, ppm)
        boards[name] = dict(probes=len(group), host_minus_board_ns=[low, high],
                            width_ms=(high - low) / 1e6,
                            median_request_to_stamp_ms=median(
                                (r["stamp_rx_ns"] - r["sent_ns"]) / 1e6 for r in group))
    a, b = boards["COM19"]["host_minus_board_ns"]
    c, d = boards["COM20"]["host_minus_board_ns"]
    return dict(clock="reported UTC assuming no wall-clock steps",
                assumed_max_rate_error_ppm_per_board=ppm, reference_host_ns=ref,
                shared_bracket_s=(end-start)/NS, boards=boards,
                desktop_minus_handheld_at_reference_ms=[(a-d)/1e6, (b-c)/1e6],
                pair_width_ms=((b-a)+(d-c))/1e6, observed_rollovers=rollover_leads(rows))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--ppm", type=int, default=100,
                        help="assumed bound on each board's clock rate error relative to host")
    args = parser.parse_args()
    try:
        with args.log.open(encoding="utf-8-sig") as f:
            report = measure((json.loads(line) for line in f), args.ppm)
    except (ValueError, TypeError, KeyError, OSError) as exc:
        parser.exit(2, f"Cannot analyze clock trial: {exc}\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
