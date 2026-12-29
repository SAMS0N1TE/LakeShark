"""FOX HUNT on the production renderer (lssim): a real circle of levels under a
turning heading, the crossing from above, the way to walk, the states without a
heading or a receiver, and every page in every shape."""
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
base["LSSIM_UNITS"] = "ft"
TURN = ["-A", "80", "-f", "240"]              # 19 s of frames at 20 degrees a second


def grid(*args, **env):
    out = subprocess.check_output([exe, "fox", "-d", *(args if "-f" in args else ("-f", "6", *args)), "-o", tmp.name + "/a.bmp"],
                                  env={**base, **env}, text=True, cwd=bench)
    return [m[2] for m in (re.match(r"\s*(\d+) (.*)", l) for l in out.splitlines()) if m]


def has(rows, *words):
    text = "\n".join(rows)
    for w in words:
        assert w in text, (w, text)
    return text


# The header shows the whole frequency once and TUNE opens it for editing.
rows = grid()
text = has(rows, "146.5650 MHz")
assert text.count("146.565") == 1, text
y, line = next((y, line) for y, line in enumerate(rows) if " TUNE " in line)
x = line.index("TUNE") + 2
left, right = line.rindex("|", 0, x), line.index("|", x)
assert rows[y + 1][left + 1:right].strip() == "MHz", text
has(grid("-x", f"{x}:{y},~3"), "FOX FREQUENCY", "146.565 MHz")
print("PASS the tuning key opens the frequency shown in the header")

# A turn: the pretend fox stands 350 degrees from the walk's end; the circle finds it.
SIM = dict(LSSIM_RFS="1", LSSIM_FOX="20")
t = has(grid(*TURN, **SIM), "WHAT EACH WAY HEARD", "SIM FOX", "SIM HEADING", "LEVEL NOW", "BEST WAY", "sure", "LEVEL OVER TIME", "3 bearings in hunt")
found = [int(x) for x in re.findall(r"(?<![\d.])(3[45]\d|00\d)(?![\d.])", t)]
assert found and all(min(abs(f - 350), 360 - abs(f - 350)) < 12 for f in found if f != 360), (found, t)
print("PASS the turn points at the fox")

t = has(grid(*TURN, "-k", "2", **SIM), "FROM ABOVE", "PROBABLY HERE", "3 lines cross", "350 N", "inside 356 ft x 175 ft", "from 585 ft NE", "bearings on the card")
assert " km" not in t and not re.search(r"\d m\b", t), t
t = has(grid(*TURN, "-k", "2", **{**SIM, "LSSIM_UNITS": "m"}), "inside 108 m x 53 m")
assert " ft" not in t and " mi" not in t, t
has(grid(*TURN, "-k", "2u", **SIM), "2 lines cross")
has(grid(*TURN, "-k", "2n", **SIM), "No bearings kept yet")
print("PASS the crossing in feet or metres, UNDO and NEW")

has(grid(*TURN, "-k", "3", **SIM), "TO THE SPOT", "UP IS AHEAD", "turn left", "350 N")
has(grid("-k", "3", **SIM), "TO THE SPOT")
has(grid(*TURN, "-k", "3", LSSIM_FOX="20"), "STRONGEST THIS WAY")
has(grid(*TURN, "-k", "k3", LSSIM_FOX="20"), "WALK")
has(grid("-k", "3"), "THE WAY", "no way known yet", "NORTH IS UP")
print("PASS the way to walk, with a crossing, with one turn, and with neither")

# No heading: said, with a key to the compass.
rows = grid()
has(rows, "SET UP THE COMPASS", "no heading, so no directions yet")
y, r = next((y, r) for y, r in enumerate(rows) if "SET UP THE COMPASS" in r)
t = "\n".join(grid("-x", "%d:%d,~3" % (r.index("SET UP") + 2, y)))
assert "SET UP THE COMPASS" not in t and "WHAT EACH WAY" not in t, t
print("PASS a compass nobody set up gets a key")

# RF SURVEY holds the SX1262: the scope names it and offers RADIOS.
key = "RADIOS: STOP RF SURVEY"
def at(rows, word, dx=0, dy=0):
    y, r = next((y, r) for y, r in enumerate(rows) if word in r)
    return "%d:%d,~3" % (r.index(word) + dx, y + dy)


picker = grid("-x", "+r,~3", LSSIM_RFS="live")
pick_sx = "+r,~3," + at(picker, "SX1262", 4)
rows = grid("-x", pick_sx, LSSIM_RFS="live")
has(rows, key)
has(grid("-l", "-x", "+r,~3,@down,@enter,~3", LSSIM_RFS="live"), key)
has(grid("-x", pick_sx + "," + at(rows, key, -1, 1), LSSIM_RFS="live")[:1], "RADIOS")
has(grid("-x", "+r,~3," + at(picker, "RTL-SDR", 4), LSSIM_DFS_HELD="FM"), "RADIOS: STOP FM")
print("PASS a held receiver gets a RADIOS key")
t = has(grid("-x", "+x,~2", LSSIM_FOX="20"), "FOX HUNT", "WHAT EACH WAY HEARD")
assert "RADIOS: STOP" not in t, t

t = has(grid("-x", "+r,~3"), "SIMULATED", "test TX")
assert re.search(r"\| *SIMULATED *\|.*\n.*\| *test TX *\|", t), t
has(grid("-k", "a"), "Sound on")
pitch = grid("-k", "o")
tap_pitch = at(pitch, "PITCH", 2)
for sw, value in ((pitch, "off"),
                  (grid("-k", "o", "-x", tap_pitch), "on"),
                  (grid("-k", "o", "-x", f"{tap_pitch},{tap_pitch}"), "off")):
    t = has(sw, "FOX HUNT OPTIONS", "PITCH")
    assert re.search(rf"\| *PITCH *\|.*\n.*\| *{value} *\|", t), t
print("PASS RADIO picker, SOUND")

# No row of key names anywhere, and every page draws in every shape.
for shape in ([], ["-l"], ["--corep4x"]):
    for page in "123":
        t = has(grid(*TURN, *shape, "-k", page, **SIM), "HUNT", "WALK")
        assert not re.search(r"R RADIO|K TAKE|O OPTIONS", t), t
print("PASS no key-hint row in any shape")
tmp.cleanup()
