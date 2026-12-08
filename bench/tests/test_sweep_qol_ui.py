"""SWEEP: quality-of-life checks (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/sweep-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "sweep", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env=base, text=True, cwd=bench)


def key_width(g, word):
    """Cells between the side rails of the portrait key holding `word`."""
    line = next(ln for ln in g.splitlines() if word in ln and "|" in ln)
    col = line.find(word)
    left = line.rfind("|", 0, col)
    right = line.find("|", col)
    return right - left - 1


# Portrait keys share the width: each at least seven cells, and they answer.
g = grid("keys")
for w in ("START", "SELECT", "VIEW", "OPTIONS"):
    assert key_width(g, w) >= 7, (w, key_width(g, w), g)
assert sum(key_width(g, w) for w in ("START", "SELECT", "MUTED", "VIEW", "OPTIONS")) >= 40, g
assert "STOP" in grid("tap-start", "-x", "5:67")
assert "SWEEP OPTIONS" in grid("tap-options", "-x", "46:66")
print("PASS portrait keys share the width and answer taps")

# After START the receiver box says it is starting, not stopped.
for land in ([], ["-l"]):
    g = grid("start" + ("-land" if land else ""), *land, "-k", "s")
    assert "STARTING" in g and "STOPPED" not in g, g
print("PASS the receiver box reads STARTING")

# The landscape key row names every letter key.
g = grid("land", "-l")
for k in ("S Start/stop", "H Select", "O Options", "M Mute", "F Find"):
    assert k in g, (k, g)
print("PASS the key row names S, H and O")

# V and F need a selected device. With none they select the top one and say
# so (or why there is none) instead of doing nothing; with one V hunts it.
radar = dict(base, LSSIM_SWEEP="1", LSSIM_SWEEP_RADAR="1")


def seeded(name, keys):
    return subprocess.check_output([exe, "sweep", "-d", "-k", keys, "-o", str(out / (name + ".bmp"))],
                                   env=radar, text=True, cwd=bench)


for k in "vf":
    g = seeded("none-" + k, k)
    assert "C01 selected (1 of 15): VIEW hunts it" in g and "+- HUNT -" not in g, (k, g)
    assert "Nothing to select: START RX first" in grid("stopped-" + k, "-k", k), k
for keys in ("hv", "vv"):
    assert "+- HUNT -" in seeded("hunt-" + keys, keys), keys
print("PASS V and F with nothing selected select the top device and say so")
