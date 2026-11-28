"""Compare printer report arrival milliseconds with handheld LR register-read intervals."""
import argparse
from collections import Counter
import json
from pathlib import Path
import re

CHANNELS = (37, 38, 39)
VISIT_US = 3_000_000
WRAP_MS = 1 << 32


def ceil_ms(us):
    return -(-us // 1000)


def timestamp_masks(steps, first_ms, stop_ms, budget_us):
    """One bit per center per complete millisecond. Endpoints are integer microseconds."""
    length = stop_ms - first_ms
    if length < 0 or budget_us < 0:
        raise ValueError("invalid timing window")
    near = bytearray(length)
    contained = bytearray(length)
    for lower, upper, channel, _, _ in steps:
        bit = 1 << (channel-37)
        # For t..t+999 and lower..upper, the largest distance is
        # max(upper-t, t+999-lower). Solve each inequality before rounding.
        for mask, start, end in ((near, upper-budget_us, lower+budget_us-999),
                                 (contained, lower, upper-999)):
            lo = max(0, ceil_ms(start)-first_ms)
            hi = min(length, end//1000-first_ms+1)
            for i in range(lo, hi):
                mask[i] |= bit
    return near, contained


def queue_delta(pair):
    snapshots = []
    for item in pair:
        m = re.fullmatch(r"(-?\d+),(-?\d+),(-?\d+),(\d+) ble=(-?\d+),(-?\d+),(-?\d+),(\d+),(\d+)", item)
        if not m:
            raise ValueError("malformed queue snapshot")
        lr_rc,state,error,lr_drop,ble_rc,ble_state,ble_error,ble_drop,accepted = map(int,m.groups())
        lr_valid = lr_rc == 0 and (state,error) in ((1,0),(2,0),(1,-4))
        ble_valid = (ble_rc,ble_state,ble_error) == (0,1,0)
        snapshots.append((lr_drop if lr_valid else None,ble_drop if ble_valid else None,
                          accepted if ble_valid else None))
    before, after = snapshots
    delta = [None if a is None or b is None else b-a for a,b in zip(before,after)]
    if any(n is not None and n < 0 for n in delta):
        raise ValueError("queue counter reversed")
    return delta


def analyze_visit(row, budget_us):
    s = row["summary"]
    start = s["start"]
    end = start+VISIT_US
    steps, adverts = row["steps"], row["adverts"]
    if not (0 <= s["order"] < 6 and s["state"] == 2 and s["ble"] > 0
            and len(steps) == s["steps"] and len(adverts) == s["ads"]):
        raise ValueError("invalid visit metadata or truncated export")
    result = dict(order=s["order"], steps=len(steps), exported=len(adverts), queue_delta=queue_delta(row["queues"]))
    if not start or s["last"] < end+450000 or s["bad"] or s["full"] or not steps:
        return dict(result, unavailable="incomplete acquisition")
    previous = None
    for lo,hi,ch,n,level in steps:
        if not (0 < lo < hi <= s["last"] and ch in CHANNELS and 0 < n <= 65535 and -32768 < level <= 32767
                and lo < end and hi >= start and (previous is None or lo == previous)):
            raise ValueError("invalid or nonconsecutive retained step")
        previous = hi
    if steps[0][0] > start or previous < end or {v[2] for v in steps} != set(CHANNELS):
        raise ValueError("LR steps do not cover the visit")
    first_ms, stop_ms = ceil_ms(start), end//1000
    near, contained = timestamp_masks(steps,first_ms,stop_ms,budget_us)
    reports = []
    for ms,rssi,addr_type in adverts:
        if not (0 <= ms < WRAP_MS and -128 <= rssi <= 127 and 0 <= addr_type <= 255):
            raise ValueError("invalid printer report")
        offset = (ms-(start//1000)) % WRAP_MS
        if offset > VISIT_US//1000:
            raise ValueError("advert outside buffered range")
        absolute_ms = start//1000+offset
        if first_ms <= absolute_ms < stop_ms:
            idx = absolute_ms-first_ms
            reports.append(dict(offset_us=absolute_ms*1000-start, near=near[idx], contained=contained[idx]))
    result.update(eligible=len(reports), edge_excluded=len(adverts)-len(reports), reports=reports,
                  reference_ms=len(near), reference_by_mask=dict(Counter(near)),
                  reference_contained_by_mask=dict(Counter(contained)))
    return result


def audit(rows,budget_us):
    if not isinstance(budget_us,int) or budget_us<0:
        raise ValueError("expected a nonnegative whole-microsecond budget")
    start, = [r for r in rows if r["kind"]=="start"]
    end, = [r for r in rows if r["kind"]=="end"]
    if (start["board"] != "COM19" or end["board"] != start["board"] or not end["absent"] or
            start["screen"] != end["screen"] or start["correction"] != end["correction"] or
            any("loaded=0 " not in r["stats"] for r in (start,end))):
        raise ValueError("handheld restoration check failed")
    visits = [analyze_visit(r,budget_us) for r in rows if r["kind"]=="visit"]
    if sorted(v["order"] for v in visits) != list(range(6)):
        raise ValueError("expected all six center orders")
    return visits


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture",type=Path)
    parser.add_argument("--within-us",type=int,default=25000)
    parser.add_argument("--json",action="store_true")
    args=parser.parse_args()
    try:
        rows=[json.loads(s) for s in args.capture.read_text(encoding="utf-8-sig").splitlines()]
        visits=audit(rows,args.within_us)
    except (ValueError, KeyError, TypeError, OSError) as e:
        parser.exit(2,f"Cannot audit printer timing: {e}\n")
    if args.json:
        print(json.dumps(dict(budget_us=args.within_us,visits=visits),indent=2))
        return
    print(f"[ PRINTER / LR READ TIMING ]   budget {args.within_us/1000:g} ms")
    print("Visit   Reports   Within on any   Within on all 3   Reference ms any / total")
    for v in visits:
        if "unavailable" in v:
            print(f"{v['order']+1:5}   {v['unavailable']}")
            continue
        masks=[r['near'] for r in v['reports']]
        ref=v['reference_by_mask']
        print(f"{v['order']+1:5} {len(masks):9} {sum(bool(m) for m in masks):15} {masks.count(7):17}"
              f" {v['reference_ms']-ref.get(0,0):17} / {v['reference_ms']}")
    reports = Counter()
    reference = Counter()
    for v in visits:
        if "unavailable" in v:
            continue
        for report in v["reports"]:
            reports[report["near"].bit_count()] += 1
        for mask, count in v["reference_by_mask"].items():
            reference[mask.bit_count()] += count
    print("Eligible LR centers        0        1        2        3")
    print("Printer reports     " + "".join(f"{reports[n]:9d}" for n in range(4)))
    print("Reference ms        " + "".join(f"{reference[n]:9d}" for n in range(4)))
    print("Channel bits in JSON denote eligible LR centers. The C6 advert report has no channel field.")


if __name__=="__main__":
    main()
