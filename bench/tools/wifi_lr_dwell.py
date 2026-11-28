"""Join offline Wi-Fi frame metadata and LR center-frequency RSSI on a synthetic clock.

The sidecar uses integer pcap epoch microseconds for all times. Its dwell
schedule is independent of packet arrivals. See test_wifi_lr_dwell.py for a
reproducible capture and sidecar. No live capture interface is used.
"""
import argparse
from bisect import bisect_right
from decimal import Decimal
import hashlib
import json
import math
from pathlib import Path
from statistics import median
import subprocess
import time


def read_frames(capture, tshark, *, data_retries=False):
    command = [tshark, "-n", "-r", str(capture), "-Y", "wlan", "-T", "fields",
               "-E", "occurrence=f", "-e", "frame.time_epoch", "-e", "radiotap.channel.freq"]
    if data_retries:
        for field in ("wlan.fc.version", "wlan.fc.type", "wlan.seq", "wlan.fc.retry"):
            command.extend(["-e", field])
    result = subprocess.run(command, capture_output=True, text=True, check=True)
    for line in result.stdout.splitlines():
        stamp, freq, *fields = line.split("\t")
        event = Decimal(stamp) * 1_000_000, int(freq) if freq else None
        if not data_retries:
            yield event
            continue
        version, kind, seq, retry = fields
        state = "other"
        if version == "0" and kind == "2":
            # A sequence field requires the base MAC header through byte 24.
            flag = retry.lower()
            if seq and flag in ("true", "1", "false", "0"):
                state = "retry" if flag in ("true", "1") else "clear"
            else:
                state = "unreadable"
        yield (*event, state)


def digest(path):
    sha = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1 << 20), b""):
            sha.update(chunk)
    return sha.hexdigest()


def analyze(capture, trace, tshark, threshold, wifi_time_error_us=None, compare_rx=None, pair_within_us=None, *,
            data_retries=False, shared_clock=False):
    if trace["clock"] != "synthetic-pcap-epoch-us":
        raise ValueError("expected shared synthetic pcap clock")
    if digest(capture) != trace["capture_sha256"]:
        raise ValueError("capture SHA-256 differs from sidecar")
    frames = read_frames(capture, tshark, data_retries=data_retries or shared_clock)
    return join(trace, frames, threshold, wifi_time_error_us, compare_rx, pair_within_us,
                data_retries=data_retries, shared_clock=shared_clock)


def closest_readings(first, second):
    """Keep the earliest closest pair; stable ordering resolves duplicate timestamps."""
    a = sorted(first, key=lambda p: p["at_us"])
    b = sorted(second, key=lambda p: p["at_us"])
    i = j = 0
    best = None
    while i < len(a) and j < len(b):
        x, y = a[i], b[j]
        delta = y["at_us"] - x["at_us"]
        if best is None or abs(delta) < best["separation_us"]:
            best = dict(first_us=x["at_us"], second_us=y["at_us"], separation_us=abs(delta),
                        first_dbm=x["dbm"], second_dbm=y["dbm"], difference_db=y["dbm"]-x["dbm"])
        if delta == 0:
            break
        if delta > 0:
            i += 1
        else:
            j += 1
    return best


def paired_summary(first, second, limit):
    """Pair the earliest feasible readings without reusing either receiver's samples."""
    a = sorted(first, key=lambda p: p["at_us"])
    b = sorted(second, key=lambda p: p["at_us"])
    i = j = 0
    differences, separations = [], []
    while i < len(a) and j < len(b):
        delta = b[j]["at_us"] - a[i]["at_us"]
        if delta > limit:
            i += 1
        elif delta < -limit:
            j += 1
        else:
            differences.append(b[j]["dbm"] - a[i]["dbm"])
            separations.append(abs(delta))
            i += 1
            j += 1
    n = len(differences)
    return dict(pairs=n, unused_first=len(a)-n, unused_second=len(b)-n,
                median_difference_db=median(differences) if n else None,
                max_separation_us=max(separations) if n else None)


def retry_window():
    return {key: {"data_frames": 0, "retry_marked": 0}
            for key in ("nominal", "definite", "possible_extra")} | {"unreadable_data_nominal": 0}


def count_data(counts, state):
    counts["data_frames"] += 1
    counts["retry_marked"] += state == "retry"


