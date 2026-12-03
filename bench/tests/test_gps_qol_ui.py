"""GPS: marks never read as a compass letter, levels say their unit, the
OPTIONS row is one wide target, and the hint names R."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/gps-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "gps", "-d", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


def rows(g):
    for raw in g.splitlines():
        m = re.match(r"\s*(\d+) (.*)", raw)
        if m:
            yield int(m[1]), m[2]


# The fixture has 14 satellites: A..N used to give two of them E and N,
# the rim's East and North. The table's marks skip N E S W.
for land in ([], ["-l"]):
    g = grid("marks" + ("-land" if land else ""), *land)
    table = re.compile(r"([A-Za-z0-9])\s+\d{1,3}\s+(?:\d{3}|---)\s+(?:\d{2}|--)\s+\S+\s+(?:USED|seen)")
    marks = [m for _, r in rows(g) for m in table.findall(r)]
    assert len(marks) >= 5, g
    assert not set(marks) & set("NESW"), marks
print("PASS satellite marks leave N E S W to the rim")

# The two level rows carry their unit in the label.
g = grid("opts", "-k", "o")
assert "Minimum move, metres" in g and "Maximum gap, seconds" in g, g
print("PASS track rule rows name metres and seconds")

# A tap far right on the OPTIONS row opens OPTIONS, both orientations.
for land in ([], ["-l"]):
    g = grid("view" + ("-land" if land else ""), *land)
    y, r = next((y, r) for y, r in rows(g) if "[ OPTIONS ]" in r)
    col = r.index("[ OPTIONS ]") + 30
    g = grid("opts-tap" + ("-land" if land else ""), *land, "-x", "%d:%d,~3" % (col, y))
    assert "GPS OPTIONS" in g, g
print("PASS the whole OPTIONS row opens OPTIONS")

# The landscape hint names R for the track, and the fixture's fix has a
# first-fix time rather than 'waiting'.
g = grid("details-land", "-l", "-k", "v")
assert "R track" in g, g
assert "first fix 38 s" in g and "waiting" not in g, g
print("PASS hint names R; a fix shows its first-fix time")
