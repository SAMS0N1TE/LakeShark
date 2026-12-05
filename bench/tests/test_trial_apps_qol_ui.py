"""BURST SCOPE, CARRIER LEVEL and DETECTOR (store apps): quality-of-life
checks (lssim). No radio or a lost one says what to do; landscape keeps the
LIVE / HELD chip; the burst histograms say ms; DETECTOR stopped points the
empty AIRCRAFT view at RUN."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/trial-apps-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(app, name, script, frames, *args, radio="sim"):
    # Each run in its own empty folder: DETECTOR keeps RUN and VIEW on the card.
    cwd = out / name
    shutil.rmtree(cwd, ignore_errors=True)
    cwd.mkdir(parents=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": script, "LAPSIM_CONSENT": "grant",
                                        "LAPSIM_RADIO": radio},
                                   text=True, cwd=cwd, stderr=subprocess.DEVNULL)


def row_with(g, word):
    return next(l for l in g.splitlines() if word in l)


# No radio at START, or one lost while running: the status line says what to do, and fits.
for app in ("burst", "level"):
    g = grid(app, app + "-noradio", "5:key=s", 60, radio="none")
    assert "! No radio: fit the LR2021 or plug in an SDR " in g, g
    g = grid(app, app + "-lost", "5:key=s;60:radio=none", 120)
    assert "! The radio stopped (" in g and "): START tries again" in g, g
print("PASS no radio or a lost one names the way out")

# Landscape: the glass rail keeps its state chip; portrait keeps every chip.
assert "*LIVE*" in row_with(grid("level", "level-land", "5:key=s", 150, "-l"), "*CHANNEL*")
assert ".READ." in row_with(grid("level", "level-port", "5:key=s", 150), "*CHANNEL*")
assert "*LIVE*" in row_with(grid("burst", "burst-land", "5:key=s", 200, "-l"), "*FILTER*")
assert ".HELD." in row_with(grid("burst", "burst-held-land", "5:key=s;150:key=s", 200, "-l"), "*FILTER*")
print("PASS landscape keeps LIVE / HELD")

# BURST SCOPE's histograms: ms in full, and the last row says what it is over.
g = grid("burst", "burst-hist", "5:key=s", 200)
for label in ("<.1ms", " 3ms ", " 30ms ", ">.1s", "<1ms", ">3s"):
    assert label in g, (label, g)
assert not re.search(r" 3m \.", g), g
print("PASS histograms say ms")

# DETECTOR stopped: the empty AIRCRAFT view says RUN; running, the aircraft list.
g = grid("detector", "det-air", "5:key=v", 40, radio="none")
assert "STOPPED: RUN lists the aircraft ADS-B hears." in g, g
assert "N55EM" in grid("detector", "det-air-run", "5:key=v;10:key=r", 80, radio="none")
print("PASS DETECTOR's empty AIRCRAFT view points at RUN")
