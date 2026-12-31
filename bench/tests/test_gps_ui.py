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
base.update(LSSIM_TZ_POS="28.54,-81.38", LSSIM_UNITS="ft")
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
    t = has(grid(*shape, **WALK), "YOU ARE HERE", "24 satellites", "within about 8 ft", "28.51795, -81.37248",
            "28 31.077 N 81 22.349 W", "28 31 04.6 N 81 22 20.9 W" if shape else "28 31 04.6 N 81 22 20.9", "17R MM 63552 54636", "17R 463553 3154637",
            "EL98hm54hh", "mph", "SPEED", "HEIGHT", "HEADING", "Back to the start", "UTC", "rise 7:13a", "set 5:34p")
    assert "km/h" not in t and " m " not in t, t
t = has(grid(**{**WALK, "LSSIM_UNITS": "m"}), "km/h", "within about 2 m")
assert "mph" not in t and " ft" not in t, t
print("PASS position in six formats, feet or metres as set, the day from the fix")

# The sky: each constellation counted, every satellite's number under its bar.
t = has(grid("-k", "2", **WALK), "OVERHEAD, NORTH UP", "GPS 8/10", "GLO 5/6", "GAL 5/6", "BEI 6/8", "dB-Hz", "24 used")
t = has(grid("-k", "2j", **WALK), "dB-Hz  in the fix")
print("PASS sky by constellation, one satellite picked out")

has(grid("-k", "3", **WALK), "SINCE YOU SET OUT", "MOVING", "1:20:21", "CLIMBED", "264 ft", "HOW HIGH", "0.5 mi")
t = has(grid("-k", "4", **WALK), "9 tracks", "Ridge loop", "5.12 mi", "track-40.gpx")
at = [t.index(w) for w in ("Dec 21", "Dec 18", "Dec 16", "Dec 13")]
assert at == sorted(at), "newest first"
confirm = grid("-k", "4d", **WALK)
choices = next(i for i, row in enumerate(confirm) if "YES, DELETE" in row and "KEEP IT" in row)
assert confirm[choices - 2].strip() == "track-40.gpx", confirm
kept = has(grid("-k", "4d", "-x", "@enter,~4", **WALK), "9 tracks", "track-40.gpx")
assert "YES, DELETE" not in kept and "KEEP IT" not in kept, kept
print("PASS trip numbers, saved tracks newest first, DELETE starts on KEEP IT")

# No fix: how long, what is heard, what is wrong, the last place it knew.
for shape in ([], ["-l"], ["--corep4x"]):
    t = has(grid(*shape, LSSIM_GPS_SEARCH="94"), "LOOKING FOR THE SKY", "30 in the sky", "12 heard", "40.90470, -73.75670")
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
options = has(grid("-x", cell(rows, "OPTIONS"), **WALK), "GPS OPTIONS")
assert re.search(r"DIST STEP[^\n]*\n[^\n]*\|\s*32\.8 ft\s*\|", options), options
assert re.search(r"TIME STEP[^\n]*\n[^\n]*\|\s*30 s\s*\|", options), options
share = has(grid("-x", cell(rows, "SHARE"), **WALK), "28.51795, -81.37248", "QR CODE", "TO NOTES", "SEND MESH")
assert re.search(r"SEND MESH[^\n]*\n[^\n]*\|\s*TX is off\s*\|", share), share
code = cell(grid("-k", "s", **WALK), "QR CODE")
qr = grid("-k", "s", "-x", code, **WALK)
has(qr, "geo:28.517947,-81.372484", "DONE")
closed = has(grid("-k", "s", "-x", code + "," + cell(qr, "DONE"), **WALK), "YOU ARE HERE")
assert "geo:28.517947,-81.372484" not in closed, closed
print("PASS tabs, OPTIONS, SHARE and the code by touch")

# No row of key names, and nothing past the glass.
for shape in ([], ["-l"], ["--corep4x"]):
    for page in "1234":
        for r in grid(*shape, "-k", page, **WALK):
            assert not re.search(r"\b1-4 page|\bP mark|\bR record", r), r
print("PASS no key-hint row on any page or shape")
tmp.cleanup()
