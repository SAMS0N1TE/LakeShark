"""TAP and DICE (store apps): quality-of-life checks (lssim). DICE's readout
fits the narrow landscape column (no text over the tray), names what works
on a board with no motion sensor, and keeps ROLL off the TFT's camera hole
in landscape; TAP keeps the saved file's whole name on the handheld's title
row and drops the Bluetooth channel note from the empty list while Bluetooth
is absent."""
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys

from PIL import Image

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/tap-dice-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}

WHITE = (246, 246, 255)          # LC_BR_WHITE, the readout's big words (and the dice)
ROLL_RED = (255, 105, 106)       # LC_BR_RED, the ROLL key


def grid(app, name, script, frames, *args, **env):
    cwd = out / name
    shutil.rmtree(cwd, ignore_errors=True)
    cwd.mkdir(parents=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": script, "LAPSIM_CONSENT": "grant",
                                        "LAPSIM_RADIO": "sim", **env},
                                   text=True, cwd=cwd, stderr=subprocess.DEVNULL)


def shot(app, name, frames, *args, **env):
    grid(app, name, "", frames, *args, **env)
    return Image.open(out / (name + ".bmp")).convert("RGB")


def count(im, box, colour):
    return sum(n for n, c in (im.crop(box).getcolors(1 << 16) or []) if c == colour)


def row_with(g, word):
    return next(l for l in g.splitlines() if word in l and not l.startswith("[app "))   # a screen row, not the log


# DICE landscape: SHAKE TO ROLL breaks onto two lines in the readout column,
# not across the tray (the tray's near edge, away from the resting dice).
im = shot("dice", "dice-land", 60, "-l")
assert count(im, (200, 760, 340, 895), WHITE) == 0, "readout text over the tray in landscape"
print("PASS DICE landscape readout stays in its column")

# DICE with no motion sensor: the hint changes (TAP TO ROLL), it is not SHAKE TO ROLL.
band = (0, 180, 568, 320)
imu = shot("dice", "dice-imu", 60).crop(band).tobytes()
none = shot("dice", "dice-noimu", 60, LAPSIM_HW="wifi,ble,sd").crop(band).tobytes()
assert imu != none, "the hint is the same with and without a motion sensor"
print("PASS DICE says what works with no motion sensor")

# DICE TFT landscape: no ROLL red within a few dots of the camera hole's edge.
im = shot("dice", "dice-tft-land", 60, "-l", "--tft")
cx, cy, r = 270, 38, 28
near = sum(1 for y in range(cy - r - 6, cy + r + 7) for x in range(cx - r - 6, cx + r + 7)
           if 0 <= y < im.height and r - 1 <= math.hypot(x - cx, y - cy) <= r + 5 and im.getpixel((x, y)) == ROLL_RED)
assert near == 0, f"ROLL runs under the camera hole ({near} dots)"
print("PASS DICE keeps ROLL off the TFT camera hole")

# TAP: the saved note keeps the file's whole name on the 52-column title row.
g = grid("tap", "tap-save", "", 60, "-k", "w")
row = row_with(g, "saved ")
assert ".pcapng" in row and "captures/tap-" not in row, row
print("PASS TAP saved note keeps the file name")

# TAP: with Bluetooth absent the empty list says so, without the channel note;
# SOURCES AND DROPS keeps the note.
g = grid("tap", "tap-empty", "", 60, LAPSIM_RADIO="none", LAPSIM_HW="sd")
assert "Bluetooth LE: this radio is absent" in g and "advertising channels" not in g, g
g = grid("tap", "tap-sources", "", 60, "-k", "i", LAPSIM_RADIO="none", LAPSIM_HW="sd")
assert "advertising channels" in g, g
print("PASS TAP empty list drops the Bluetooth channel note while it is absent")
