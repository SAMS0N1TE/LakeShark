"""Build a local two-receiver replay of the five shared bins in a LakeShark overlap trial."""
import argparse
from html import escape
import json
from math import isfinite
from pathlib import Path

from lr_pair_replay import waterfall_strip

SHARED = list(range(2439000000, 2443000001, 1000000))
BOARDS = ("COM19", "COM20")


def read_overlap(path):
    rounds = []
    recovered = set()
    seen = set()
    for line in path.read_text(encoding="utf-8").splitlines():
        entry = json.loads(line)
        if entry.get("phase") == "final":
            if "loaded=0 " in entry["stats"] and "last=ESP_OK" in entry["stats"]:
                recovered.add(entry["board"])
        if entry.get("phase") != "sample" or entry.get("mode") != "overlap":
            continue
        receivers = entry["receivers"]
        by_board = {r["board"]: r for r in receivers}
        if len(receivers) != 2 or set(by_board) != set(BOARDS):
            raise ValueError("missing or duplicate receiver")
        values = []
        for board in BOARDS:
            points = by_board[board]["points"]
            levels = dict(points)
            if len(levels) != len(points) or any(f not in levels or not isfinite(levels[f]) for f in SHARED):
                raise ValueError("incomplete or invalid shared bins")
            values.append([levels[f] for f in SHARED])
        start = min(r["start_ns"] for r in receivers)
        if entry["pair"] in seen or (rounds and start <= rounds[-1]["start"]):
            raise ValueError("repeated round or out-of-order sweep time")
        seen.add(entry["pair"])
        rounds.append(dict(start=start, number=entry["pair"]+1, values=values))
    if not rounds or not set(BOARDS).issubset(recovered):
        raise ValueError("no complete study with radio recovery")
    return rounds


def write_replay(log, output):
    if output.suffix.lower() != ".html" or log.resolve() == output.resolve():
        raise ValueError("choose a separate HTML output")
    rounds = read_overlap(log)
    levels = [v for r in rounds for values in r["values"] for v in values]
    low, high = min(levels)-1, max(levels)+1
    wells = []
    for index, title in enumerate(("Handheld / LR2021", "Desktop / Core2021")):
        strips = [{"levels": dict(zip(SHARED, r["values"][index]))} for r in rounds]
        png = waterfall_strip(strips, low, high)
        wells.append(f'<section><h2>{title}</h2><div class="strip"><img alt="{title} RSSI history" '
                     f'src="data:image/png;base64,{png}"><span class="cursor"></span></div></section>')
    first = rounds[0]["start"]
    data = [{"ms":round((r["start"]-first)/1e6), "number":r["number"], "v":r["values"]} for r in rounds]
    template = Path(__file__).with_suffix(".html").read_text(encoding="utf-8")
    page = template.replace("{{WELLS}}","".join(wells)).replace("{{DATA}}",json.dumps(data,allow_nan=False))
    page = page.replace("{{SCALE}}",f"{low:.1f} to {high:.1f} dBm").replace("{{LOG}}",escape(log.name))
    output.write_text(page,encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log",type=Path)
    parser.add_argument("output",type=Path)
    args = parser.parse_args()
    try:
        write_replay(args.log,args.output)
    except (OSError, ValueError, KeyError, ImportError) as exc:
        parser.exit(2,f"{parser.prog}: {exc}\n")
