"""The GPS app on the production renderer, fed by receiver sentences through the
board's own parser (tools/lssim_gps.c): what each page says, in every shape,
with a fix and without one."""
import os
import pathlib
import re
import subprocess
import sys
import tempfile

sim = str(pathlib.Path(sys.argv[1]).resolve())
tmp = tempfile.TemporaryDirectory()
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
base.update(LSSIM_TZ_POS="43.44,-71.65", LSSIM_HERE="43.44,-71.65", LSSIM_UNITS="ft")
WALK = dict(LSSIM_GPS_WALK="5400", LSSIM_GPS_REC="1", LSSIM_TRACKS=tmp.name + "/tracks")


def grid(*args, **env):
    out = subprocess.run([sim, "gps", "-d", "-o", tmp.name + "/a.bmp", *args], env={**base, **env},
                         capture_output=True, text=True, check=True).stdout
    return [m[2] for m in (re.match(r"\s*(\d+) (.*)", line) for line in out.splitlines()) if m]


def has(rows, *words):
    text = "\n".join(rows)
    for w in words:
        assert w in text, (w, text)
    return text


# Where: six ways of writing one place, near enough in feet, the sun's day.
for shape in ([], ["-l"]):
    t = has(grid(*shape, **WALK), "YOU ARE HERE", "24 satellites", "within about 8 ft", "43.42245, -71.63821",
            "43 25.347 N 71 38.293 W", "43 25 20.8 N 71 38 17.6 W" if shape else "43 25 20.8 N 71 38 17.6", "19T BJ 86438 11109", "19T 286439 4811109",
            "FN43ek31jj", "mph", "SPEED", "HEIGHT", "HEADING", "Back to the start", "UTC", "rise 7:16a", "set 4:14p")
    assert "km/h" not in t and " m " not in t, t
t = has(grid(**{**WALK, "LSSIM_UNITS": "m"}), "km/h", "within about 2 m")
assert "mph" not in t and " ft" not in t, t
print("PASS position in six formats, feet or metres as set, the day from the fix")

# The sky: each constellation counted, every satellite's number under its bar.
t = has(grid("-k", "2", **WALK), "OVERHEAD, NORTH UP", "GPS 8/9", "GLO 6/8", "GAL 5/7", "BEI 5/6", "dB-Hz", "24 used")
t = has(grid("-k", "2j", **WALK), "dB-Hz  in the fix")
print("PASS sky by constellation, one satellite picked out")

has(grid("-k", "3", **WALK), "SINCE YOU SET OUT", "MOVING", "1:20:21", "CLIMBED", "264 ft", "HOW HIGH", "0.5 mi")
t = has(grid("-k", "4", **WALK), "9 tracks", "Ridge loop", "5.12 mi", "track-40.gpx")
at = [t.index(w) for w in ("Dec 21", "Dec 18", "Dec 16", "Dec 13")]
assert at == sorted(at), "newest first"
has(grid("-k", "4d", **WALK), "DELETE THIS TRACK?", "KEEP IT")
has(grid("-k", "4d", "-x", "@enter,~4", **WALK), "9 tracks")
print("PASS trip numbers, saved tracks newest first, DELETE starts on KEEP IT")

# No fix: how long, what is heard, what is wrong, the last place it knew.
for shape in ([], ["-l"], ["--corep4x"]):
    t = has(grid(*shape, LSSIM_GPS_SEARCH="94"), "LOOKING FOR THE SKY", "30 in the sky", "13 heard", "43.44000, -71.65000")
    assert "YOU ARE HERE" not in t and "within about" not in t, t
t = has(grid("-k", "p", LSSIM_GPS_SEARCH="94"), "LOOKING FOR THE SKY")
print("PASS the states before a fix say what is true")

# Touch alone reaches everything: tabs, formats, keys.
rows = grid(**WALK)
def cell(rows, word):
    for y, r in enumerate(rows):
        if word in r:
            return "%d:%d,~3" % (r.index(word) + 1, y)
    raise AssertionError(word)
has(grid("-x", cell(rows, "SKY"), **WALK), "OVERHEAD, NORTH UP")
has(grid("-x", cell(rows, "OPTIONS"), **WALK), "GPS OPTIONS", "A point every, feet", "A point every, seconds")
has(grid("-x", cell(rows, "SHARE"), **WALK), "SHARE THIS PLACE", "Copy to NOTES", "Send on MESH", "transmit is off")
has(grid("-k", "s", "-x", "@enter,~3", **WALK), "geo:43.422447,-71.638210", "close the code")
print("PASS tabs, OPTIONS, SHARE and the code by touch")

# No row of key names, and nothing past the glass.
for shape in ([], ["-l"], ["--corep4x"]):
    for page in "1234":
        for r in grid(*shape, "-k", page, **WALK):
            assert not re.search(r"\b1-4 page|\bP mark|\bR record", r), r
print("PASS no key-hint row on any page or shape")
tmp.cleanup()
