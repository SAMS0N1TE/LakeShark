"""BURST SCOPE, CARRIER LEVEL and DETECTOR (store apps): quality-of-life
checks (lssim). No radio or a lost one says what to do; landscape keeps the
LIVE / HELD chip; the burst histograms say ms. All three listen from the moment
they open; START and STOP are for afterwards."""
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


def grid(app, name, script, frames, *args, radio="sim", card=False):
    # Each run in its own empty folder: DETECTOR keeps RUN and VIEW on the card.
    cwd = out / name
    if not card:                                        # card: the one the last run left
        shutil.rmtree(cwd, ignore_errors=True)
        cwd.mkdir(parents=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": script, "LAPSIM_CONSENT": "grant",
                                        "LAPSIM_RADIO": radio},
                                   text=True, cwd=cwd, stderr=subprocess.DEVNULL)


def row_with(g, word):
    return next(l for l in g.splitlines() if word in l)


# No radio at the start, or one lost while running: the status line says what to do, and fits.
for app in ("burst", "level"):
    g = grid(app, app + "-noradio", "", 60, radio="none")
    assert "! No radio. Fit the LR2021 or plug in an SDR. " in g, g
    g = grid(app, app + "-lost", "60:radio=none", 120)
    assert "! The SIM " in g and " Open the app again. " in g, g
print("PASS no radio or a lost one names the way out")

# Landscape: the glass rail keeps its state chip; portrait keeps every chip.
assert "*LIVE*" in row_with(grid("level", "level-land", "", 150, "-l"), "*CHANNEL*")
assert ".READ." in row_with(grid("level", "level-port", "", 150), "*CHANNEL*")
assert re.search(r"LIVE \d+ s, floor -\d+ dBFS", grid("burst", "burst-land", "", 200, "-l"))
assert re.search(r"HELD after \d+ s, floor -\d+ dBFS", grid("burst", "burst-held-land", "150:key=s", 200, "-l"))
print("PASS landscape keeps LIVE / HELD")

# BURST SCOPE's histograms: ms in full, and the last row says what it is over.
g = grid("burst", "burst-hist", "5:key=v;7:key=v", 200)
for label in ("<.1ms", " 3ms ", " 30ms ", ">.1s", "<1ms", ">3s"):
    assert label in g, (label, g)
assert not re.search(r" 3m \.", g), g
print("PASS histograms say ms")

# DETECTOR watches as soon as it is open; CLOSED says whether it goes on afterwards.
g = grid("detector", "det-air", "", 80, radio="none")
assert "N55EM" in g and "ON SCREEN" in g and "STOPS" in g, g
g = grid("detector", "det-air-closed", "10:key=r", 80, radio="none")
assert "WATCHING" in g and "GOES ON" in g and "N55EM" in g, g
print("PASS DETECTOR watches from the start")

# NOW: each thing seen with the rule that came nearest and why; RULES: a value
# tried on them, kept in a file of its own, there again next time, dropped.
g = grid("detector", "det-now", "", 80, radio="none")
assert re.search(r"LIFE1 .*\n.*air-low is off, fits", g) and re.search(r"N55EM .*\n.*air-emergency-squawk alert \d+s ago", g), g
low = "5:key=v;6:key=v;7:key=v;" + "".join("%d:key=@down;" % (10 + i) for i in range(9))
rows = lambda g: "\n".join(l for l in g.splitlines() if "seen that fit it" in l or "kept by you" in l)
g = grid("detector", "det-try", low, 80, radio="none")
assert "1500 ft" in g and "takes 1 of the" in rows(g) and "kept" not in g, g
g = grid("detector", "det-try", low + "".join("%d:key=@right;" % (30 + i) for i in range(4)), 80, radio="none")
assert "3500 ft" in g and "would take" in rows(g) and "KEEP" in g and "UNDO" in g, g
tuned = out / "det-try" / "sdcard/detector/tuned.txt"
assert not tuned.exists()                               # only tried
g = grid("detector", "det-try", low + "".join("%d:key=@right;" % (30 + i) for i in range(4)) + "40:key=k", 80, radio="none")
assert "kept by you, the file says 1500 ft" in g and "DROP" in g, g
assert tuned.read_text().splitlines()[1:] == ["air-low 3500"], tuned.read_text()
g = grid("detector", "det-try", low.replace("5:key=v;6:key=v;7:key=v;", ""), 80, radio="none", card=True)
assert "3500 ft" in g and "kept by you" in g, g         # RULES is where it was left
g = grid("detector", "det-try", low.replace("5:key=v;6:key=v;7:key=v;", "") + "40:key=d", 80, radio="none", card=True)
assert "1500 ft" in g and "kept" not in g, g
assert tuned.read_text().splitlines()[1:] == [], tuned.read_text()
print("PASS DETECTOR says why, and keeps a tried value")

