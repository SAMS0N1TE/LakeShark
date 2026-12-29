"""LORA LABS and LORA SNIFF on the production renderer (lssim): no row
of keys or tips on any page in any shape, and every pane says something the
radio knows, with a receiver and without one."""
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
TIPS = re.compile(r"\btap |Leaving Labs|S start|UP/DOWN|K calibrate", re.I)


def grid(app, *args, **env):
    out = subprocess.check_output([exe, app, "-d", *(args if "-f" in args else ("-f", "6", *args)), "-o", tmp.name + "/a.bmp"],
                                  env={**base, **env}, text=True, cwd=bench)
    rows = [m[2] for m in (re.match(r"\s*(\d+) (.*)", l) for l in out.splitlines()) if m]
    assert not TIPS.search("\n".join(rows)), (app, args, env, TIPS.search("\n".join(rows)), "\n".join(rows))
    return rows


def has(rows, *words):
    text = "\n".join(rows)
    for w in words:
        assert w in text, (w, text)
    return text


def sheet(app, *args, **env):
    """The square's keys are on its bottom sheet: OPTIONS is one of them and answers."""
    out = subprocess.check_output([exe, app, "-d", *args, "-x", "`k", "-o", tmp.name + "/a.bmp"], env={**base, **env}, text=True, cwd=bench)
    keys = [ln[7:] for ln in out.splitlines() if ln.startswith("sheet: ")]
    at = next((i for i, k in enumerate(keys) if "OPT" in k), None)
    assert at is not None, (args, env, keys)
    out = subprocess.check_output([exe, app, "-d", *args, "-x", "`d%d" % at, "-o", tmp.name + "/a.bmp"], env={**base, **env}, text=True, cwd=bench)
    assert "deck: " + keys[at] + " answered" in out, (args, env, out)
    return keys


for shape in SHAPES:
    t = has(grid("labs", *shape), "PACKETS", "GFSK", "POCSAG", "BEARING", "HUNT", "ZIGBEE")
    if "--corep4x" not in shape:            # the square gives that row to the labs
        assert "heard" in t, t
    for lab in "123456789":
        grid("labs", *shape, "-k", lab)
print("PASS LORA LABS: every lab in every shape, and no row of keys")

# BEARING uncalibrated names the way to calibrate, both orientations.
for shape in ([], ["-l"]):
    t = has(grid("labs", *shape, "-k", "4"), "NOT CALIBRATED: OPTIONS or K", "EXPAND", "COMPASS")
    assert t.index("NOT CALIBRATED: OPTIONS or K") < t.index("EXPAND"), t
    assert "CALIBRATION REQUIRED" not in t, t
print("PASS BEARING says where calibration is")

# LORA SNIFF with eight channels at once: packets built byte by byte, read by
# the same code as real ones.
LIVE = dict(LSSIM_LR2021="1")
RUN = ("-A", "100", "-f", "220")
has(grid("lorasniff", *RUN, "-k", "1", **LIVE), "8 channels at once", "8 CHANNELS, HEARD FOR", "906.875 SF11", "HOW MUCH OF THE AIR IS IN USE",
    "WHERE THEY LIE", "SKYLINE", "% over the last")
has(grid("lorasniff", *RUN, "-k", "2", **LIVE), "HEARD OR SPOKEN TO", "!7c2f01b8", "[o]", "through others", "Meshtastic node", "CRYSTAL", "TALKS TO")
has(grid("lorasniff", *RUN, "-k", "3", **LIVE), "EVERY PACKET, NEWEST FIRST", "damaged", "passed on 1", "straight", "dB to spare", "ON AIR", "00 ", " straight, ")
has(grid("lorasniff", "-A", "100", "-f", "20", "-x", "+3,~200,+h,~60", **LIVE), "HELD, FROM", "LET GO")
print("PASS LORA SNIFF: channels, senders, packets, one held")

# The SX1262 alone hears one of the plan's channels and says so.
t = has(grid("lorasniff", *RUN, "-k", "1", LSSIM_LORA="1"), "one channel", "CHANNEL")
assert "at once" not in t, t
t = has(grid("lorasniff"), "0 packets", "listening")
print("PASS LORA SNIFF with one channel, and with nothing heard")

for shape in SHAPES:
    for page in "123":
        for env in ({}, LIVE):
            t = "\n".join(grid("lorasniff", *shape, *(RUN if env else ()), "-k", page, **env))
            assert "Enlarge" not in t, (shape, page, t)
            if "--corep4x" in shape:
                sheet("lorasniff", *shape, *(RUN if env else ()), "-k", page, **env)
            else:
                assert "OPT" in t, (shape, page, t)
print("PASS LORA SNIFF: every page in every shape")
