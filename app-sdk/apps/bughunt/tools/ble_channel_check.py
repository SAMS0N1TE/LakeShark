"""Survey three BLE advertising channels for explicitly selected bench devices."""
import argparse
import csv
import re
import statistics
import sys
import time

import serial


CHANNELS = {37: 2402, 38: 2426, 39: 2480}
ADVERT = re.compile(
    rb"lrble: ch(37|38|39)\s+(?:ADV_IND|DIRECT|NONCONN|SCAN_IND)\s+"
    rb"((?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2})[pr]\s+len=\d+\s+rssi=(-?\d+(?:\.\d+)?)"
)


def collect(port, channel, seconds, addresses):
    samples = {a: [] for a in addresses}
    done = f"lrble: done ch{channel} {seconds}s".encode()
    port.reset_input_buffer()
    port.write(f"lora lrble {channel} {seconds} 1m\r\n".encode())
    deadline = time.monotonic() + seconds + 20
    pending = b""
    while time.monotonic() < deadline:
        chunk = port.read(port.in_waiting or 1)
        if not chunk:
            continue
        lines = (pending + chunk).split(b"\n")
        pending = lines.pop()
        for line in lines:
            if done in line:
                if b"end=ESP_OK" not in line:
                    raise RuntimeError(f"radio restore failed on channel {channel}")
                return samples
            if b"lrble: start " in line or b"Guru Meditation" in line:
                raise RuntimeError(f"radio unavailable on channel {channel}")
            m = ADVERT.search(line)
            if m and int(m[1]) == channel:
                addr = m[2].decode("ascii").lower()
                if addr in samples:
                    samples[addr].append(float(m[3]))
    raise RuntimeError(f"no end-of-window report on channel {channel}")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--port", required=True, help="serial console of the LR2021 board")
    p.add_argument("--seconds", type=int, default=10, choices=range(1, 61), metavar="1..60")
    p.add_argument("address", nargs="+", help="BLE address to include in the CSV")
    args = p.parse_args()
    addresses = list(dict.fromkeys(a.lower() for a in args.address))
    if any(not re.fullmatch(r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", a) for a in addresses):
        p.error("expected six colon-separated octets for each address")
    port = serial.Serial()
    port.port, port.baudrate, port.timeout = args.port, 115200, 0.15
    port.dtr = port.rts = False
    try:
        port.open()
        rows = []
        for ch, mhz in CHANNELS.items():
            samples = collect(port, ch, args.seconds, addresses)
            for addr, levels in samples.items():
                rows.append([addr, ch, mhz, args.seconds, len(levels),
                             statistics.median(levels) if levels else "",
                             max(levels) if levels else ""])
    except (serial.SerialException, RuntimeError) as exc:
        print(f"ble_channel_check: {exc}", file=sys.stderr)
        return 1
    finally:
        port.close()
    out = csv.writer(sys.stdout, lineterminator="\n")
    out.writerow(["address", "channel", "MHz", "seconds", "advertisements", "median_dBm", "peak_dBm"])
    out.writerows(rows)
    return 0


if __name__ == "__main__":
    sys.exit(main())
