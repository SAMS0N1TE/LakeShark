"""Compare the nominal RF coordinates of stock LR2021 strongest-bin summaries."""
import argparse
import json
import re
from collections import Counter
from pathlib import Path
from statistics import median

BOARDS = ("COM19", "COM20")
BIN_HZ = 250000 / 256


def summarize(path):
    records = [json.loads(s) for s in path.read_text(encoding="utf-8").splitlines()]
    starts, ends, pairs = {}, {}, {}
    config = set()
    for r in records:
        board = r["board"]
        if board not in BOARDS:
            raise ValueError("unexpected receiver")
        if r["phase"] == "initial":
            if board in starts or pairs:
                raise ValueError("unexpected initial record")
            starts[board] = r
        elif r["phase"] == "final":
            if board in ends:
                raise ValueError("duplicate final record")
            ends[board] = r
        elif r["phase"] == "peak":
            if len(starts) != 2 or ends or not r["reply"].endswith("result=ESP_OK recovery=ESP_OK"):
                raise ValueError("missing identity or successful receiver recovery")
            printed = re.search(r"lrchip: frames=(\d+) .* peak=([+-]?[\d.]+) kHz ", r["reply"])
            if (printed is None or int(printed[1]) != r["frames"] or
                    abs(float(printed[2])*1000 - r["bin"]*BIN_HZ) > 50.01):
                raise ValueError("recorded bin or frame count disagrees with console")
            key = (r["cycle"], r["hz"])
            pair = pairs.setdefault(key, {})
            if board in pair or not -128 <= r["bin"] <= 127 or r["bin"] == 0 or r["start_ns"] >= r["end_ns"]:
                raise ValueError("invalid or duplicate measurement")
            pair[board] = r
            config.add((r["frames"],r["segments"]))
        else:
            raise ValueError("unrecognized record")
    if set(starts) != set(BOARDS) or set(ends) != set(BOARDS) or len(config) != 1 or not pairs:
        raise ValueError("incomplete study or inconsistent FFT settings")
    frames, segments = config.pop()
    centers = sorted({hz for _,hz in pairs})
    cycles = sorted({i for i,_ in pairs})
    if len(pairs) != len(centers)*len(cycles) or cycles != list(range(len(cycles))):
        raise ValueError("incomplete tuning matrix")
    lags = []
    diffs = []
    for pair in pairs.values():
        if set(pair) != set(BOARDS):
            raise ValueError("missing paired receiver")
        a, b = (pair[board] for board in BOARDS)
        if min(a["end_ns"],b["end_ns"]) > max(a["start_ns"],b["start_ns"]):
            raise ValueError("expected sequential measurements")
        lags.append(abs(a["start_ns"]-b["start_ns"])/1e6)
        diffs.append((a["bin"] - b["bin"]) * BIN_HZ)
    report = dict(frames=frames, segments=segments, cycles=len(cycles), pairs=len(pairs),
                  bin_hz=BIN_HZ, median_host_start_separation_ms=median(lags),
                  median_handheld_minus_desktop_hz=median(diffs), receivers={})
    for board in BOARDS:
        before, after = starts[board]["stats"], ends[board]["stats"]
        expected = dict(sessions=len(pairs), uploads=len(pairs), frames=len(pairs)*frames, fail=0)
        if before["loaded"]!="0" or after["loaded"]!="0" or after["last"]!="ESP_OK" or any(
            int(after[k])-int(before[k])!=n for k,n in expected.items()
        ):
            raise ValueError(f"{board} session counters disagree")
        settings = []
        for center in centers:
            bins = [pairs[i,center][board]["bin"] for i in cycles]
            settings.append(dict(center_hz=center,median_bin=median(bins),
                                 median_rf_hz=center+median(bins)*BIN_HZ,
                                 bin_counts=dict(sorted(Counter(bins).items()))))
        estimates = [center + pair[board]["bin"]*BIN_HZ for (_,center),pair in pairs.items()]
        middle = median(estimates)
        report["receivers"][board] = dict(tunings=settings, median_rf_hz=middle,
            within_one_bin_of_median=sum(abs(f-middle)<=BIN_HZ+1 for f in estimates),
            console_free_before=starts[board].get("console_free"),console_free_after=ends[board].get("console_free"))
    return report


if __name__ == "__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture",type=Path)
    args=parser.parse_args()
    try:
        print(json.dumps(summarize(args.capture), indent=2))
    except (ValueError, KeyError, OSError) as e:
        parser.exit(2,f"{parser.prog}: {e}\n")
