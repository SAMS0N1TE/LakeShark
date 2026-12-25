"""METERS: quality-of-life checks (lssim). The idle face is square, a
refused start reads LISTEN OFF, a held SDR gets a RADIOS key."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/meters-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "meters", "-d", "-f", "6", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


def rows(g):
    """Grid rows without the row-number gutter."""
    return [line[4:] for line in g.splitlines()[2:] if line[:4].strip().isdigit()]


# The idle face: its top edge ends in the same column as its sides.
r = rows(grid("face", LSSIM_METERS_EMPTY="1"))
top = next(i for i, line in enumerate(r) if ".----------------------." in line)
assert r[top].rstrip().rfind(".") == r[top + 1].rstrip().rfind("|"), "\n".join(r[top:top + 6])
print("PASS idle face is square")

# The SX1262 cannot hear ERT: LISTEN OFF, not PAUSED. L pauses: PAUSED.
g = grid("sx", "-x", "+r,~3,20:19,~3", LSSIM_METERS_EMPTY="1")
assert "|LISTEN |" in g and "PAUSED" not in g, g
assert "not listening" in g and "SX1262 hears" not in g and "| ON" not in g, g
g = grid("paused", "-x", "+l,~2", LSSIM_METERS_EMPTY="1")
assert "|PAUSED |" in g, g
print("PASS a refused start reads LISTEN OFF")

# REC cannot retune (another app holds the SDR): a RADIOS key, header and face.
key = "RADIOS: STOP SUB-GHZ WATCH  x"
g = grid("held", LSSIM_METERS_EMPTY="1", LSSIM_METERS_HELD="1")
assert g.count(key) == 2, g
g = grid("held-meters", LSSIM_METERS_HELD="1")
assert key in g and "LAKESHARK  METERS" in g, g
for name, script in (("held-x", "+x,~3"), ("held-tap-face", "25:50,~3"), ("held-tap-head", "12:15,~3")):
    g = grid(name, "-x", script, LSSIM_METERS_EMPTY="1", LSSIM_METERS_HELD="1")
    assert "LAKESHARK  RADIOS" in g, (name, g)
g = grid("held-land", "-l", LSSIM_METERS_EMPTY="1", LSSIM_METERS_HELD="1")
assert key in g, g
print("PASS a held SDR gets a RADIOS key")

# Free SDR: no key, and x stays in METERS.
g = grid("free", "-x", "+x,~2", LSSIM_METERS_EMPTY="1")
assert "RADIOS: STOP" not in g and "LAKESHARK  METERS" in g, g
print("PASS no key when the SDR is free")
