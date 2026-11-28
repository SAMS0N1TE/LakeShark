"""Compare a TAP advertising capture with one device's saved GATT discovery walk."""
import argparse
from collections import Counter
from statistics import median
import struct
from pathlib import Path
from uuid import UUID

from gatt_diff import inventory
from tap_pcapng import packets


# Bluetooth Assigned Numbers, Common Data Types. Service solicitation and
# manufacturer-specific data describe different things and are excluded.
LIST_WIDTH = {2: 2, 3: 2, 4: 4, 5: 4, 6: 16, 7: 16}
DATA_WIDTH = {0x16: 2, 0x20: 4, 0x21: 16}
BASE_SUFFIX = "-0000-1000-8000-00805f9b34fb"


def canonical(value):
    text = value.lower()
    if len(text) == 36:
        text = str(UUID(text))
        if text.endswith(BASE_SUFFIX):
            text = text[:8]
    if len(text) == 8 and text.startswith("0000"):
        text = text[4:]
    return text


def services_in_ad(data):
    result = set()
    pos = 0
    while pos < len(data):
        size = data[pos]
        pos += 1
        if size == 0:
            if any(data[pos:]):
                raise ValueError("nonzero bytes after AD terminator")
            break
        if pos + size > len(data):
            raise ValueError("short advertising field")
        kind = data[pos]
        field = data[pos + 1:pos + size]
        pos += size
        if kind in DATA_WIDTH:
            width = DATA_WIDTH[kind]
            if len(field) < width:
                raise ValueError("short service-data UUID")
            field = field[:width]
        elif kind in LIST_WIDTH:
            width = LIST_WIDTH[kind]
            if len(field) % width:
                raise ValueError("partial UUID in service list")
        else:
            continue
        for start in range(0, len(field), width):
            raw = field[start:start + width][::-1]
            result.add(canonical(str(UUID(bytes=raw)) if width == 16 else raw.hex()))
    return result


def ble_packets(stream):
    """Yield the TAP LE LL packets without their timestamp metadata."""
    for _, _, packet in packets(stream, 256):
        yield packet


def report(capture, snapshot, quality=False):
    (addr, addr_type), complete, _, rows = inventory(snapshot)
    if not complete:
        raise ValueError("GATT snapshot must contain a completed walk")
    services = {canonical(row[1]) for row in rows.values() if row[0] == "service"}
    address = bytes.fromhex(addr.replace(":", ""))[::-1]
    counts = Counter()
    usable = dropped = 0
    levels, gaps, last = [], [], {}
    reversals = 0
    with capture.open("rb") as stream:
        for source, stamp, pkt in packets(stream, 256):
            # TAP's LE LL pseudoheader is ten bytes before the access address.
            if len(pkt) < 22 or pkt[10:14] != b"\xd6\xbe\x89\x8e" or pkt[16:22] != address:
                continue
            if pkt[14] & 15 not in (0, 2, 4, 6) or bool(pkt[14] & 0x40) != (addr_type == "random"):
                continue
            end = 16 + pkt[15]
            if end < 22 or end > len(pkt):
                dropped += 1
                continue
            try:
                observed = services_in_ad(pkt[22:end])
            except ValueError:
                dropped += 1
                continue
            counts.update(observed)
            usable += 1
            if quality:
                if pkt[8] & 2:  # LE LL pseudoheader signal power is valid
                    levels.append(struct.unpack_from("b", pkt, 1)[0])
                if source in last:
                    gap = stamp - last[source]
                    if gap >= 0:
                        gaps.append(gap * 1000)
                    else:
                        reversals += 1
                last[source] = stamp
    if not usable:
        raise ValueError(f"no usable matching advertising reports for {addr} ({dropped} malformed)")
    print(f"{addr} {addr_type} | {usable} usable reports | {dropped} malformed | {len(services)} discovered service UUIDs")
    if quality:
        for title, values in (("Report gap (ms)", gaps), ("RSSI (dBm)", levels)):
            if values:
                print(f"{title}: n={len(values)} min={float(min(values)):.2f} "
                      f"median={float(median(values)):.2f} max={float(max(values)):.2f}")
            else:
                print(f"{title}: no samples")
        print(f"Backwards timestamp steps: {reversals}. Gaps use arrival times within each capture interface.")
    print("Service UUID                           Reports  GATT")
    for uuid in sorted(services | counts.keys()):
        print(f"{uuid:36}  {counts[uuid]:7d}  {'yes' if uuid in services else 'absent from snapshot'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("snapshot", type=Path)
    parser.add_argument("--quality", action="store_true", help="include report arrival gaps and valid RSSI samples")
    args = parser.parse_args()
    try:
        report(args.capture, args.snapshot, args.quality)
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as exc:
        parser.exit(2, f"{parser.prog}: {exc}\n")


if __name__ == "__main__":
    main()
