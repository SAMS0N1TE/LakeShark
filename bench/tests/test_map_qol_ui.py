"""MAP chrome: a map that cannot be drawn offers TILES, and entering MAP
does not open on a coverage-reset toast. The map's own drawing is not
looked at here."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/map-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "map", "-d", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


def rows(g):
    for raw in g.splitlines():
        m = re.match(r"\s*(\d+) (.*)", raw)
        if m:
            yield int(m[1]), m[2]


# No archive: the outlines note names TILES, whole, and a tap on it opens
# TILES, in both orientations.
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    g = grid("empty" + sfx, "-e", *land)
    y, r = next((y, r) for y, r in rows(g) if "OUTLINES ONLY" in r)
    assert "no map archive loaded  TILES >" in r, r
    col = r.index("TILES >")
    g = grid("empty-tap" + sfx, "-e", *land, "-x", "%d:%d,~3" % (col, y))
    assert "TILES" in g.splitlines()[2] and "OUTLINES ONLY" not in g, g
print("PASS no archive: the note offers TILES and a tap opens it")

# The first coverage outline is not announced as a reset, in either
# orientation. (The simulator's seeded marks were never written to a
# card, so it may say MAP UNSAVED instead; a board's loaded marks do not.)
for land in ([], ["-l"]):
    g = grid("enter" + ("-land" if land else ""), *land)
    assert "Coverage reset" not in g, g
print("PASS entering MAP does not open on a coverage reset")

# OPTIONS: the coverage key keeps its full detail below the short label.
g = grid("opts", "-x", "+o," + "@down," * 12 + "~2")
option_rows = dict(rows(g))
y, r = next((y, r) for y, r in option_rows.items() if "RESET SKY" in r)
x = r.index("RESET SKY")
assert "from now" in option_rows[y + 1][x:x + len("RESET SKY") + 1], g
print("PASS RESET SKY says when the aircraft outline restarts")
