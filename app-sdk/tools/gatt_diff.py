"""Inspect or compare service maps saved by LakeShark BLE EXPLORER."""
import argparse
import json
import re
import sys
from pathlib import Path


def handle(obj, field):
    value = obj[field]
    if type(value) is not int or not 1 <= value <= 0xffff:
        raise ValueError(f"invalid ATT handle in {field}")
    return value


def properties(mask):
    labels = ("broadcast", "read", "write-command", "write-request", "notify",
              "indicate", "signed-write", "extended")
    if type(mask) is not int or not 0 <= mask <= 255:
        raise ValueError("invalid characteristic property mask")
    return ",".join(label for i, label in enumerate(labels) if mask & (1 << i)) or "none"


def inventory(path):
    doc = json.loads(path.read_text(encoding="utf-8-sig"))
    if doc["tool"] != "LakeShark BLE EXPLORER":
        raise ValueError("expected a BLE EXPLORER snapshot")
    address = doc["address"].lower()
    if not re.fullmatch(r"(?:[a-f0-9]{2}:){5}[a-f0-9]{2}", address):
        raise ValueError("invalid device address")
    addr_type = doc["address_type"]
    if addr_type not in ("public", "random") or type(doc["complete"]) is not bool:
        raise ValueError("invalid address type or completeness flag")
    scope = doc.get("scope", "attributes")
    if scope not in ("attributes", "services"):
        raise ValueError("unknown capture scope")
    rows = {}

    def add(h, kind, obj, details):
        if h in rows:
            raise ValueError(f"duplicate attribute handle 0x{h:04x}")
        uuid = obj["uuid"].lower()
        rows[h] = (kind, uuid, details)

    def disjoint(ranges, kind):
        ordered = sorted(ranges)
        for previous, current in zip(ordered, ordered[1:]):
            if current[0] <= previous[1]:
                raise ValueError(f"overlapping {kind} ranges at 0x{current[0]:04x}")

    def check_count(field, actual):
        if field not in doc:
            return
        claimed = doc[field]
        if type(claimed) is not int or claimed < actual or (doc["complete"] and claimed != actual):
            raise ValueError(f"{field} disagrees with saved rows ({actual})")

    service_ranges = []
    characteristics = descriptors = 0
    for svc in doc["services"]:
        start = handle(svc, "start")
        end = handle(svc, "end")
        if end < start:
            raise ValueError("reversed service range")
        service_ranges.append((start, end))
        add(start, "service", svc, f"end=0x{end:04x}")
        if scope == "services":
            continue
        characteristic_ranges = []
        for ch in svc["characteristics"]:
            decl = handle(ch, "declaration")
            value = handle(ch, "value_handle")
            last = handle(ch, "end")
            if not start < decl < value <= last <= end:
                raise ValueError("characteristic outside service range")
            characteristic_ranges.append((decl, last))
            characteristics += 1
            add(decl, "characteristic", ch,
                f"service=0x{start:04x} value=0x{value:04x} end=0x{last:04x} properties={properties(ch['properties_raw'])}")
            for desc in ch["descriptors"]:
                h = handle(desc, "handle")
                if not value < h <= last:
                    raise ValueError("descriptor outside characteristic range")
                descriptors += 1
                add(h, "descriptor", desc, f"characteristic=0x{value:04x}")
        disjoint(characteristic_ranges, "characteristic")
    disjoint(service_ranges, "service")
    check_count("service_count", len(service_ranges))
    if scope == "attributes":
        check_count("characteristic_count", characteristics)
        check_count("descriptor_count", descriptors)
    return (address, addr_type), doc["complete"], scope, rows


def render(h, row):
    return f"0x{h:04x} {row[0]:14s} {row[1]} {row[2]}"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("current", type=Path, nargs="?")
    args = parser.parse_args(argv)
    try:
        device, complete, scope, before = inventory(args.baseline)
        if not args.current:
            print(f"{device[0]} {device[1]}  {scope}  {'complete' if complete else 'partial'}")
            for h, row in sorted(before.items()):
                print(render(h, row))
            return 0
        other, finished, other_scope, after = inventory(args.current)
        if other != device:
            raise ValueError("device address or address type differs")
        if not complete or not finished:
            raise ValueError("comparison requires two completed discovery walks")
        if "services" in (scope, other_scope):
            scope = "services"
            before = {h: row for h, row in before.items() if row[0] == "service"}
            after = {h: row for h, row in after.items() if row[0] == "service"}
        changes = 0
        for h in sorted(before.keys() | after.keys()):
            if before.get(h) == after.get(h):
                continue
            changes += 1
            if h in before:
                print("- " + render(h, before[h]))
            if h in after:
                print("+ " + render(h, after[h]))
        print(f"{device[0]} {device[1]}  {scope}  {len(before)} -> {len(after)} entries  {changes} changed handles")
        return int(changes > 0)
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as exc:
        print(f"gatt_diff: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
