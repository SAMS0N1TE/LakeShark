"""Audit interleaved v2/v3 LR2021 aggregate RSSI on the handheld Wi-Fi-center trial."""
import argparse
from itertools import permutations
import json
import math
from pathlib import Path
from statistics import median

from lr_peak_pair_bounds import envelope
from lr_rssi_pair_bounds import CENTERS


def host_timing(series, ppm):
    """Use dwell-close series to constrain the host time of independent timed reads."""
    anchors = []
    last_ready = 0
    for row in series:
        sent, ready = row["sent_ns"], row["ready_ns"]
        if not last_ready <= sent < ready:
            raise ValueError("invalid host receipt order")
        last_ready = ready
        if row["version"] == 2:
            steps = row["steps"]
            # The queue is drained on request. The second dwell closes after
            # the request, and the last dwell closes before the series reply.
            anchors.append(dict(t2_us=steps[1][0], t3_us=steps[-1][0], sent_ns=sent, end_ns=ready))
    return mapped_reads(series, anchors, ppm)


def widths_summary(widths, ppm):
    return dict(rate_ppm=ppm, reads=len(widths), within_2ms=sum(w <= 2_000_000 for w in widths),
                min_ms=min(widths)/1e6, median_ms=median(widths)/1e6, max_ms=max(widths)/1e6)


def mapped_reads(series, anchors, ppm):
    widths = []
    for row in series:
        if row["version"] == 3:
            for end, duration, _, _ in row["steps"][1:]:
                target = dict(t2_us=end-duration, t3_us=end, sent_ns=row["sent_ns"], end_ns=row["ready_ns"])
                low, high = envelope(target, anchors, ppm)
                widths.append(high-low)
    return widths_summary(widths, ppm)


def probe_timing(series, ppm):
    ids = set()
    probes = []
    previous_line = previous_us = -1
    for row in series:
        for key in ("clock_before", "clock_after"):
            group = row.get(key, [])
            if len(group) != 4:
                raise ValueError("expected four clock probes on each side of a series")
            for p in group:
                cookie = p["id"]
                if (type(cookie) is not int or not 0 <= cookie <= 0xffffffff or cookie in ids
                        or not previous_line <= p["sent_ns"] <= p["commit_ns"] <= p["first_ns"] <= p["line_ns"]
                        or not previous_us < p["sampled_us"]
                        or (key == "clock_before" and p["line_ns"] > row["sent_ns"])
                        or (key == "clock_after" and p["sent_ns"] < row["ready_ns"])):
                    raise ValueError("inconsistent clock probe order, ID or timing")
                ids.add(cookie)
                probes.append(p)
                previous_line, previous_us = p["line_ns"], p["sampled_us"]

    # Reserve the fourth query in each burst for an independent check.
    calibration = [p for i, p in enumerate(probes) if i % 4 != 3]
    checks = probes[3::4]
    results = {}
    for name, lower, upper in (("full_line", "sent_ns", "line_ns"),
                                ("terminator_to_reply", "commit_ns", "first_ns")):
        anchors = [dict(t2_us=p["sampled_us"], t3_us=p["sampled_us"],
                        sent_ns=p[lower], end_ns=p[upper]) for p in calibration]
        for p in checks:
            point = dict(t2_us=p["sampled_us"], t3_us=p["sampled_us"],
                         sent_ns=probes[0]["sent_ns"], end_ns=probes[-1]["line_ns"])
            lo, hi = envelope(point, anchors, ppm)
            if hi < p[lower] or lo > p[upper]:
                raise ValueError("independent clock receipt conflicts with calibration")
        result = mapped_reads(series, anchors, ppm)
        result["median_probe_ms"] = median(p[upper]-p[lower] for p in probes)/1e6
        results[name] = result
    # Forecast each read using only the probes taken immediately before its
    # series. The ready receipt checks consistency and never clips the forecast.
    forecast = []
    for row in series:
        if row["version"] != 3:
            continue
        before = [dict(t2_us=p["sampled_us"], t3_us=p["sampled_us"],
                       sent_ns=p["commit_ns"], end_ns=p["first_ns"]) for p in row["clock_before"][:3]]
        for end, duration, _, _ in row["steps"][1:]:
            point = dict(t2_us=end-duration, t3_us=end, sent_ns=0, end_ns=(1 << 63) - 1)
            lo, hi = envelope(point, before, ppm)
            if hi < row["sent_ns"] or lo > row["ready_ns"]:
                raise ValueError("pre-series mapping conflicts with the capture receipt")
            forecast.append(hi-lo)
    echo_requested = [p for p in probes if "echo_seen" in p]
    return dict(calibration=len(calibration), held_out=len(checks),
                echo_requested=len(echo_requested), echo_seen=sum(p["echo_seen"] for p in echo_requested),
                timeouts=sum(p.get("timeouts_before", 0) for p in probes),
                pre_series_only=widths_summary(forecast, ppm), **results)