# A small square (480x480, 45 columns): the level itself, the readings and whole numbers.
g = grid("level", "level-square", "", 150, "--corep4x")
assert "LAST SECOND" in g and "LAST MINUTE" in g and "*LIVE*" in g, g
# TURN: without a direction yet it says how far round it is; turned through, it names the strongest way.
g = grid("level", "level-turn-square", "3:key=v;4:heading=10", 60, "--corep4x")
assert "STRONGEST" in g and "TURN ROUND SLOWLY" in g and "OVER BACK" in g, g
g = grid("level", "level-turn-nocompass", "3:key=v", 60)
assert "counted from start" in g and "TURN ROUND SLOWLY" in g, g
assert "floor" in row_with(grid("burst", "burst-square", "5:key=v;7:key=v", 200, "--corep4x"), "LEVEL")
# DUE: the made-up air keys twelve times in 9.84 s and starts over, which is one sender, not twelve.
g = grid("burst", "burst-due", "", 1000)
assert re.search(r"1[12] parts every 9\.840 s", g) and "== SENDERS" in g and "0 missed" in g and "NOW" in g, g
g = grid("detector", "det-square", "", 80, "--corep4x")
assert re.search(r"o AIRCRAFT +\d+", g) and re.search(r"air-low is off, fits", g), g
g = grid("rflab", "rf-square", "10:key=v", 150, "--corep4x")
assert re.search(r"SNR +\d+\.\d dB", g) and re.search(r"IMAGE +\d+ dB +DC +-\d+ dBFS", g), g
# COMPARE: two runs of the same signal, a name, one measured again; the next visit still has them.
g = grid("rflab", "rf-compare", "60:key=a", 120, "-l")
assert re.search(r"MEASURING, \d+ s", g) and "SNR NOW" in g, g
# SPECTRE: a carrier that keys and one that stays, on all four pages, and a tap that finds one.
g = grid("spectre", "spectre-live", "", 200)
assert "*LIVE*" in g and "dBFS" in g and "HIGHEST" in g, g
g = grid("spectre", "spectre-cloud", "3:key=p", 200)
assert "HOW OFTEN EACH LEVEL WAS THERE" in g and re.search(r"STRONGEST 433\.(8|9)\d\d\.\d+ ", g) and "SINCE THE START" in g, g
assert re.search(r"433\.86\d +-\d+ +1 +100% +now", g), g
g = grid("spectre", "spectre-sitting", "3:key=p;4:key=p", 200, "-l")
assert "EVERYTHING SINCE THE START" in g and "THIS ONE" in g and re.search(r"came \d+ times?|came once", g), g
g = grid("spectre", "spectre-signals", "3:key=p;4:key=p;5:key=p", 200)
assert "RAREST first" in g and "ORDER" in g and re.search(r"up \d", g), g
g = grid("spectre", "spectre-peak", "150:key=k;152:key=c", 200)
center = re.search(r"SPECTRE +(433\.[89]\d\d\.\d{3}) MHz", g)
assert center and "M " + center[1] in g and "*MKR*" in g, g
g = grid("spectre", "spectre-peak-cloud", "3:key=p;150:key=k;152:key=c", 200)
assert re.search(r"MARKER 433\.(8|9)\d\d", g) and "CENTRE" in g, g
g = grid("spectre", "spectre-noradio", "", 60, radio="none")
assert "NO RADIO WITH A SPECTRUM" in g and "RADIO" in g, g
g = grid("spectre", "spectre-square", "", 150, "--corep4x")
assert re.search(r"\| *OPTIONS[ .]*\|", g) and "SAVE" not in g, g
g = grid("sentry", "sentry-square", "", 200, "--corep4x")
assert "1 today" in g and " 0 today" not in g, g
# SENTRY learns its week and keeps it: a second visit counts on from the first,
# and with too few days nothing is called new
g = grid("sentry", "sentry-week", "190:stop", 200)
kept = list((out / "sentry-week").rglob("save_w433920"))
assert kept and kept[0].stat().st_size > 2800, "the week was not kept"
g = grid("sentry", "sentry-week", "", 200, card=True)
assert "2 carriers" in g and "learned on 0 of 5 days" in g and "nothing is called new" in g and "NEVER" not in g, g
print("PASS SENTRY keeps what it learned and calls nothing new too early")
print("PASS a small square shows what matters")
