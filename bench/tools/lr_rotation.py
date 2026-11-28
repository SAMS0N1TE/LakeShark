"""Measure callback spans and owner BLE report delivery during three-center FFT rotations."""
import argparse
from collections import Counter
from itertools import permutations
import json
from pathlib import Path
import re

from lr_chip_frames import OWNER, read

CENTERS = (2402000000, 2426000000, 2480000000)
WRAP_MS = 1 << 32


def event_us(ms, anchor_us):
    """Lift the floored uint32 uptime into the nearest epoch of the reference."""
    if not 0 <= ms < WRAP_MS:
        raise ValueError("invalid uint32 uptime")
    delta = (ms - anchor_us // 1000) % WRAP_MS
    if delta == WRAP_MS // 2:
        raise ValueError("ambiguous uptime epoch")
    if delta > WRAP_MS // 2:
        delta -= WRAP_MS
    return (anchor_us // 1000 + delta) * 1000


def classify(us, visits):
    """Place the whole [us, us+1000) report interval on the P4 delivery clock."""
    end = us + 1000
    if end <= visits[0]["first_us"] or us >= visits[-1]["last_us"]:
        return "outside"
    for i, v in enumerate(visits):
        if v["first_us"] <= us and end <= v["last_us"]:
            return str(v["center_hz"])
        if i and visits[i-1]["last_us"] <= us and end <= v["first_us"]:
            return "gap"
    return "boundary"


def journal(lines):
    cursor = 0
    retained = None
    counts = Counter()
    for line in lines:
        if m := re.fullmatch(r"journal hold stored=(\d+) dropped=(\d+)", line):
            if retained is not None or int(m[2]):
                raise ValueError("invalid journal freeze")
            retained = int(m[1])
        elif m := re.search(r"bench peer=(strip|printer|flipper) event_ms=\d+ rssi=-?\d+ total=(\d+)$", line):
            counts[m[1]] += 1
            if retained is None or int(m[2]) != counts[m[1]]:
                raise ValueError("owner journal ordinal mismatch")
        elif m := re.fullmatch(r"journal page end=(\d+) stored=(\d+)", line):
            if (retained is None or int(m[2]) != retained or int(m[1]) != min(cursor+6, retained)
                    or int(m[1]) <= cursor or sum(counts.values()) != int(m[1])):
                raise ValueError("incomplete journal page")
            cursor = int(m[1])
    if cursor != retained or sum(counts.values()) != retained:
        raise ValueError("incomplete journal")
    return counts


def planned_visits():
    for block, order in enumerate(permutations(CENTERS)):
        for size in ((32, 16) if block % 2 == 0 else (16, 32)):
            for hz in order * (32 // size):
                yield block, size, hz


def capture_spans(path, lines):
    spans = [line for line in lines if line.startswith("lrchip span:")]
    if not spans:
        raw, owners = read(path)
        return "frames", [(hz, seg, len(f), f[0][0], f[-1][0]) for hz, seg, f in raw], owners
    if any("lrchip frames:" in line or "lrchip bins:" in line for line in lines):
        raise ValueError("mixed capture modes")
    captures = []
    for line in spans:
        m = re.fullmatch(r"lrchip span: hz=(\d+) segments=(\d+) frames=(\d+) first_us=(\d+) last_us=(\d+) result=ESP_OK recovery=ESP_OK", line)
        if not m:
            raise ValueError("invalid compact span or failed recovery")
        captures.append(tuple(map(int, m.groups())))
    owners = [(m[1], int(m[2])) for line in lines if (m := OWNER.search(line))]
    return "span", captures, owners


def analyze(path, budget_ms=8000):
    lines = path.read_text(encoding="ascii").splitlines()
    mode, captures, owner = capture_spans(path, lines)
    counts = journal(lines)
    retries = {}
    for line in lines:
        if line.startswith("retry "):
            m = re.fullmatch(r"retry (\d+) (\d+) (\d+) (\d+) (\d+) lrchip span: hz=(\d+) segments=4 frames=0 first_us=0 last_us=0 result=ESP_ERR_INVALID_RESPONSE recovery=ESP_OK", line)
            if not m or mode != "span":
                raise ValueError("invalid retry receipt")
            block, size, center, start, end, reply_hz = map(int, m.groups())
            if center != reply_hz or start in retries or end <= start:
                raise ValueError("inconsistent retry receipt")
            retries[start] = (block, size, center, end)
    session_count = 54 + len(retries)
    if len(owner) != sum(counts.values()) or lines[-1] != f"complete sessions={session_count} frames=1152 idle=1 dice=1":
        raise ValueError("incomplete rotation trial")
    receipts = [line.split()[1:] for line in lines if line.startswith("rotation ")]
    schedule = list(planned_visits())
    if len(receipts) != len(captures) or len(receipts) != len(schedule):
        raise ValueError("missing visit")
    groups = {}
    previous_end = previous_callback = 0
    for capture, receipt, expected in zip(captures, receipts, schedule):
        hz, segments, count, first_us, last_us = capture
        block, size, center, sent, rx = map(int, receipt)
        if ((block, size, center) != expected or (hz, segments, count) != (center, 4, size)
                or not previous_end <= sent < rx or not previous_callback < first_us < last_us):
            raise ValueError("unexpected visit or host time")
        previous_end = rx
        previous_callback = last_us
        retry = retries.pop(sent, None)
        if retry and (retry[:3] != expected or retry[3] >= rx):
            raise ValueError("retry assigned to wrong visit")
        groups.setdefault((block, size), []).append(dict(center_hz=hz, first_us=first_us,
            last_us=last_us, sent_ns=sent, received_ns=rx, retried=bool(retry)))
    if retries:
        raise ValueError("orphan retry receipt")
    anchor = captures[0][3]
    if previous_callback - anchor >= WRAP_MS * 500:
        raise ValueError("rotation exceeds unambiguous uptime window")
    events = [(peer, event_us(ms, anchor)) for peer, ms in owner]
    passes = []
    accounted = set()
    for (block, size), visits in groups.items():
        elapsed = (visits[-1]["received_ns"] - visits[0]["sent_ns"]) / 1e6
        span = sum(v["last_us"] - v["first_us"] for v in visits)
        envelope = visits[-1]["last_us"] - visits[0]["first_us"]
        categories = {}
        for i, (peer, us) in enumerate(events):
            kind = classify(us, visits)
            if kind != "outside":
                if i in accounted:
                    raise ValueError("report touches two passes")
                accounted.add(i)
                categories.setdefault(kind, Counter())[peer] += 1
        passes.append(dict(block=block, frames_per_visit=size, visits=visits, host_elapsed_ms=elapsed,
            within_budget=elapsed <= budget_ms, callback_span_us=span, envelope_us=envelope,
            between_visits_us=envelope-span, callback_span_fraction=span/envelope,
            third_center_first_callback_ms=(visits[2]["first_us"]-visits[0]["first_us"])/1000,
            owner_by_interval=categories))
    return dict(mode=mode, host_budget_ms=budget_ms, passes=passes, owner_total_by_peer=counts,
                outside_all_passes=len(owner)-len(accounted))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--budget-ms", type=int, default=8000)
    args = parser.parse_args()
    if args.budget_ms <= 0:
        parser.error("budget must be positive")
    print(json.dumps(analyze(args.log, args.budget_ms), indent=2))
