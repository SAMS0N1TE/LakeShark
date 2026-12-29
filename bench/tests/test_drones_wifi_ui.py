"""DRONES hears Remote ID over Wi-Fi: a made-up capture on channel 6 played through the simulator's own capture code, and
WATCH's three groups. Nothing in the capture was recorded; the place is 28.54, -81.38.
python test_drones_wifi_ui.py --air OUT.pcapng writes the capture alone."""
import math
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import sys

LAT, LON = 28.54, -81.38


def height(m):
    return struct.pack("<H", int((m + 1000) * 2))


def pack(uid, t, radius, turn, up, speed, pilot, start):
    """Basic ID, location and system message of a drone that circles its pilot (metres east, north of the place)."""
    a = start + turn * t
    e, n = pilot[0] + radius * math.sin(a), pilot[1] + radius * math.cos(a)
    track = (math.degrees(a) + (90 if turn > 0 else -90)) % 360
    east = 111320 * math.cos(math.radians(LAT))
    basic = bytes([0x02, 0x12]) + uid.encode().ljust(20, b"\0") + bytes(3)
    place = struct.pack("<ii", int((LAT + n / 111320) * 1e7), int((LON + e / east) * 1e7))
    loc = bytes([0x12, 0x20 | (2 if track >= 180 else 0), int(track % 180), int(speed * 4), 0]) + place + height(up + 30) * 2 + height(up) + bytes(6)
    pilots = struct.pack("<ii", int((LAT + pilot[1] / 111320) * 1e7), int((LON + pilot[0] / east) * 1e7))
    system = bytes([0x42, 1]) + pilots + struct.pack("<HB", 1, 0) + height(0) * 2 + bytes(1) + height(30) + bytes(5)
    assert len(basic) == len(loc) == len(system) == 25
    return bytes([0xF2, 25, 3]) + basic + loc + system


def head(kind, sender):
    return bytes([kind << 4, 0, 0, 0]) + b"\xff" * 6 + sender + sender + bytes(2)


def beacon(sender, ssid, extra=b""):
    return head(8, sender) + bytes(8) + b"\x64\0\x21\x04" + bytes([0, len(ssid)]) + ssid + b"\x01\x08\x82\x84\x8b\x96\x0c\x12\x18\x24\x03\x01\x06" + extra


def in_beacon(sender, uid, count, p):
    return beacon(sender, b"RID-" + uid[-6:].encode(), bytes([0xDD, len(p) + 5]) + b"\xfa\x0b\xbc\x0d" + bytes([count]) + p)


def aware(sender, count, p):
    s = b"\x88\x69\x19\x9d\x92\x09\x01\x00\x10" + bytes([len(p) + 1, count]) + p
    return head(13, sender) + b"\x04\x09\x50\x6f\x9a\x13\x03" + struct.pack("<H", len(s)) + s


def block(kind, body):
    body += bytes(-len(body) % 4)
    n = struct.pack("<I", len(body) + 12)
    return struct.pack("<I", kind) + n + body + n


def air(path, gear=True, drones=True):
    rnd, frames = random.Random(3), []
    for t in range(300):
        if drones:
            frames.append((t + .10, -58 - rnd.randint(0, 5), in_beacon(b"\x02\x51\x10\0\0\x01", "MADEUP0000000000A1", t & 255, pack("MADEUP0000000000A1", t, 160, .045, 62, 7.2, (240, 320), 3.6))))
            frames.append((t + .35, -71 - rnd.randint(0, 5), aware(b"\x02\x51\x10\0\0\x02", t & 255, pack("MADEUP0000000000B2", t, 420, -.02, 95, 8.4, (-300, 500), 1.0))))
        for j in range(3):
            for k in range(3):
                frames.append((t + .02 * k + j * .33, -50 - 12 * k, beacon(bytes([0, 0x11, 0x22, 0, 0, k]), b"MADE-UP-%d" % k)))
            if gear:
                frames.append((t + .09 + j * .33, -66 - rnd.randint(0, 3), beacon(b"\x60\x60\x1f\0\x3f\xa2", b"MADE-UP-CAM")))
    out = block(0x0A0D0D0A, struct.pack("<IHHq", 0x1A2B3C4D, 1, 0, -1)) + block(1, struct.pack("<HHI", 127, 0, 0))
    for t, dbm, f in sorted(frames, key=lambda r: r[0]):
        p = struct.pack("<BBHI", 0, 0, 14, 8 | 32) + struct.pack("<HHbB", 2437, 0x80, dbm, 0) + f
        us = int(t * 1e6)
        out += block(6, struct.pack("<IIIII", 0, us >> 32, us & 0xFFFFFFFF, len(p), len(p)) + p)
    Path(path).write_bytes(out)


