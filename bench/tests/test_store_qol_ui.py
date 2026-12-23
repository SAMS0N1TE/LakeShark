"""STORE: quality-of-life checks (lssim). With no Wi-Fi the store names
LINK and gives a WI-FI key there; online the keys stay as they were."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/store-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "store", "-d", "-f", "8", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


def key_cell(g, label):
    """COL:ROW of a key label in the grid (portrait)."""
    for line in reversed(g.splitlines()[2:]):    # the bar is at the bottom
        if line[:4].strip().isdigit() and label in line:
            return "%d:%d" % (line.index(label) - 4 + 1, int(line[:4]))
    raise AssertionError(label)


OFF = {"LSSIM_STORE_OFFLINE": "1"}
for name, args in (("off", ()), ("off-land", ("-l",))):
    g = grid(name, *args, **OFF)
    assert "WI-FI" in g and "W WI-FI" not in g and "IN LINK" in g, g
    assert "Join Wi-Fi in LINK," in g and "No Wi-Fi: join one in LINK, or use the desktop." in g, g
    assert "Settings" not in g and "A ALL" not in g, g
print("PASS no Wi-Fi names LINK and has a WI-FI key")

g = grid("off-w", "-x", "+w,~3", **OFF)
assert "LAKESHARK  LINK" in g, g
g = grid("off", **OFF)
g = grid("off-tap", "-x", key_cell(g, "WI-FI") + ",~3", **OFF)
assert "LAKESHARK  LINK" in g, g
print("PASS w and a tap open LINK")

g = grid("on")
assert "IN LINK" not in g and "LAKESHARK  STORE" in g, g
print("PASS online keys unchanged")
