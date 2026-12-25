"""PARTY and the shared OPTIONS list: quality-of-life checks (lssim)."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/party-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, script, *args):
    return subprocess.check_output([exe, "party", "-d", "-f", "6", *args, "-x", script,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True, cwd=bench)


def row(g, label):
    return next(ln for ln in g.splitlines() if label in ln)


def finds(g):
    """SEND FINDS as {class: ON/OFF}."""
    return dict(re.findall(r"\|\| ([A-Z /]+?) \.+ (ON|OFF) \|\|", g))


# WATCH PRESET is the ninth row. It names the preset both lists match, CUSTOM
# when they match none, and ENTER steps through every preset and back to the
# set it replaced.
PRESET = "+o" + ",@down" * 8
SEND = ",@down,@enter,~2"
g = grid("preset-0", PRESET + ",~2")
assert "CUSTOM" in row(g, "WATCH PRESET"), row(g, "WATCH PRESET")
own = finds(grid("send-0", PRESET + SEND))
assert own["ALPR / FLOCK"] == "ON" and own["VEHICLE"] == "ON" and own["TRACKER"] == "OFF", own
NAMES = ("FLOCK + POLICE", "DRONES", "TRACKERS + FOLLOW", "VEHICLES", "SKIMMERS + HACKS", "EVERYTHING", "CUSTOM")
for i, name in enumerate(NAMES):
    g = grid("preset-%d" % (i + 1), PRESET + ",@enter" * (i + 1) + ",~2")
    assert row(g, "WATCH PRESET").rstrip(" |").endswith(" " + name), (name, row(g, "WATCH PRESET"))
drones = finds(grid("send-2", PRESET + ",@enter,@enter" + SEND))
assert drones["DRONE"] == "ON" and drones["MARK"] == "ON" and drones["ALPR / FLOCK"] == "OFF", drones
assert finds(grid("send-7", PRESET + ",@enter" * 7 + SEND)) == own
print("PASS WATCH PRESET names what is set, steps through all six, and gives the custom set back")

# The list's PAGE UP / PAGE DN keys page it, as its two buttons do.
g = grid("pgdn", "+o,@pgdn,~2")
assert "-22 of 22" in g and g == grid("right", "+o,@right,~2").replace("right.bmp", "pgdn.bmp"), g
assert " 1-" in row(grid("pgup", "+o,@pgdn,@pgup,~2"), "PARTY OPTIONS")
print("PASS PgUp and PgDn page a long OPTIONS list")

# TFT landscape, either way up: a row the camera sits on ends short of it or
# starts past it, whole. Nothing is drawn under the glass.
for turn in ("-l", "--ccw"):
    g = grid("hole" + turn, "+o,~2", "--tft", turn)
    under = next(ln for ln in g.splitlines() if "| PARTY NAME " in ln)
    assert " NIGHT OWLS |" in under and "......      |" not in under, (turn, under)
    assert "| PARTY CODE " in g and " fox den 7 |" in g, g
print("PASS OPTIONS rows go round the TFT camera in both landscapes")

# A square: the radar has the page and says which way is up, the four letters turned with the heading. The pages are on the glass, leaving and the lock on the bottom sheet; distances in the board's unit.
g = grid("square", "~3", "--corep4x")
for word in ("RADAR", "heading up", "#N#", "#E##", "N0CA", "WHO", "FINDS", "TALK", "FILES", "MARK", "FIND"):
    assert word in g, (word, g)
g = grid("square-keys", "`k", "--corep4x")
for word in ("LEAVE", "LOCK"):
    assert "sheet: " + word in g, (word, g)
assert "PARTY OPTIONS" in grid("square-opt", "+o,~2", "--corep4x")
feet = subprocess.check_output([exe, "party", "-d", "-f", "6", "-x", "~3", "-o", str(out / "feet.bmp")],
                               env=dict(base, LSSIM_UNITS="ft"), text=True, cwd=bench)
assert " mi" in feet and " km" not in feet, feet
print("PASS PARTY on a square, and in feet and miles")