if sys.argv[1] == "--air":
    air(sys.argv[2])
    sys.exit()

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get("LSSIM_TEST_OUT", Path(__file__).resolve().parents[1] / "build-blocks/drones-wifi"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM_"))}
base.update(LSSIM_UNITS="ft", LSSIM_DW="all", LSSIM_GPS_AT="28.54,-81.38", LSSIM_COMPASS_QUALITY="HIGH")
SHAPES = {"up": [], "side": ["-l"], "square": ["--corep4x"]}
air(out / "air.pcapng")
air(out / "gear.pcapng", drones=False)
air(out / "none.pcapng", gear=False, drones=False)


def grid(name, shape, keys, then, capture="air", **env):
    e = dict(base, **env)
    if capture:
        e["LAPSIM_CAPTURE"] = str(out / (capture + ".pcapng"))
    return subprocess.check_output([exe, "drones", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-k", keys, "-x", then,
                                    "-o", str(out / f"{name}-{shape}.bmp")], env=e, text=True)


for shape in SHAPES:
    g = grid("off", shape, "3", "~60")
    assert "WI-FI" in g and "0 HEARD" in g and "MADEUP" not in g, g
    g = grid("on", shape, "3n", "~200")
    assert "CHANNEL 6" in g and "2 HEARD" in g and "0 heard" not in g and "MADEUP0000000000A1" in g and "MADEUP0000000000B2" in g, g
    assert "Wi-Fi" in g or shape != "up", g
    g = grid("again", shape, "3nn", "~60")
    assert "CHANNEL" not in g and "0 HEARD" in g, g
print("PASS off until asked for, then both ways a drone sends over Wi-Fi are heard, and off again")

for shape in SHAPES:
    g = grid("detail", shape, "3n", "~200,+d,~2")
    assert "Wi-Fi" in g and re.search(r"02:51:10:00:00:0[12]", g), g
    assert "UNVERIFIED" in g and "ABOVE TAKEOFF" in g and "Operator GPS" in g, g
print("PASS the address stands the right way round")

for shape in SHAPES:
    g = grid("home", shape, "3n", "~60", capture="none", LAPSIM_CAPTURE_JOINED="1")
    assert "CHANNEL" in g and "0 HEARD" in g, g
    g = grid("old", shape, "3n", "~60", LAPSIM_CAPTURE_NO_TRANSPORT="1")
    assert "C6 TOO OLD" in g and "0 HEARD" in g, g
print("PASS a board on its own network and one with old C6 firmware say so")

g = grid("gear", "up", "3n1", "~100", capture="gear")
assert "PROBABLE" in g and "DJI 3F:A2" in g and "drone, controller or camera" in g and "0 links heard" in g, g
g = grid("plain", "up", "3n1", "~100", capture="none")
assert "PROBABLE" not in g and "MADE-UP" not in g, g
print("PASS the address of a drone maker is probable gear and no link; other networks are nothing")

for shape in SHAPES:
    g = grid("groups", shape, "1", "~10", capture="", LSSIM_DW="every")
    assert "IDENTIFIED" in g and "says who it is, unproven" in g and "PROBABLE" in g, g
    if shape == "up":
        rows = [next(i for i, l in enumerate(g.splitlines()) if w in l) for w in ("IDENTIFIED", "PROBABLE", "UNKNOWN")]
        assert rows == sorted(rows) and "narrower than 20 MHz Wi-Fi" in g and "CONFIRMED" not in g, g
    if shape == "square":
        assert "1-4 of 5" in g and "UNKNOWN" not in g, g
        g = grid("groups-last", shape, "1[", "~10", capture="", LSSIM_DW="every")
        assert "5-5 of 5" in g and "narrower than 20 MHz Wi-Fi" in g, g
print("PASS WATCH: who names itself, what is like a link and what may be anything, each with its reason")

for shape in SHAPES:
    for page in "12":
        g = grid("held" + page, shape, page, "~10", capture="", LSSIM_DW="held", LSSIM_LORA_HOLDER="adsb_rx")
        # a lane on the square has no room for a reason; the key says it there
        assert ("used by ADS-B" in g or (shape, page) == ("square", "2")) and "TAKE THE LORA RADIO" in g and "ADS-B HAS IT" in g, g
        g = grid("taken" + page, shape, page + "t", "~10", capture="", LSSIM_DW="held", LSSIM_LORA_HOLDER="adsb_rx")
        assert "ADS-B" not in g and "TAKE THE LORA RADIO" not in g and "another app" not in g, g
    g = grid("nameless", shape, "1", "~10", capture="", LSSIM_DW="held", LSSIM_LORA_HOLDER="somebody")
    assert "another app holds the radio" in g and "TAKE THE LORA RADIO" not in g, g
print("PASS an app that keeps the LoRa radio is named, and one key takes the radio back")
