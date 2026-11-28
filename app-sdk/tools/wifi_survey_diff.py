"""Compare WIFI SURVEY AP observations or per-channel listening coverage."""
import argparse
import csv
import json
from pathlib import Path
import re


def bssid(text):
    if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", text):
        raise ValueError("expected a BSSID with six colon-separated octets")
    return text.lower()


def observation(path, address):
    fields = ("ssid", "channel", "band", "security", "rssi", "rssi_min", "rssi_max", "heard_by")
    found = None
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if not {"bssid", *fields}.issubset(reader.fieldnames or ()):
            raise ValueError(f"{path.name} is missing WIFI SURVEY AP columns")
        for row in reader:
            if (row["bssid"] or "").lower() != address:
                continue
            if found is not None:
                raise ValueError(f"{path.name} has multiple rows for {address}")
            if any(row[k] is None for k in fields):
                raise ValueError(f"{path.name} contains a truncated AP row")
            found = {k: row[k] for k in fields}
            for k in ("channel", "rssi", "rssi_min", "rssi_max"):
                found[k] = int(found[k])
            if not found["rssi_min"] <= found["rssi"] <= found["rssi_max"]:
                raise ValueError(f"{path.name} has inconsistent RSSI limits")
    return found


def compare(baseline, current, address):
    address = bssid(address)
    first = observation(baseline, address)
    last = observation(current, address)
    result = dict(bssid=address, baseline=first, current=last)
    if first is None or last is None:
        result["status"] = ("missing from both surveys" if first is last else
                            "missing from baseline" if first is None else "missing from current")
    else:
        result["status"] = "observed in both"
        result["changed_fields"] = {k: [first[k], last[k]] for k in ("ssid", "channel", "band", "security")
                                    if first[k] != last[k]}
        result["latest_rssi_delta_db"] = last["rssi"] - first["rssi"]
    return result


def channel_windows(path):
    fields = ("channel", "mhz", "frames", "airtime_ms", "listened_ms")
    windows = {}
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if not set(fields).issubset(reader.fieldnames or ()):
            raise ValueError(f"{path.name} is missing WIFI SURVEY channel columns")
        retry_fields = {"data_frames", "data_retries"}
        present = retry_fields.intersection(reader.fieldnames)
        if present and present != retry_fields:
            raise ValueError(f"{path.name} has incomplete retry columns")
        for row in reader:
            try:
                ch, mhz, frames, air, dwell = (int(row[k]) for k in fields)
            except (TypeError, ValueError) as exc:
                raise ValueError(f"{path.name} row {reader.line_num} has an invalid channel counter") from exc
            if ch <= 0 or mhz <= 0 or min(frames, air, dwell) < 0 or ch in windows:
                raise ValueError(f"{path.name} row {reader.line_num} has invalid or duplicate channel data")
            data = retries = None
            if present:
                try:
                    data, retries = int(row["data_frames"]), int(row["data_retries"])
                except (ValueError, TypeError) as exc:
                    raise ValueError(f"{path.name} row {reader.line_num} has invalid retry counters") from exc
                if not 0 <= retries <= data <= frames:
                    raise ValueError(f"{path.name} row {reader.line_num} has inconsistent retry counters")
            windows[ch] = dict(data_frames=data, data_retries=retries,
                               data_retry_percent=round(100*retries/data, 3) if data else None,mhz=mhz, frames=frames, airtime_ms=air, listened_ms=dwell,
                               frames_per_s=round(frames * 1000 / dwell, 3) if dwell else None)
    return windows


def compare_channels(baseline, current):
    first, last = channel_windows(baseline), channel_windows(current)
    changes = []
    for ch in sorted(first.keys() | last.keys()):
        a, b = first.get(ch), last.get(ch)
        delta = None
        if a and b:
            if a["mhz"] != b["mhz"]:
                raise ValueError(f"channel {ch} has inconsistent center frequencies")
            if a["listened_ms"] and b["listened_ms"]:
                delta = round(1000 * (b["frames"] / b["listened_ms"] - a["frames"] / a["listened_ms"]), 3)
        retry_delta = None
        if a and b and a["data_frames"] and b["data_frames"]:
            retry_delta = round(100*(b["data_retries"]/b["data_frames"] - a["data_retries"]/a["data_frames"]), 3)
        changes.append(dict(channel=ch, baseline=a, current=b, delta_frames_per_s=delta,
                            delta_data_retry_percentage_points=retry_delta))
    return changes


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("baseline", type=Path, help="baseline AP or channel CSV")
    p.add_argument("current", type=Path, help="current AP or channel CSV")
    mode = p.add_mutually_exclusive_group(required=True)
    mode.add_argument("--bssid", help="compare one address in two AP exports")
    mode.add_argument("--channels", action="store_true", help="compare dwell and frame counts in two channel exports")
    args = p.parse_args()
    try:
        result = (compare_channels(args.baseline, args.current) if args.channels else
                  compare(args.baseline, args.current, args.bssid))
        print(json.dumps(result, indent=2))
    except (OSError, ValueError, csv.Error) as exc:
        p.exit(2, f"{p.prog}: {exc}\n")


if __name__ == "__main__":
    main()