def finish_retry_window(window):
    """Outer retry-share bounds conditional on observing at least one readable data frame."""
    nominal, certain, extra = (window[k] for k in ("nominal", "definite", "possible_extra"))
    definite_data = certain["data_frames"]
    definite_retries = certain["retry_marked"]
    opt_retry = extra["retry_marked"]
    opt_clear = extra["data_frames"] - opt_retry
    window["nominal_percent"] = (100 * nominal["retry_marked"] / nominal["data_frames"]
                                 if nominal["data_frames"] else None)
    window["may_have_no_data"] = definite_data == 0
    if not definite_data and not extra["data_frames"]:
        window["percent_range_if_observed"] = None
        return
    # Minimize by including only optional clear frames, maximize by including
    # only optional retries. A possible-only window can also be empty.
    low_count = definite_data + opt_clear
    high_count = definite_data + opt_retry
    low = 100 * definite_retries / low_count if low_count else 100.0
    high = 100 * (definite_retries + opt_retry) / high_count if high_count else 0.0
    window["percent_range_if_observed"] = [low, high]


def record_offset_interval(changes, visit, stamp, limit, retry):
    """Add the integer offsets for which this packet falls inside the dwell."""
    start = max(-limit, math.ceil(visit["start_us"] - stamp))
    stop = min(limit + 1, math.ceil(visit["end_us"] - stamp))
    if start >= stop:
        return
    for offset, direction in ((start, 1), (stop, -1)):
        delta = changes.setdefault(offset, [0, 0])
        delta[0] += direction
        if retry:
            delta[1] += direction


def shared_retry_summary(changes, limit):
    """Sweep offset boundaries and return an attaining offset for each extreme."""
    data = retries = empty_offsets = 0
    minimum = maximum = None
    boundaries = sorted(changes.keys() | {-limit, limit + 1})
    for offset, stop in zip(boundaries, boundaries[1:]):
        delta_data, delta_retries = changes.get(offset, (0, 0))
        data += delta_data
        retries += delta_retries
        if not data:
            empty_offsets += stop - offset
            continue
        point = dict(offset_us=offset, retry_marked=retries, data_frames=data,
                     percent=100 * retries / data)
        if minimum is None or retries * minimum["data_frames"] < minimum["retry_marked"] * data:
            minimum = point
        if maximum is None or retries * maximum["data_frames"] > maximum["retry_marked"] * data:
            maximum = point
    return dict(minimum=minimum, maximum=maximum, empty_offsets=empty_offsets)


