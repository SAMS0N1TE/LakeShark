"""Compare 2 ms and 20 ms LR dwell requests across matched handheld printer visits."""
import argparse
from bisect import bisect_left
import json
from pathlib import Path
from statistics import median

from lr_printer_dwell import CHANNELS, VISIT_US, audit, ceil_ms


def minimum_budgets(steps, first_ms, stop_ms):
    """Minimum worst-case time separation for each reference ms at any and all centers."""
    limits = [[] for _ in CHANNELS]
    for out, channel in zip(limits, CHANNELS):
        intervals = [(lo, hi) for lo, hi, ch, _, _ in steps if ch == channel]
        if not intervals:
            raise ValueError("missing LR center")
        mids = [lo+hi for lo, hi in intervals]
        for ms in range(first_ms, stop_ms):
            lo, hi = 1000*ms, 1000*ms+999
            # Before the target midpoint the cost is hi-step_start and falls
            # with each later step. After it the cost is step_end-lo and rises.
            i = bisect_left(mids, lo+hi)
            candidates = intervals[max(0,i-1):i+1]
            out.append(min(max(b-lo, hi-a) for a,b in candidates))
    return [min(v) for v in zip(*limits)], [max(v) for v in zip(*limits)]


def p95(values):
    if not values:
        return None
    return sorted(values)[(95*len(values)+99)//100-1]


def block_visits(rows, within_us):
    start, = [r for r in rows if r["kind"] == "start"]
    block = start["block"]
    if block not in (0,1):
        raise ValueError("invalid counterbalance block")
    # Use the single-dwell auditor for clock intervals, receiver restoration,
    # per-visit validity, address-time wrap and the independent mask reference.
    inputs = [r for r in rows if r["kind"] == "visit"]
    order = range(6) if block == 0 else reversed(range(6))
    design = [(o, d) for o in order for d in ((2,20) if (o+block)%2==0 else (20,2))]
    if [(r["summary"]["order"],r["summary"]["dwell"]) for r in inputs] != design:
        raise ValueError("counterbalanced visit order mismatch")
    previous = 0
    for row in inputs:
        s = row["summary"]
        if s["start"] and s["start"] <= previous:
            raise ValueError("overlapping visits or device clock reset")
        previous = max(previous,s["last"])
    result = {}
    for dwell in (2,20):
        subset = [r for r in rows if r["kind"] != "visit" or r["summary"]["dwell"] == dwell]
        output = audit(subset,within_us)
        for row, v in zip((r for r in subset if r["kind"]=="visit"),output):
            if row["in_run_polls"]:
                v["unavailable"] = "status polled during acquisition"
            if "unavailable" not in v:
                start_us = row["summary"]["start"]
                end_us = start_us+VISIT_US
                any_us, all_us = minimum_budgets(row["steps"],ceil_ms(start_us),end_us//1000)
                ref = v["reference_by_mask"]
                if (sum(t<=within_us for t in any_us) != len(any_us)-ref.get(0,0)
                        or sum(t<=within_us for t in all_us) != ref.get(7,0)):
                    raise ValueError("minimum budget and coverage mask disagree")
                inside = [s for s in row["steps"] if s[0]>=start_us and s[1]<end_us]
                if not inside:
                    raise ValueError("no complete interior step")
                v.update(any_us=any_us,all_us=all_us,reads=[s[3] for s in inside],
                         longest_gap_us=max(s[1]-s[0] for s in inside))
            result[v["order"],dwell] = v
    return block, result


def compare(recordings, within_us):
    if len(recordings)!=2:
        raise ValueError("both counterbalanced blocks are required")
    starts = [next((r for r in rows if r["kind"]=="start"),{}) for rows in recordings]
    for field in ("usb","version","caps","app_sha","correction"):
        if starts[0][field] != starts[1][field]:
            raise ValueError(f"hardware or configuration changed: {field}")
    blocks = dict(block_visits(rows,within_us) for rows in recordings)
    if set(blocks)!={0,1}:
        raise ValueError("missing counterbalance block")
    groups = {2:[],20:[]}
    pairs = []
    for block,v in sorted(blocks.items()):
        for order in range(6):
            pair = [v[order,d] for d in groups]
            row = dict(block=block,order=order)
            if any("unavailable" in x for x in pair):
                row["excluded"] = [x.get("unavailable") for x in pair]
            else:
                for dwell,x in zip(groups,pair):
                    groups[dwell].append(x)
                row["visits"] = {d:dict(steps=len(x["reads"]),reads=sum(x["reads"]),
                    reports=x["eligible"],report_any=sum(bool(p["near"]) for p in x["reports"]),
                    report_all=sum(p["near"]==7 for p in x["reports"]),
                    reference_ms=x["reference_ms"],within_ms=x["reference_ms"]-x["reference_by_mask"].get(0,0),
                    any_p95_us=p95(x["any_us"]),all_p95_us=p95(x["all_us"]),longest_gap_us=x["longest_gap_us"])
                    for d,x in zip(groups,pair)}
            pairs.append(row)
    totals = {}
    for d,group in groups.items():
        any_us = [n for x in group for n in x["any_us"]]
        all_us = [n for x in group for n in x["all_us"]]
        reads = [n for x in group for n in x["reads"]]
        queues = [[v["queue_delta"][i] for v in group] for i in range(3)]
        gaps = [x["longest_gap_us"] for x in group]
        masks = [p["near"] for v in group for p in v["reports"]]
        totals[d] = dict(visits=len(group),steps=len(reads),reads=sum(reads),
                         median_reads=median(reads) if reads else None,
                         reference_ms=len(any_us),within_any=sum(n<=within_us for n in any_us),
                         within_all=sum(n<=within_us for n in all_us),any_p95_us=p95(any_us),all_p95_us=p95(all_us),
                         median_max_gap_us=median(gaps) if gaps else None,worst_gap_us=max(gaps,default=None),
                         reports=len(masks),reports_any=sum(bool(m) for m in masks),reports_all=masks.count(7),
                         queue_deltas=[sum(q) if q and None not in q else None for q in queues],
                         queue_known_visits=[sum(x is not None for x in q) for q in queues],
                         queue_known_sums=[sum(x for x in q if x is not None) for q in queues])
    return dict(within_us=within_us,pairs=pairs,totals=totals)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures",type=Path,nargs=2)
    parser.add_argument("--within-us",type=int,default=25000)
    parser.add_argument("--json",action="store_true")
    args=parser.parse_args()
    try:
        captures=[[json.loads(s) for s in path.read_text(encoding="utf-8-sig").splitlines()] for path in args.captures]
        report=compare(captures,args.within_us)
    except (KeyError,TypeError,ValueError,OSError) as exc:
        parser.exit(2,f"Cannot compare dwell requests: {exc}\n")
    if args.json:
        print(json.dumps(report,indent=2))
        return
    print(f"[ PRINTER / DWELL COMPARISON ]   timestamp budget {args.within_us/1000:g} ms")
    print("Dwell   Paired visits  Printer within   Reference ms within    p95 budget any/all     Reads/step")
    for dwell,r in report["totals"].items():
        if not r["visits"]:
            print(f"{dwell:3} ms   0/12")
            continue
        print(f"{dwell:3} ms {r['visits']:7}/12 {r['reports_any']:10}/{r['reports']:<5}"
              f" {r['within_any']:11}/{r['reference_ms']:<6}   "
              f"{r['any_p95_us']/1000:7.2f}/{r['all_p95_us']/1000:6.2f} ms   {r['median_reads']:8g}")
    print("The p95 budgets cover 95% of full reference milliseconds. Reads/step is the interior-step median.")


if __name__=="__main__":
    main()