def audit(rows, ppm=1000):
    if type(ppm) is not int or not 0 <= ppm < 1_000_000:
        raise ValueError("invalid clock rate allowance")
    first, *series, last = rows
    if (first["kind"] != "start" or last["kind"] != "end" or not last["absent"]
            or any(r["board"] != "COM19" for r in rows)
            or first["usb"] != "5B91081095" or "board=T-Display-P4 " not in first["version"]
            or "chip LR2021," not in first["caps"]
            or any(first[k] != last[k] for k in ("screen", "correction", "stats"))):
        raise ValueError("handheld identity or restoration mismatch")
    schedule = [(block, slot, hz, version) for block, order in enumerate(permutations(CENTERS))
                for slot, hz in enumerate(order) for version in ((3, 2) if block % 2 else (2, 3))]
    if len(series) != len(schedule):
        raise ValueError("incomplete paired trial")
    spans = []
    results = []
    prev_end = 0
    for index, (r, expected) in enumerate(zip(series, schedule), start=1):
        if (r["kind"] != "series" or r["ordinal"] != index
                or tuple(r[k] for k in ("block", "slot", "hz", "version")) != expected
                or r["drops"] != 0 or len(r["steps"]) != 40 or r["delivery_ms"] <= 0):
            raise ValueError("incomplete, dropped or misordered series")
        readings = r["steps"]
        for end, width, reads, db10 in readings:
            if (not prev_end < end or not 0 <= width < 65535 or not 1 <= reads <= 65535
                    or not -32768 < db10 <= 32767 or (r["version"] == 2 and width)
                    or (r["version"] == 3 and end-width < prev_end)):
                raise ValueError("invalid or unbounded peak-read receipt")
            prev_end = end
            if r["version"] == 3:
                spans.append(width + 1)  # include integer clock quantization
        delivered_per_s = (len(readings)-1) * 1000 / r["delivery_ms"]
        results.append(dict(block=r["block"], slot=r["slot"], hz=r["hz"], version=r["version"],
                            delivered_per_s=delivered_per_s, mean_reads=sum(s[2] for s in readings)/len(readings)))
    pairs = []
    for i in range(0, len(results), 2):
        base, timed = sorted(results[i:i+2], key=lambda v: v["version"])
        pairs.append(dict(block=base["block"], slot=base["slot"], hz=base["hz"],
                          delivery_change_percent=100*(timed["delivered_per_s"]/base["delivered_per_s"]-1),
                          reads_change_percent=100*(timed["mean_reads"]/base["mean_reads"]-1)))
    spans.sort()
    report = {
        "series": results,
        "pairs": pairs,
        "timed_steps": len(spans),
        "within_1ms": sum(width <= 1000 for width in spans),
        "read_width_us": dict(minimum=min(spans), median=median(spans),
                              p95=spans[math.ceil(.95 * len(spans)) - 1], maximum=max(spans)),
        "median_delivery_change_percent": median(p["delivery_change_percent"] for p in pairs),
        "median_reads_change_percent": median(p["reads_change_percent"] for p in pairs),
    }
    if any("sent_ns" in r or "ready_ns" in r for r in series):
        report["host_timing"] = host_timing(series, ppm)
    if any("clock_before" in r or "clock_after" in r for r in series):
        report["clock_probes"] = probe_timing(series, ppm)
    return report


def print_summary(report):
    span = report["read_width_us"]
    print("[ WIFI SURVEY / LR2021 ]  HANDHELD TIMING")
    print(f"Winning register reads  {report['timed_steps']}   within 1 ms  {report['within_1ms']}")
    print(f"Board interval (us)     median {span['median']:g}   p95 {span['p95']:g}   max {span['maximum']:g}")
    if "host_timing" not in report:
        return
    timings = [("Dwell closes", report["host_timing"])]
    if "clock_probes" in report:
        probes = report["clock_probes"]
        print(f"Clock probes            {probes['calibration']} calibration   {probes['held_out']} checks"
              f"   {probes['timeouts']} timeouts")
        if probes["echo_requested"]:
            print(f"Echo before terminator  {probes['echo_seen']}/{probes['echo_requested']}")
        timings.extend([("Full query / reply", probes["full_line"]),
                        ("Terminator / first byte", probes["terminator_to_reply"]),
                        ("Pre-series probes only", probes["pre_series_only"])])
    print(f"\nHost interval widths at +/-{report['host_timing']['rate_ppm']} ppm")
    print("Clock reference               Min ms   Median ms     Max ms    Within 2 ms")
    for name, r in timings:
        count = f"{r['within_2ms']}/{r['reads']}"
        print(f"{name:<27} {r['min_ms']:8.3f} {r['median_ms']:11.3f} {r['max_ms']:10.3f} {count:>14}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--rate-ppm", type=int, default=1000)
    parser.add_argument("--format", choices=("json", "ascii"), default="json")
    args = parser.parse_args()
    try:
        report = audit([json.loads(s) for s in args.capture.read_text(encoding="utf-8-sig").splitlines()], args.rate_ppm)
    except (KeyError, TypeError, ValueError, OSError) as exc:
        parser.exit(2, f"Cannot audit peak-read trial: {exc}\n")
    if args.format == "ascii":
        print_summary(report)
    else:
        print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
