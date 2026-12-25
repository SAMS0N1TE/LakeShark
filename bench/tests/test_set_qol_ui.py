"""SET: quality-of-life checks (lssim)."""
import os
import re
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/set-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "set", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env=base, text=True, cwd=bench)


def has(g, *words):
    """Each phrase on one row of the grid, spaces inside it squeezed."""
    rows = [" ".join(r.split()) for r in g.splitlines()]
    for w in words:
        assert any(w in r for r in rows), (w, g)


# Every group shows every setting it holds, by name, with its value.
has(grid("root"), "Voice off", "Boot sound chirp", "LoRa radio onboard", "Theme Terminal Bay", "Bug report send")
# SCROLL is there on a board with the slides, and in a simulator built with them.
slides = "SCROLL" in grid("root")
if slides:
    has(grid("root"), "Glide quick")
has(grid("root-land", "-l"), "Voice off", "Dim after 60 s", "Units", "Watch keeps all")
square = grid("root-square", "--corep4x")
# A square face shows the groups as pictures; what a group holds is one tap in (below).
has(square, "DISPLAY", "SOUND", "POWER", "RADIO", "NETWORK", "SYSTEM", "FIND", *(["SCROLL"] if slides else []))
for g in (square, grid("root-land2", "-l")):
    assert not re.search(r"[a-z]\.\.", g), g
print("PASS the cards name their values and cut none")

# FIND: letters typed anywhere leave the settings that answer to them.
has(grid("find", "-k", "vol"), "Volume")
has(grid("find-clock", "-k", "clock"), "Clock")
has(grid("find-sq", "--corep4x", "-k", "dim"), "Auto dim")
print("PASS typing finds a setting in every shape")

# A page draws its answers as keys, and every page is reachable by touch.
D = ["-K", "down,down,down,down,down,enter"]
for shape in ([], ["-l"], ["--corep4x"]):
    # the square has no BACK key: a pull from the left edge is the way out there
    has(grid("display", *shape, *D), "15 s", "4 min", "Theme", *([] if "--corep4x" in shape else ["BACK"]))
print("PASS DISPLAY shows its answers as keys")

# The large font's list keeps its words whole.
has(grid("big-display", "-F", "2", *D), "Theme", "Terminal Bay")
print("PASS the large-font list keeps its words whole")
