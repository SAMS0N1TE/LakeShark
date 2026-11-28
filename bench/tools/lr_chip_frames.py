"""Read a sequence of successful lora lrchip frames acquisitions from a console log."""
import argparse
import json
import math
import re
from collections import Counter
from pathlib import Path
from statistics import median, quantiles

BIN_LINE = re.compile(r"lrchip bins: (\d+) (\d+) ([0-3]) ([0-9a-f]{128})")
END = re.compile(r"lrchip frames: hz=(\d+) segments=(\d+) frames=(\d+) result=(\S+) recovery=(\S+)")
OWNER = re.compile(r"bench peer=(printer|flipper|strip) event_ms=(\d+) rssi=-?\d+ total=\d+")


def read(path):
    chunks, times, runs, owner = {}, {}, [], []
    last_time = None
    for text in path.read_text(encoding="ascii").splitlines():
        if "lrchip bins:" in text:
            b = BIN_LINE.fullmatch(text[text.index("lrchip bins:"):])
            if not b:
                raise ValueError("malformed bin line")
            index, us, part = map(int, b.groups()[:3])
            if (index, part) in chunks or times.setdefault(index, us) != us:
                raise ValueError("duplicate chunk or inconsistent frame timestamp")
            chunks[index, part] = bytes.fromhex(b[4])
        elif "lrchip frames:" in text:
            end = END.fullmatch(text[text.index("lrchip frames:"):])
            if not end or end.groups()[3:] != ("ESP_OK", "ESP_OK"):
                raise ValueError("failed acquisition or radio recovery")
            hz, segments, count = map(int, end.groups()[:3])
            if not 1 <= count <= 128 or not 1 <= segments <= 4 or len(chunks) != count*4:
                raise ValueError("invalid capture dimensions")
            frames = []
            for index in range(count):
                if index not in times or any((index, p) not in chunks for p in range(4)):
                    raise ValueError("missing FFT data")
                us = times[index]
                if last_time is not None and us <= last_time:
                    raise ValueError("clock discontinuity")
                frames.append((us, b"".join(chunks[index, p] for p in range(4))))
                last_time = us
            runs.append((hz, segments, frames))
            times.clear()
            chunks.clear()
        elif (ad := OWNER.search(text)):
            owner.append((ad[1], int(ad[2])))
    if chunks or not runs:
        raise ValueError("unfinished or absent acquisition")
    return runs, owner


def summarize(runs, owner, group):
    if group < 2:
        raise ValueError("at least two frames per row are needed")
    report = []
    for hz, segments, frames in runs:
        if len(frames) < group:
            raise ValueError("acquisition shorter than the chosen row")
        first, last = frames[0][0], frames[-1][0]
        interior = Counter()
        for peer, ms in owner:
            # BLE supplies uint32 uptime milliseconds; FFT callbacks use int64 us.
            base_ms = first // 1000
            at = 1000 * (base_ms + (ms - base_ms) % (1 << 32))
            if first <= at and at + 1000 <= last:
                interior[peer] += 1
        offsets = [*range(-32, 0), *range(1, 33)]
        median_codes = {k: median(frame[k] for _, frame in frames) for k in offsets}
        strongest = max(median_codes.values())
        differences, spans = [], []
        # Native FFT order; offsets ±1..32 are within 31.25 kHz of center
        # at 250 kS/s. DC is omitted. Each code step is half a dB.
        for start in range(0, len(frames)-group+1, group):
            batch = frames[start:start+group]
            spans.append((batch[-1][0]-batch[0][0])/1000)
            for index in offsets:
                codes = [frame[index] for _,frame in batch]
                top = max(codes)
                differences.append(-10 * math.log10(sum(10**((c-top)/20) for c in codes)/group))
        report.append(dict(center_hz=hz, segments=segments, frames=len(frames),
                           first_callback_us=first, last_callback_us=last,
                           fps=(len(frames)-1)*1e6/(last-first), row_frames=group,
                           rows=len(spans), trailing_frames=len(frames)%group,
                           median_first_to_last_ms=median(spans),
                           bin_rows=len(differences), median_peak_minus_mean_db=median(differences),
                           p90_db=quantiles(differences,n=10,method="inclusive")[8],
                           strongest_median_bins=[k for k in offsets if median_codes[k] == strongest],
                           strongest_above_band_median_db=(strongest-median(median_codes.values()))/2,
                           bin_spacing_hz=250000/256,
                           max_db=max(differences), six_db_or_more=sum(d>=6 for d in differences),
                           owner_reports_inside_callback_interval=dict(interior)))
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture",type=Path)
    parser.add_argument("--row-frames",type=int,default=10)
    args = parser.parse_args()
    try:
        print(json.dumps(summarize(*read(args.capture), args.row_frames), indent=2))
    except (OSError, ValueError) as e:
        parser.exit(2, f"{parser.prog}: {e}\n")