def join(trace, frames, threshold, wifi_time_error_us=None, compare_rx=None, pair_within_us=None, *,
         data_retries=False, shared_clock=False):
    data_retries = data_retries or shared_clock
    centers = trace["centers_mhz"]
    receivers = trace["receivers"]
    if (not centers or any(type(f) is not int or f <= 0 for f in centers)
            or len(set(centers)) != len(centers)):
        raise ValueError("expected distinct positive center frequencies")
    if not isinstance(receivers, dict) or not receivers or not math.isfinite(threshold):
        raise ValueError("expected named receivers and a finite threshold")
    if wifi_time_error_us is not None and (type(wifi_time_error_us) is not int or wifi_time_error_us < 0):
        raise ValueError("expected a nonnegative integer Wi-Fi timestamp error in microseconds")
    if compare_rx is not None and (len(compare_rx) != 2 or compare_rx[0] == compare_rx[1]
                                   or any(name not in receivers for name in compare_rx)):
        raise ValueError("comparison requires two distinct receiver names in the sidecar")
    if pair_within_us is not None and (not compare_rx or type(pair_within_us) is not int or pair_within_us < 0):
        raise ValueError("pair window requires two named receivers and a nonnegative integer in microseconds")

    def counters():
        return {"wifi_frames": 0, "lr": {name: {"samples": 0, "above_or_equal": 0}
                                         for name in receivers}}

    visits = []
    starts = []
    totals = {freq: dict(mhz=freq, dwell_us=0, **counters()) for freq in centers}
    for dwell in trace["dwells"]:
        start, end, freq = dwell["start_us"], dwell["end_us"], dwell["mhz"]
        if (type(start) is not int or type(end) is not int or start < 0 or end <= start
                or (visits and start < visits[-1]["end_us"]) or type(freq) is not int
                or freq not in totals):
            raise ValueError("invalid, overlapping or unsorted dwell")
        starts.append(start)
        visits.append(dict(start_us=start, end_us=end, mhz=freq, **counters()))
        totals[freq]["dwell_us"] += end - start

    def match(stamp, freq):
        index = bisect_right(starts, stamp) - 1
        if index < 0 or stamp >= visits[-1]["end_us"]:
            return None, "outside_schedule"
        visit = visits[index]
        if stamp >= visit["end_us"]:
            return None, "between_visits"
        if freq != visit["mhz"]:
            return None, "other_center"
        return visit, None

    outside = {"wifi_frames": 0, "wifi_missing_frequency": 0,
               "lr_samples": {name: 0 for name in receivers}}
    reasons = {key: {"wifi_frames": 0, "lr_samples": dict.fromkeys(receivers, 0)}
               for key in ("outside_schedule", "between_visits", "other_center")}
    offset_changes = {v["start_us"]: {} for v in visits} if shared_clock else {}
    bounds = None
    if data_retries and wifi_time_error_us is None:
        wifi_time_error_us = 0
    if wifi_time_error_us is not None:
        bounds = dict(max_error_us=wifi_time_error_us, definite_visit=0, possible_only=0,
                      no_matching_visit=0, missing_frequency=0)
        for row in totals.values():
            row["wifi_all_matches_error_us"] = None
            row["wifi_any_match_error_us"] = None
        visits_by_freq = {freq: [] for freq in centers}
        ends_by_freq = {freq: [] for freq in centers}
        starts_by_freq = {freq: [] for freq in centers}
        for v in visits:
            if data_retries:
                v["wifi_data_retries"] = retry_window()
                visits_by_freq[v["mhz"]].append(v)
            ends_by_freq[v["mhz"]].append(v["end_us"])
            starts_by_freq[v["mhz"]].append(v["start_us"])
    for event in frames:
        if data_retries:
            stamp, freq, state = event
            if state not in ("clear", "retry", "other", "unreadable"):
                raise ValueError("invalid Wi-Fi retry state")
        else:
            stamp, freq = event
        if freq is None:
            outside["wifi_missing_frequency"] += 1
            if bounds is not None:
                bounds["missing_frequency"] += 1
            continue
        if bounds is not None:
            low, high = stamp-wifi_time_error_us, stamp+wifi_time_error_us
            ends = ends_by_freq.get(freq, ())
            i = bisect_right(ends, low)
            if i == len(ends) or starts_by_freq[freq][i] > high:
                bounds["no_matching_visit"] += 1
            elif starts_by_freq[freq][i] <= low and high < ends[i]:
                bounds["definite_visit"] += 1
            else:
                bounds["possible_only"] += 1
            if data_retries and state in ("clear", "retry"):
                candidates = visits_by_freq.get(freq, ())
                while i < len(candidates) and candidates[i]["start_us"] <= high:
                    candidate = candidates[i]
                    definite = candidate["start_us"] <= low and high < candidate["end_us"]
                    category = "definite" if definite else "possible_extra"
                    count_data(candidate["wifi_data_retries"][category], state)
                    if shared_clock:
                        record_offset_interval(offset_changes[candidate["start_us"]], candidate, stamp,
                                               wifi_time_error_us, state == "retry")
                    i += 1
        visit, reason = match(stamp, freq)
        if visit is None:
            outside["wifi_frames"] += 1
            reasons[reason]["wifi_frames"] += 1
            continue
        visit["wifi_frames"] += 1
        totals[freq]["wifi_frames"] += 1
        if data_retries:
            window = visit["wifi_data_retries"]
            if state in ("clear", "retry"):
                count_data(window["nominal"], state)
            elif state == "unreadable":
                window["unreadable_data_nominal"] += 1
        if bounds is not None:
            # The left dwell edge is included and the right one is excluded.
            margin = min(math.floor(stamp - visit["start_us"]),
                         math.ceil(visit["end_us"] - stamp) - 1)
            row = totals[freq]
            smallest, largest = row["wifi_all_matches_error_us"], row["wifi_any_match_error_us"]
            row["wifi_all_matches_error_us"] = margin if smallest is None else min(smallest, margin)
            row["wifi_any_match_error_us"] = margin if largest is None else max(largest, margin)
    pairs = {v["start_us"]: ([], []) for v in visits} if compare_rx else {}
    for name, samples in receivers.items():
        for sample in samples:
            stamp, freq, dbm = sample["at_us"], sample["mhz"], sample["dbm"]
            if (type(stamp) is not int or stamp < 0 or type(freq) is not int or freq <= 0
                    or type(dbm) not in (int, float) or not math.isfinite(dbm)):
                raise ValueError("invalid LR sample")
            visit, reason = match(stamp, freq)
            if visit is None:
                outside["lr_samples"][name] += 1
                reasons[reason]["lr_samples"][name] += 1
                continue
            for row in (visit, totals[freq]):
                row["lr"][name]["samples"] += 1
                row["lr"][name]["above_or_equal"] += int(dbm >= threshold)
            if compare_rx and name in compare_rx:
                pairs[visit["start_us"]][compare_rx.index(name)].append(sample)
    for row in totals.values():
        dwell = row["dwell_us"]
        row["wifi_frames_per_s"] = row["wifi_frames"] * 1_000_000 / dwell if dwell else None
    report = {"clock": trace["clock"], "capture_sha256": trace["capture_sha256"],
              "threshold_dbm": threshold, "centers": list(totals.values()),
              "visits": visits, "unmatched": outside, "unmatched_by_reason": reasons}
    if data_retries:
        for visit in visits:
            window = visit["wifi_data_retries"]
            finish_retry_window(window)
            if shared_clock:
                window["shared_offset"] = shared_retry_summary(offset_changes[visit["start_us"]], wifi_time_error_us)
    if bounds is not None:
        report["wifi_timestamp_bounds"] = bounds
    if compare_rx:
        report["compared_receivers"] = list(compare_rx)
        if pair_within_us is not None:
            report["pair_within_us"] = pair_within_us
        for visit in visits:
            first, second = pairs[visit["start_us"]]
            visit["closest_lr_pair"] = closest_readings(first, second)
            if pair_within_us is not None:
                visit["lr_pair_summary"] = paired_summary(first, second, pair_within_us)
    return report


