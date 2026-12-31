"""DECT on the production renderer (lssim): bases, a call and the frame, from
made-up bursts sliced out of noise by the app's own decoder; both regions; the
truth without the radio; and no tips in any shape."""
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
LIVE = dict(LSSIM_LR2021="1")
RUN = ("-A", "50", "-f", "240")


def run(*args, **env):
    return subprocess.check_output([exe, "dect", "-d", *args, "-o", tmp.name + "/a.bmp"], env={**base, **env}, text=True, cwd=bench)


def grid(*args, **env):
    rows = [m[2] for m in (re.match(r"\s*(\d+) (.*)", l) for l in run(*(args if "-f" in args else ("-f", "6", *args)), **env).splitlines()) if m]
    t = "\n".join(rows)
    assert not TIPS.search(t), (args, env, t)
    return t


def has(t, *words):
    for w in words:
        assert w in t, (w, t)
    return t


t = has(grid(*RUN, "-k", "1", "-x", "+.,~3,+.,~3", **LIVE), "6 bases", "00A1C35E41", "123F05A102", "CALL", "idle", "1924.992 MHz", "dBm", "home phone", "MAKER",
        "code ", "SLOTS", "4, 16", "GAP", "can encrypt", "identity", "2 calls")
assert "PAIRING" not in t and "of 10" not in t, t
t = has(grid(*RUN, "-k", "2", **LIVE), "SLOTS AS ", " COUNTS THEM", "1921.536", "1928.448", " base ", " handset ", "[5E41]", "(5E41)", "base, ")
assert "1931" not in t, t
print("PASS bases, a call and the frame")

t = has(grid(*RUN, "-x", "+g,~200", **LIVE), "uses 10 of 10", "EU")
t = has(grid("-l", *RUN, "-x", "+g,~200,+2,~40", **LIVE), "1881.792", "1897.344", "E41")
assert t.index("1881.792") < t.index("1897.344"), t
# The tray holds what the page has no key for, under the radio's own name.
for page in "12":
    t = has(grid(*RUN, "-k", page, "-x", "+o,~4", LSSIM_LORA="lr2021", **LIVE), "DECT OPTIONS / LR2021", "TIME ON EACH", "200 ms", "AUTOSTART")
    assert " CARRIER   " not in t and "SX1262" not in t, t
print("PASS both regions, carriers by rising frequency")

# An empty air is said to be empty; what is not known is not shown as a number.
t = has(grid(*RUN, "-k", "1", LSSIM_DECT="none", **LIVE), "NO BASE HEARD YET", "no DECT burst", "0 bases", "1921.536", "1928.448", "-99 dBm")
assert "RFPI" not in t and "CALL" not in t, t
t = has(grid(*RUN, "-k", "2", LSSIM_DECT="none", **LIVE), "nobody speaks here", "0 damaged")
assert "COUNTS THEM" not in t and "NOT TOLD" not in t, t
print("PASS silence")

for shape in SHAPES:
    t = has(grid(*shape), "DECT NEEDS THE LR2021", "SX1262", "960 MHz")
    assert "NO BASE" not in t and "listened" not in t, (shape, t)
t = has(grid(LSSIM_NO_LORA="1"), "No LoRa radio answers")
assert "SX1262" not in t, t
print("PASS without the radio it says so, once")

for shape in SHAPES:
    for page in "12":
        for region in ("", "+g,~120"):
            for env in ({}, LIVE):
                t = grid(*shape, "-A", "50", "-f", "80", "-k", page, *(("-x", region) if region else ()), **env)
                assert "Enlarge" not in t, (shape, page, t)
                if "--corep4x" not in shape:
                    assert "OPT" in t and "REGION" in t, (shape, page, t)
print("PASS every page in every shape")
