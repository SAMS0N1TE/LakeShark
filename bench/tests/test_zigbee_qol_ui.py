"""ZIGBEE on the production renderer (lssim): the air, the networks and one
frame taken apart, fed by a simulated receiver through the real parser; the
truth when there is no radio; and no row of keys or tips in any shape."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
tmp = tempfile.TemporaryDirectory()
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
SHAPES = ([], ["-l"], ["--corep4x"])
TIPS = re.compile(r"\btap |S scan|L listen|UP/DOWN|[(]F10", re.I)


def grid(*args, **env):
    out = subprocess.check_output([exe, "zigbee", "-d", *(args if "-f" in args else ("-f", "6", *args)), "-o", tmp.name + "/a.bmp"],
                                  env={**base, **env}, text=True, cwd=bench)
    rows = [m[2] for m in (re.match(r"\s*(\d+) (.*)", l) for l in out.splitlines()) if m]
    assert not TIPS.search("\n".join(rows)), (args, env, "\n".join(rows))
    return rows


def has(rows, *words):
    text = "\n".join(rows)
    for w in words:
        assert w in text, (w, text)
    return text


# Frames on the air: three networks on three channels, one open to strangers.
LIVE = dict(LSSIM_LR2021="1")
RUN = ("-A", "100", "-f", "220")
has(grid(*RUN, "-k", "1", **LIVE), "3 networks", "ENERGY ON EVERY CHANNEL", "Wi-Fi 6", "CHANNEL 15, 2425 MHz", "1 network",
    "% of air", "of the last 48 scans", "CLEAREST CHANNELS")
has(grid(*RUN, "-k", "2", **LIVE), "1A62  Zigbee", "FACE  802.15.4", "OPEN TO JOIN", "WHO TALKS TO WHOM", "[0000]", "coordinator",
    "<C2D8>", "router", "(0D5B)", "end device", "only spoken to", "ms on air")
t = has(grid(*RUN, "-k", "3", **LIVE), "EVERY FRAME, NEWEST FIRST", "beacon", "command", "damaged", "SENT BY", "HOPS LEFT", "SEAL", "ON AIR",
        "00 6188", "dBm")
assert "5AA1B2C3D4E5F6A7 >" not in t, t      # a long address by its last four digits
print("PASS the air, the networks and their frames")

# One frame stays put while more arrive.
t = has(grid("-A", "100", "-f", "20", "-x", "+3,~200,+h,~60", **LIVE), "HELD, FROM", "LET GO")
print("PASS a held frame")

# No radio for it: said once, and no table of channels in place of a reading.
for shape in SHAPES:
    t = has(grid(*shape), "no radio here for 802.15.4", "ZIGBEE needs the LR2021 radio")
    assert "dBm now" not in t and "frames, 0" not in t and "CLEAREST" not in t and "2405 MHz" not in t, (shape, t)
# Partway through the first scan: the channels read, and how many.
t = has(grid("-A", "100", "-f", "14", "-k", "1", **LIVE), "CLEAREST OF THE ")
print("PASS without the radio nothing is made up")


def sheet(*args, **env):
    """The square's keys are on its bottom sheet: OPTIONS is one of them and answers."""
    out = subprocess.check_output([exe, "zigbee", "-d", *args, "-x", "`k", "-o", tmp.name + "/a.bmp"], env={**base, **env}, text=True, cwd=bench)
    keys = [ln[7:] for ln in out.splitlines() if ln.startswith("sheet: ")]
    at = next((i for i, k in enumerate(keys) if "OPT" in k), None)
    assert at is not None, (args, env, keys)
    out = subprocess.check_output([exe, "zigbee", "-d", *args, "-x", "`d%d" % at, "-o", tmp.name + "/a.bmp"], env={**base, **env}, text=True, cwd=bench)
    assert "deck: " + keys[at] + " answered" in out, (args, env, out)
    return keys


for shape in SHAPES:
    for page in "123":
        for env in ({}, LIVE):
            t = "\n".join(grid(*shape, *(RUN if env else ()), "-k", page, **env))
            assert "Enlarge" not in t, (shape, page, t)
            if "--corep4x" in shape:
                sheet(*shape, *(RUN if env else ()), "-k", page, **env)
            else:
                assert "OPT" in t, (shape, page, t)
print("PASS every page in every shape")
