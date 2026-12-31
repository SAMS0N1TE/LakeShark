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
    raw = subprocess.check_output([exe, "party", "-d", "-f", "6", *args, "-x", script,
                                    "-o", str(out / (name + ".bmp"))], env=dict(base, LSSIM_LAYOUT="1"), text=True, cwd=bench)
    return raw if script == "`k" else raw.rsplit("layout-frame ", 1)[-1]


def finds(g):
    """Read the complete list, including entries on the other two pages."""
    assert "PARTY > SEND FINDS" in g and "TRACKER" in g and "ALPR" in g
    return dict(re.findall(r"(?m)^layout-entry \d+\t[^\t]*\t([A-Z /]+)\t(ON|OFF)$", g))


def page(g):
    shown = re.search(r"(?m)^ *\d+ +PARTY OPTIONS +([12])/2 *$", g)
    assert shown, g
    page = int(shown[1]) - 1
    assert re.search(rf"(?m)^layout-menu keys 21 {(16, 5)[page]} 2 1 \d+ {page} \d+$", g), g
    return page


# WATCH PRESET is the eighth row. It names the preset both lists match, CUSTOM
# when they match none. ENTER opens the seven with the current one lit, and
# CUSTOM gives back the set a preset replaced.
PRESET = "+o" + ",@down" * 7
def pick(at):   # up from CUSTOM, the last
    return ",@enter" + ",@up" * (6 - at) + ",@enter"


SEND = ",@down,@down,@down,@down,@enter,~2"
g = grid("preset-0", PRESET + ",~2")
assert page(g) == 0 and "WATCH PRESET\tCUSTOM" in g and re.search(r"\| +custom +\|", g), g
own = finds(grid("send-0", PRESET + SEND))
assert own["ALPR / FLOCK"] == "ON" and own["VEHICLE"] == "ON" and own["TRACKER"] == "OFF", own
NAMES = ("FLOCK + POLICE", "DRONES", "TRACKERS + FOLLOW", "VEHICLES", "SKIMMERS + HACKS", "EVERYTHING", "CUSTOM")
for i, name in enumerate(NAMES[:-1]):
    g = grid("preset-%d" % (i + 1), PRESET + pick(i) + ",~2")
    assert page(g) == 0 and "WATCH PRESET\t" + name + "\n" in g, (name, g)
drones = finds(grid("send-2", PRESET + pick(1) + SEND))
assert drones["DRONE"] == "ON" and drones["MARKS"] == "ON" and drones["ALPR / FLOCK"] == "OFF", drones
back = PRESET + pick(5) + ",@enter,@down,@enter"        # EVERYTHING, then CUSTOM below it
assert "WATCH PRESET\tCUSTOM\n" in grid("preset-7", back + ",~2")
assert finds(grid("send-7", back + SEND)) == own
print("PASS WATCH PRESET names what is set, sets each of the six, and gives the custom set back")

# The list's PAGE UP / PAGE DN keys page it, as its two buttons do.
g = grid("pgdn", "+o,@pgdn,~2")
assert page(g) == 1 and g == grid("right", "+o,@right,~2").replace("right.bmp", "pgdn.bmp"), g
assert page(grid("pgup", "+o,@pgdn,@pgup,~2")) == 0
last = grid("last", "+o,@pgdn,@pgdn,~2")
assert page(last) == 1 and "layout-hit 20" in last and "NEW" in last and "DELETE" in last, last
print("PASS PgUp and PgDn page a long OPTIONS list")

# TFT landscape, either way up: a row the camera sits on ends short of it or
# starts past it, whole. Nothing is drawn under the glass.
for turn in ("-l", "--ccw"):
    g = grid("hole" + turn, "+o,~2", "--tft", turn)
    faces = [line for line in g.splitlines() if re.match(r"^ *\d+ ", line)]
    i = next(i for i, line in enumerate(faces) if "PARTY NAME" in line)
    for label, value in [("PARTY NAME", "NIGHT OWLS"), ("PARTY CODE", "fox den 7")]:
        assert abs(faces[i].index(label) - faces[i+1].upper().index(value.upper())) <= 1, g
    covered = re.findall(r"layout-masked \d+,\d+,(\d+)", g)
    assert not any(chr(int(code)).isascii() and chr(int(code)).isalnum() for code in covered), covered
print("PASS OPTIONS rows go round the TFT camera in both landscapes")

# A square: the radar has the page and says which way is up, the four letters turned with the heading. The pages are on the glass, leaving and the lock on the bottom sheet; distances in the board's unit.
g = grid("square", "~3", "--corep4x")
for word in ("RADAR", "heading up", "N0CA", "WHO", "FINDS", "TALK", "FILES", "MARK", "FIND"):
    assert word in g, (word, g)
# Check each heading at the rim, independent of the rasterized ring dots.
radar = [line[4:] for line in g.splitlines() if re.match(r"^ *\d+ ", line)][8:23]
def bearing(letter):
    return next((col, y) for y, line in enumerate(radar)
                for col, ch in enumerate(line) if ch == letter and abs(col - 23) >= 7)
north, east, south, west = map(bearing, "NESW")
assert north[0] > 23 > west[0] and east[0] > 23 > south[0], radar
assert max(north[1], west[1]) < min(east[1], south[1]), radar
g = grid("square-keys", "`k", "--corep4x")
for word in ("LEAVE", "LOCK"):
    assert "sheet: " + word in g, (word, g)
assert "PARTY OPTIONS" in grid("square-opt", "+o,~2", "--corep4x")
feet = subprocess.check_output([exe, "party", "-d", "-f", "6", "-x", "~3", "-o", str(out / "feet.bmp")],
                               env=dict(base, LSSIM_UNITS="ft"), text=True, cwd=bench)
assert " mi" in feet and " km" not in feet, feet
print("PASS PARTY on a square, and in feet and miles")
