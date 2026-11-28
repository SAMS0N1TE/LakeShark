"""Audit buffered handheld RSSI against stock desktop sweeps on a common host clock."""
import argparse
from itertools import permutations
import json
from pathlib import Path
import re
from statistics import median

from lr_peak_pair_bounds import envelope
from lr_rssi_pair_bounds import BOARDS, CENTERS, separation


def select_dwell(windows, desktop):
    """Minimize worst-case separation. Equal bounds go to the earliest journal entry."""
    return min(range(len(windows)), key=lambda i: separation(windows[i], desktop)[1])


def by_visit(rows, kind, board):
    indexed = {}
    for row in rows:
        if row["kind"] != kind:
            continue
        key = row["block"], row["slot"]
        if row["board"] != board or key in indexed:
            raise ValueError(f"duplicate or misassigned {kind}")
        indexed[key] = row
    if set(indexed) != {(b,s) for b in range(6) for s in range(3)}:
        raise ValueError(f"incomplete {kind} schedule")
    return indexed


def verify_boards(rows):
    for board in BOARDS:
        start, = [r for r in rows if r["kind"] == "start" and r["board"] == board]
        end, = [r for r in rows if r["kind"] == "end" and r["board"] == board]
        if (start["screen"] != end["screen"] or start["correction"] != end["correction"]
                or end["absent"] is not True):
            raise ValueError(f"{board} restoration failed")
        before, after = [dict(re.findall(r"(\w+)=(\d+)\b", r["stats"])) for r in (start, end)]
        if before["loaded"] != "0" or after["loaded"] != "0" or before["fail"] != after["fail"]:
            raise ValueError(f"{board} patch or failure counter changed")
        for key in ("points", "sweep_passes"):
            if int(after[key])-int(before[key]) != (36 if board == BOARDS[1] else 0):
                raise ValueError(f"{board} {key} counter mismatch")


def audit(rows, ppm):
    if not isinstance(ppm,int) or not 0 <= ppm < 1_000_000:
        raise ValueError("invalid clock rate allowance")
    verify_boards(rows)
    h,d = BOARDS
    groups = {kind: by_visit(rows, kind, board) for kind, board in
              (("tune",h), ("open",h), ("close",h), ("buffer",h), ("stock",d), ("control",d))}
    anchors = []
    last_host = last_local = 0
    visits = []
    for block, order in enumerate(permutations(CENTERS)):
        for slot, hz in enumerate(order):
            visit = {kind:index[block,slot] for kind,index in groups.items()}
            if any(r["hz"] != hz for r in visit.values()):
                raise ValueError("frequency mismatch")
            a, b, stock, control = (visit[k] for k in ("open", "close", "stock", "control"))
            seq = [a, stock, b]
            before = (block+slot)%2
            if before:
                seq.insert(0, control)
                gap = a["sent_ns"] - control["end_ns"]
            else:
                seq.append(control)
                gap = control["sent_ns"] - b["end_ns"]
            if gap < 75_000_000:
                raise ValueError("missing separated control")
            for r in seq:
                if not last_host <= r["sent_ns"] < r["end_ns"]:
                    raise ValueError("invalid host order")
                last_host = r["end_ns"]
            for r in (stock, control):
                if (not r["sent_ns"] <= r["point_ns"] <= r["end_ns"]
                        or not r["reply"].endswith("result=ESP_OK recovery=ESP_OK")):
                    raise ValueError("invalid desktop sweep")
            for r in (a,b):
                if (r["ordinal"] != len(anchors)+1 or not last_local < r["t1_us"] < r["t2_us"] < r["t3_us"]
                        or not 1 <= r["reads"] <= 65535):
                    raise ValueError("invalid handheld anchor")
                anchors.append(r)
                last_local = r["t3_us"]
            visits.append(visit)
    out = []
    for visit in visits:
        a, b, data, stock, control = (visit[k] for k in ("open","close","buffer","stock","control"))
        previous = a["t3_us"]
        windows = []
        for stamp, reads, level in data["steps"]:
            if not previous < stamp < b["t1_us"] or not 1 <= reads <= 65535 or not -32768 < level <= 32767:
                raise ValueError("invalid buffered step")
            row = dict(t2_us=previous,t3_us=stamp,sent_ns=a["sent_ns"],end_ns=b["end_ns"])
            windows.append(envelope(row, anchors, ppm))
            previous = stamp
        status = [data["before"], data["after"]]
        dropped = None
        if all(s["rc"] == 0 and (s["state"],s["error"]) in ((2,0),(1,-4)) for s in status):
            dropped = status[1]["dropped"] - status[0]["dropped"]
            if dropped < 0:
                raise ValueError("queue counter reversed")
        if not 0 <= len(windows) <= data["capacity"] or min(data["overflow"],data["invalid"]) < 0:
            raise ValueError("invalid journal accounting")
        p = dict(block=a["block"], slot=a["slot"], hz=a["hz"], candidates=len(windows), queue_drops=dropped)
        desktop = stock["sent_ns"], stock["point_ns"]
        # Even a perfectly timed point cannot guarantee a separation smaller than half this bracket.
        p["desktop_half_ns"] = (desktop[1]-desktop[0]+1)//2
        if data["invalid"] or data["overflow"] or not windows:
            p["unavailable"] = "invalid" if data["invalid"] else "overflow" if data["overflow"] else "empty"
        else:
            i = select_dwell(windows, desktop)
            p.update(selected=i, bounded_ns=separation(windows[i],desktop),
                     first_ns=separation(windows[0],desktop),
                     control_ns=separation(windows[i],(control["sent_ns"],control["point_ns"])),
                     handheld_peak_dbm=data["steps"][i][2]/10, desktop_mean_dbm=stock["db10"]/10)
        out.append(p)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--rate-ppm",type=int,default=1000)
    parser.add_argument("--json",action="store_true")
    args = parser.parse_args()
    try:
        rows = [json.loads(s) for s in args.capture.read_text(encoding="utf-8-sig").splitlines()]
        results = audit(rows,args.rate_ppm)
    except (ValueError, KeyError, TypeError, OSError) as exc:
        parser.exit(2, f"Cannot audit journal: {exc}\n")
    if args.json:
        print(json.dumps(dict(rate_ppm=args.rate_ppm,visits=results),indent=2))
        return
    print(f"[ LR / BUFFERED RSSI ]  timer allowance +/-{args.rate_ppm} ppm")
    print(" MHz    Used/Visits    Median upper ms    Worst upper ms     Within 100 / 125 / 150 ms")
    for hz in CENTERS:
        group = [r for r in results if r["hz"]==hz]
        upper = [r["bounded_ns"][1]/1e6 for r in group if "selected" in r]
        timings = f"{median(upper):17.2f} {max(upper):17.2f}" if upper else f"{'--':>17} {'--':>17}"
        counts = " ".join(f"{sum(v<=limit for v in upper):4}" for limit in (100,125,150))
        print(f"{hz//1000000:4} {len(upper):7}/{len(group):<6} {timings}        {counts}")
    usable = [r for r in results if "selected" in r]
    if usable:
        print(f"Minimum separated-control lower bound: {min(r['control_ns'][0] for r in usable)/1e6:.2f} ms")


if __name__ == "__main__":
    main()
