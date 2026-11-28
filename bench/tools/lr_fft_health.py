"""Audit a balanced LR2021 receiver tuning trial recorded as JSON lines."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
from statistics import median


def fault_receipt(line):
    fields = dict(re.findall(r"(\w+)=([^\s]*)", line))
    trace = fields.get("trace")
    if (not line.startswith("lrchip fault: session=") or not fields.get("recovery") or trace is None
            or (trace and not re.fullmatch(r"[0-9A-Fa-f]{4}>[0-9A-Fa-f]{4}(?:,[0-9A-Fa-f]{4}>[0-9A-Fa-f]{4}){0,3}", trace))):
        raise ValueError("incomplete FFT fault receipt")
    return fields


def analyze(rows):
    header, *body = rows
    expected = header["repeats"] * 36
    centers, order = header["centers"], header["pattern"]
    if len(centers) != 6 or len(set(centers)) != 6 or sorted(order) != list(range(6)) or expected <= 0:
        raise ValueError("invalid six-center design")
    initial = header["initial"]
    if header.get("fault"):
        if not body or "initial_fault" not in body[0]:
            raise ValueError("missing initial fault state")
        body = body[1:]
    if len(body) != expected+1 or "final" not in body[-1]:
        raise ValueError("incomplete tuning trial")
    trailer = body.pop()
    final = trailer["final"]
    groups = {f: [] for f in centers}
    faults = []
    recalibrated = []
    upload_failures = 0
    previous = 0
    delivered = 0
    for i, row in enumerate(body):
        repeat, block = i//36, (i//6)%6
        f = centers[(order[i%6]+block+repeat)%6]
        if (row["mhz"] != f or row["repeat"] != repeat or row["block"] != block
                or not previous <= row["sent_ns"] < row["end_ns"]):
            raise ValueError("visit order or host clock mismatch")
        previous = row["end_ns"]
        frames = row["frames"]
        if (not 0 <= frames <= header["frames"] or row["recovery"] != "ESP_OK"
                or (row["result"] == "ESP_OK" and frames != header["frames"])):
            raise ValueError("invalid frame count or unsuccessful recovery")
        delivered += frames
        groups[f].append(row)
        for text in row["diagnostics"]:
            if m := re.search(r"FFT input recalibration at (\d+) Hz, errors 0x([0-9A-Fa-f]+)", text):
                if int(m[1]) != round(f*1e6) or int(m[2], 16) != 0x4000:
                    raise ValueError("recalibration does not match visit or expected flag")
                recalibrated.append(dict(session=int(initial["sessions"])+i+1, mhz=f, frames=frames,
                                         result=row["result"]))
        if row["result"] == "ESP_OK":
            continue
        failure = dict(session=int(initial["sessions"])+i+1, mhz=f, frames=frames, result=row["result"])
        upload_failed = any("chip program upload: "+row["result"] in d for d in row["diagnostics"])
        upload_failures += int(upload_failed)
        if upload_failed:
            failure["stage"] = "upload"
        for text in row["diagnostics"]:
            if m := re.search(r"modes: (chip program [\w ]+) failed:", text):
                failure["setup_step"] = m[1]
        if header.get("fault"):
            detail = fault_receipt(row["fault"])
            if (int(detail["session"]) != failure["session"] or int(detail["hz"]) != round(f*1e6)
                    or int(detail["frames"]) != frames or int(detail["segments"]) != header["segments"]
                    or detail["result"] != row["result"] or detail["recovery"] != row["recovery"]):
                raise ValueError("fault receipt belongs to a different acquisition")
            bits = int(detail["chip_errors"])
            failure.update(stage=detail["stage"], chip_errors_hex=None if bits < 0 else f"0x{bits:04X}",
                           spi_newest_first=detail["trace"], returned_segments=int(detail["returned_segments"]),
                           capture_pointer=int(detail["pointer"]))
        faults.append(failure)
    for key, delta in (("frames", delivered), ("sessions", expected), ("uploads", expected), ("fail", upload_failures)):
        if int(final[key])-int(initial[key]) != delta:
            raise ValueError(f"{key} counter mismatch")
    if final["loaded"] != "0" or initial["loaded"] != "0":
        raise ValueError("receiver was in use at a run boundary")
    failures = Counter(row["mhz"] for row in faults)
    report = []
    for f, visits in groups.items():
        elapsed = [(v["end_ns"]-v["sent_ns"])/1e6 for v in visits]
        report.append(dict(mhz=f, visits=len(visits), failed=failures[f],
                           frames=sum(v["frames"] for v in visits), median_command_ms=median(elapsed)))
    calibration = None
    if header.get("calibration") is not None:
        calibration = {k: trailer["calibration"][k] - header["calibration"][k]
                       for k in ("attempts", "recovered")}
        if (calibration["attempts"] != len(recalibrated)
                or len({v["session"] for v in recalibrated}) != len(recalibrated)
                or not sum(v["result"] == "ESP_OK" for v in recalibrated)
                       <= calibration["recovered"] <= calibration["attempts"]):
            raise ValueError("recalibration events and counters disagree")
    return dict(board=header["board"], version=header["version"], usb=header["usb"],
                requested_frames=header["frames"], segments=header["segments"],
                centers=report, faults=faults, calibration=calibration, recalibrated=recalibrated)


def paired(left, right):
    a, b = left[0], right[0]
    keys = ("paired_run", "centers", "pattern", "frames", "segments", "repeats")
    if (not a.get("paired_run") or any(a.get(k) != b.get(k) for k in keys)
            or a["usb"] == b["usb"] or a["board"] == b["board"]):
        raise ValueError("expected two different boards in one paired trial")
    reports = [analyze(left), analyze(right)]
    timings = []
    previous_end = 0
    outcomes = Counter()
    for x, y in zip((r for r in left if "mhz" in r), (r for r in right if "mhz" in r)):
        first = min(x["sent_ns"], y["sent_ns"])
        second = max(x["sent_ns"], y["sent_ns"])
        if previous_end > first:
            raise ValueError("a new paired visit began before both preceding commands finished")
        previous_end = max(x["end_ns"], y["end_ns"])
        timings.append((second-first, min(x["end_ns"], y["end_ns"])-second))
        failed = [h["board"] for h,r in ((a,x), (b,y)) if r["result"] != "ESP_OK"]
        outcomes[",".join(failed) or "neither"] += 1
    return dict(paired_run=a["paired_run"], boards=reports, visits=len(timings),
                median_host_start_skew_ms=median(t[0] for t in timings)/1e6,
                max_host_start_skew_ms=max(t[0] for t in timings)/1e6,
                overlapping_host_commands=sum(t[1] > 0 for t in timings), failed_boards=outcomes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--paired-with", type=Path, help="second receiver log from the same synchronized host run")
    parser.add_argument("--format", choices=("ascii", "json"), default="ascii")
    args = parser.parse_args()
    try:
        rows = [json.loads(line) for line in args.log.read_text(encoding="ascii").splitlines()]
        if args.paired_with is not None:
            other = [json.loads(line) for line in args.paired_with.read_text(encoding="ascii").splitlines()]
            result = paired(rows, other)
        else:
            result = analyze(rows)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        parser.exit(2, f"Cannot audit tuning trial: {exc}\n")
    if args.format == "json":
        print(json.dumps(result, indent=2))
        return
    if args.paired_with is not None:
        print(f"[ LR2021 / PAIRED FFT ]  {result['visits']} visits")
        print(f"Host command start skew, median {result['median_host_start_skew_ms']:.3f} ms, max {result['max_host_start_skew_ms']:.3f} ms")
        print(f"Overlapping host commands {result['overlapping_host_commands']}")
        for key, count in result["failed_boards"].items():
            print(f"Receiver failures {key:>12}   {count:4} visits")
        for report in result["boards"]:
            print_board(report)
    else:
        print_board(result)


def print_board(result):
    print(f"[ LR2021 / FFT HEALTH ]  {result['board']}   USB {result['usb']}")
    print("      MHz   visits   failed    frames   median ms")
    for r in result["centers"]:
        print(f"{r['mhz']:9.3f} {r['visits']:8} {r['failed']:8} {r['frames']:9} {r['median_command_ms']:11.2f}")
    for f in result["faults"]:
        stage = f.get("setup_step") or f.get("stage") or "unlocated"
        print(f"Session {f['session']}  {f['mhz']:.3f} MHz  {stage}  {f['result']}  chip errors {f.get('chip_errors_hex') or 'unavailable'}")
    if result["calibration"] is not None:
        c = result["calibration"]
        print(f"Input recalibrations {c['attempts']}    Input restored {c['recovered']}")


if __name__ == "__main__":
    main()
