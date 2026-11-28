"""Summarize timestamped lrchip sweeps paired with a passive C6 bench observer."""
import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import re
from statistics import median


def load(path):
    windows, events, clocks = [], [], []
    sweep = sync = None
    with path.open(encoding="utf-8-sig") as stream:
        for line in stream:
            raw, message = line.rstrip().split(" ", 1)
            at = float(raw)
            if message == ">>> tui key k":
                sync = at
            elif m := re.fullmatch(r"\[app lr_pair_bench\] bench clock_s=(\d+)", message):
                if sync is None:
                    raise ValueError("clock reply without its request")
                clocks.append((sync, at, int(m[1])))
                sync = None
            elif m := re.fullmatch(r">>> lora lrchip sweep (\d+) (\d+) (\d+) (\d+)", message):
                if sweep:
                    raise ValueError("new sweep before previous result")
                start, stop, step, _ = map(int, m.groups())
                if not step or stop < start:
                    raise ValueError("invalid sweep grid")
                sweep = dict(sent=at, start=start, stop=stop, step=step, levels={})
            elif m := re.fullmatch(r"lrchip: (\d+) (-?\d+(?:\.\d+)?)", message):
                if sweep is None or int(m[1]) in sweep["levels"]:
                    raise ValueError("unexpected or duplicate RSSI point")
                sweep.setdefault("first_result", at)
                sweep["levels"][int(m[1])] = float(m[2])
            elif message.startswith("lrchip sweep:"):
                m = re.fullmatch(r"lrchip sweep: points=(\d+) ms=(\d+) strongest=\d+ Hz -?[\d.]+ dBm "
                                 r"result=ESP_OK recovery=ESP_OK", message)
                if sweep is None or not m:
                    raise ValueError("missing sweep or unsuccessful radio recovery")
                n = (sweep["stop"] - sweep["start"]) // sweep["step"] + 1
                # The board prints every nth bin on long sweeps.
                expected = range(sweep["start"], sweep["stop"] + 1, sweep["step"] * max(1, n // 64))
                if int(m[1]) != n or sweep["levels"].keys() != set(expected):
                    raise ValueError("incomplete RSSI grid")
                sweep["ms"] = int(m[2])
                windows.append(sweep)
                sweep = None
            elif m := re.fullmatch(r"\[app lr_pair_bench\] bench peer=(\w+) event_ms=(\d+) rssi=-?\d+ total=\d+", message):
                events.append((m[1], int(m[2]) / 1000))
    if sweep or sync is not None or not windows:
        raise ValueError("incomplete session")
    return windows, events, clocks


def clock_bounds(windows, clocks):
    if not clocks:
        raise ValueError("replay needs board clock references bracketing the sweeps")
    # Reference samples are integer board uptime seconds. Each sync read occurred
    # between the host's key request and reception of the matching reply.
    low = max(sent - second - 1 for sent, _, second in clocks)
    high = min(reply - second for _, reply, second in clocks)
    if low > high:
        raise ValueError("inconsistent board clock references")
    if clocks[0][1] > windows[0]["sent"] or clocks[-1][0] < windows[-1]["first_result"]:
        raise ValueError("clock references must bracket the sweeps")
    return low, high


def sweep_interior(w):
    duration = w["ms"] / 1000
    return w["first_result"] - duration, w["sent"] + duration


def event_bounds(event, low, high):
    # Allow 1 ms timestamp quantization and a 10 ms bench clock margin on either side.
    return event + low - 0.010, event + high + 0.011


def summarize(windows, events, clocks):
    levels = defaultdict(list)
    for w in windows:
        for hz, level in w["levels"].items():
            levels[hz].append(level)
    durations = [w["ms"] for w in windows]
    result = dict(sweeps=len(windows), sampled_frequencies=len(levels),
                  duration_ms=dict(min=min(durations), median=median(durations), max=max(durations)),
                  observer_reports=dict(Counter(peer for peer, _ in events)))
    landmarks = {2402: "BLE 37", 2426: "BLE 38", 2480: "BLE 39",
                 2412: "Wi-Fi 1", 2437: "Wi-Fi 6", 2462: "Wi-Fi 11"}
    result["center_samples_dbm"] = {
        name: dict(mhz=mhz, n=len(samples), median=median(samples), maximum=max(samples))
        for mhz, name in landmarks.items() if (samples := levels.get(mhz * 1000000))}
    result["timed_overlap"] = None
    if not clocks:
        return result
    low, high = clock_bounds(windows, clocks)
    overlap = Counter()
    passes = 0
    for w in windows:
        # The timed chip API call takes at least the reported whole milliseconds.
        # It starts after command submission and ends before the first printed point.
        latest_start, earliest_end = sweep_interior(w)
        found = False
        for peer, event in events:
            before, after = event_bounds(event, low, high)
            if latest_start < before and after < earliest_end:
                overlap[peer] += 1
                found = True
        passes += found
    result["timed_overlap"] = dict(clock_reads=len(clocks), clock_offset_width_ms=round((high-low)*1000, 2),
                                   sweeps_with_confirmed_reports=passes, reports=dict(overlap))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    try:
        print(json.dumps(summarize(*load(args.log)), indent=2))
    except (ValueError, OSError) as exc:
        parser.exit(2, f"{parser.prog}: {exc}\n")
