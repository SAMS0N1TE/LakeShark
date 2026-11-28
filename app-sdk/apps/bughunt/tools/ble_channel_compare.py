"""Compare per-device observations from two BUGHUNT ble_channel_check CSVs."""
import argparse
import csv
import math
from pathlib import Path
import re
import sys


def read_windows(path):
    windows = {}
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        required = {"address", "channel", "MHz", "seconds", "advertisements", "median_dBm"}
        if not required.issubset(reader.fieldnames or []):
            raise ValueError(f"{path.name}: invalid survey header")
        for row in reader:
            addr = row["address"].lower()
            ch, hz = int(row["channel"]), int(row["MHz"])
            count, seconds = int(row["advertisements"]), int(row["seconds"])
            level = float(row["median_dBm"]) if row["median_dBm"] else None
            if not re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", addr):
                raise ValueError(f"invalid address on row {reader.line_num}")
            if {37: 2402, 38: 2426, 39: 2480}.get(ch) != hz or count < 0 or seconds <= 0:
                raise ValueError(f"invalid window on row {reader.line_num}")
            if (count > 0) != (level is not None) or (level is not None and not math.isfinite(level)):
                raise ValueError(f"inconsistent RSSI on row {reader.line_num}")
            if (addr, ch) in windows:
                raise ValueError(f"duplicate window for {addr} on {ch}")
            windows[addr, ch] = (count, seconds, level)
    return windows


def compare(first, second):
    addresses = sorted({a for a, ch in first.keys() | second.keys()})
    for addr in addresses:
        for channel in (37, 38, 39):
            a, b = first.get((addr, channel)), second.get((addr, channel))
            rate = b[0]/b[1] - a[0]/a[1] if a and b else None
            delta = b[2] - a[2] if a and b and a[2] is not None and b[2] is not None else None
            yield (addr, channel, *(f"{w[0]}/{w[1]}s" if w else "missing" for w in (a, b)),
                   "" if rate is None else f"{rate:+.3f}", "" if delta is None else f"{delta:+.2f}")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("baseline", type=Path)
    p.add_argument("current", type=Path)
    args = p.parse_args()
    try:
        first, second = read_windows(args.baseline), read_windows(args.current)
        out = csv.writer(sys.stdout, lineterminator="\n")
        out.writerow(("address", "channel", "baseline", "current", "delta_reports_per_s", "delta_median_dBm"))
        out.writerows(compare(first, second))
    except (OSError, ValueError, TypeError, AttributeError, csv.Error) as exc:
        p.exit(2, f"{p.prog}: {exc}\n")


if __name__ == "__main__":
    main()