def ascii_report(report, *, replay=False):
    names = list(report["unmatched"]["lr_samples"])
    print(f"[ WIFI SURVEY / LR2021 ]  SYNTHETIC REPLAY    LR >= {report['threshold_dbm']:g} dBm")
    print("LR columns show samples meeting threshold / matched samples.  -- = no samples.")
    heading = "".join(f" {name:>12}" for name in names)

    def counts(row):
        values = []
        for name in names:
            lr = row["lr"][name]
            value = f"{lr['above_or_equal']}/{lr['samples']}" if lr["samples"] else "--"
            values.append(f" {value:>12}")
        return "".join(values)

    print(f"\n{'dwell close (s)':>15} {'MHz':>6} {'Wi-Fi frames':>14}{heading}", flush=True)
    visits = report["visits"]
    if visits:
        origin = visits[0]["start_us"]
        playback_start = time.monotonic()
    for visit in visits:
        elapsed = (visit["end_us"] - origin) / 1_000_000
        if replay:
            time.sleep(max(0., playback_start + elapsed - time.monotonic()))
        print(f"{elapsed:15.6f} {visit['mhz']:6} {visit['wifi_frames']:14}{counts(visit)}", flush=True)
    if visits and "wifi_data_retries" in visits[0]:
        print("\nData retries per dwell beside LR samples at/above threshold")
        print(f"  close (s)    MHz    nominal     definite     optional   retry share range*{heading}")
        for v in visits:
            w = v["wifi_data_retries"]
            ratios = [f"{w[k]['retry_marked']}/{w[k]['data_frames']}" for k in ("nominal", "definite", "possible_extra")]
            limits = w["percent_range_if_observed"]
            span = "--" if limits is None else f"{limits[0]:.1f}..{limits[1]:.1f}%"
            elapsed = (v["end_us"] - origin) / 1_000_000
            print(f"{elapsed:11.6f} {v['mhz']:6} {ratios[0]:>10} {ratios[1]:>12} {ratios[2]:>12} {span:>20}{counts(v)}")
        print("* Range assumes at least one readable data frame. With zero definite data the dwell may be empty.")
    if visits and "shared_offset" in visits[0].get("wifi_data_retries", {}):
        budget = report["wifi_timestamp_bounds"]["max_error_us"]
        print(f"\nOne common offset added to every Wi-Fi timestamp, {-budget}..{budget} us")
        print("  close (s)    MHz      min (count @ us)      max (count @ us)   empty offsets")
        for visit in visits:
            summary = visit["wifi_data_retries"]["shared_offset"]
            extremes = []
            for key in ("minimum", "maximum"):
                point = summary[key]
                extremes.append(f"{point['retry_marked']}/{point['data_frames']} @ {point['offset_us']:+}"
                                if point else "--")
            elapsed = (visit["end_us"] - origin) / 1_000_000
            print(f"{elapsed:11.6f} {visit['mhz']:6} {extremes[0]:>21} {extremes[1]:>21} "
                  f"{summary['empty_offsets']:15}")
    print(f"\n{'MHz':>6} {'dwell (s)':>12} {'frames/s':>12}{heading}")
    for row in report["centers"]:
        rate = row["wifi_frames_per_s"]
        rate_text = f"{rate:.2f}" if rate is not None else "unvisited"
        print(f"{row['mhz']:6} {row['dwell_us']/1_000_000:12.6f} {rate_text:>12}{counts(row)}")
    outside = report["unmatched"]
    print(f"\nOutside matching dwell: {outside['wifi_frames']} Wi-Fi frames; " +
          ", ".join(f"{v} {k} LR samples" for k, v in outside["lr_samples"].items()))
    print(f"Wi-Fi frames missing frequency: {outside['wifi_missing_frequency']}")
    if pair_names := report.get("compared_receivers"):
        first, second = pair_names
        print(f"\nClosest LR readings per visit, difference = {second} minus {first}")
        print(f"{'close (s)':>10} {'MHz':>6} {'apart (us)':>12} {first+' dBm':>14} {second+' dBm':>14} {'diff dB':>9}")
        for v in visits:
            elapsed = (v["end_us"] - origin) / 1_000_000
            pair = v["closest_lr_pair"]
            fields = (f"{pair['separation_us']:12} {pair['first_dbm']:14g} {pair['second_dbm']:14g} "
                      f"{pair['difference_db']:+9g}") if pair else "     no pair"
            print(f"{elapsed:10.6f} {v['mhz']:6} {fields}")
        if "pair_within_us" in report:
            print(f"\nChronological pairs within {report['pair_within_us']} us, each reading used once")
            print(f" close (s)    MHz  pairs   unused ({first}/{second})   max apart (us)   median diff (dB)")
            for v in visits:
                p = v["lr_pair_summary"]
                elapsed = (v["end_us"] - origin) / 1_000_000
                unused = f"{p['unused_first']}/{p['unused_second']}"
                skew = str(p["max_separation_us"]) if p["pairs"] else "--"
                diff = f"{p['median_difference_db']:+g}" if p["pairs"] else "--"
                print(f"{elapsed:10.6f} {v['mhz']:6} {p['pairs']:6} {unused:>15} {skew:>17} {diff:>18}")
    if b := report.get("wifi_timestamp_bounds"):
        print(f"\nWi-Fi timestamp +/- {b['max_error_us']} us relative to dwell clock")
        print(f"Definite visit {b['definite_visit']}   Possible only {b['possible_only']}   "
              f"No matching visit {b['no_matching_visit']}   Missing frequency {b['missing_frequency']}")
        print("Maximum symmetric timestamp error preserving nominal single-visit matches (us)")
        print("   MHz    All matches    At least one")
        for row in report["centers"]:
            all_us, any_us = row["wifi_all_matches_error_us"], row["wifi_any_match_error_us"]
            print(f"{row['mhz']:6} {all_us if all_us is not None else '--':>14} "
                  f"{any_us if any_us is not None else '--':>15}")
    reasons = report.get("unmatched_by_reason")
    if not reasons:
        return
    print(f"\n{'unmatched reason':>18} {'Wi-Fi frames':>12}" + "".join(f" {n:>12}" for n in names))
    for key, values in reasons.items():
        print(f"{key.replace('_', ' '):>18} {values['wifi_frames']:12}" +
              "".join(f" {values['lr_samples'][n]:12}" for n in names))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("sidecar", type=Path)
    parser.add_argument("--tshark", default="tshark")
    parser.add_argument("--threshold-dbm", type=float, default=-75)
    parser.add_argument("--data-retries", action="store_true",
                        help="compare readable data-frame retry counts and timestamp bounds per LR dwell")
    parser.add_argument("--shared-clock", action="store_true",
                        help="show retry extrema for a common whole-microsecond offset (includes --data-retries)")
    parser.add_argument("--compare-rx", nargs=2, metavar=("FIRST", "SECOND"),
                        help="show the closest two same-visit RSSI timestamps and their signed level difference")
    parser.add_argument("--pair-within-us", type=int, help="pair same-visit readings once within this time tolerance")
    parser.add_argument("--wifi-time-error-us", type=int,
                        help="bound Wi-Fi frame time relative to the synthetic dwell clock in either direction")
    parser.add_argument("--format", choices=("json", "ascii", "replay"), default="json",
                        help="replay prints ASCII dwell rows as each scheduled visit closes")
    args = parser.parse_args()
    try:
        trace = json.loads(args.sidecar.read_text(encoding="utf-8"))
        report = analyze(args.capture, trace, args.tshark, args.threshold_dbm, args.wifi_time_error_us,
                         args.compare_rx, args.pair_within_us, data_retries=args.data_retries,
                         shared_clock=args.shared_clock)
    except subprocess.CalledProcessError as exc:
        parser.exit(2, f"TShark failed ({exc.returncode}): {exc.stderr.strip()}\n")
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(2, f"Cannot produce dwell report: {exc}\n")
    if args.format == "json":
        print(json.dumps(report, indent=2, allow_nan=False))
    else:
        ascii_report(report, replay=args.format == "replay")


if __name__ == "__main__":
    main()
