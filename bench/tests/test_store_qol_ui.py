"""STORE: quality-of-life checks (lssim). With no Wi-Fi the store names
LINK and gives a WI-FI key there; online the keys stay as they were."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/store-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    # The simulated card is relative to cwd. A cached catalog changes offline navigation.
    with tempfile.TemporaryDirectory() as card:
        return subprocess.check_output([exe, "store", "-d", "-f", "8", *args, "-o", str(out.resolve() / (name + ".bmp"))],
                                       env={**base, **env}, text=True, cwd=card)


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

# An app that is on the board opens from its card; FIND narrows, a second tap ends it; SORT by size.
g = grid("find", "-x", "+f,+d,+i,+c,+e,@enter,~2")
assert "DICE" in g and "PINBALL" not in g and "ON THIS BOARD" in g, g
g2 = grid("find-off", "-x", "+f,+d,+i,+c,+e,@enter,~2,+f,~2")
assert "PINBALL" in g2, g2
g = grid("size", "-x", "+s,+s,~2")
names = [ln for ln in g.splitlines() if "* " in ln[:12]]
assert names and "MESHTASTIC" in names[0], g
g = grid("builtin", "-x", "+f,+w,+a,+r,+d,@enter,~2")
assert "OPEN" in g, g
g = grid("builtin-open", "-x", "+f,+w,+a,+r,+d,@enter,~2,+o,~3")
assert "WARDRIVE" in g.splitlines()[2], g
print("PASS STORE finds, sorts and opens")

# An app a board's firmware cannot run is marked, says why, and is not installed; the same list on a board that can has GET.
cat = json.loads((bench / "fixtures/store/catalog.json").read_text(encoding="utf-8"))
cat["apps"] = [dict(cat["apps"][0], id="board_gamepad", name="BOARD GAMEPAD", min_firmware="2.0.0", hardware=1 << 21)]
other = out / "gamepad"
other.mkdir(exist_ok=True)
(other / "catalog.json").write_text(json.dumps(cat), encoding="utf-8")
(other / "community.json").write_text(json.dumps(dict(cat, apps=[])), encoding="utf-8")
for shape in ([], ["-l"], ["--corep4x"]):
    env = {"LSSIM_STORE_DIR": str(other)}
    square = shape == ["--corep4x"]
    page = ["-x", "10:5,~4"] if square else []      # a tap opens the app's page there
    g = grid("not-here", *shape, LAPSIM_PERIPHERAL="none", **env)
    assert "NOT HERE" in g, g
    g = grid("not-here-page", *shape, *page, LAPSIM_PERIPHERAL="none", **env)
    assert "Not for this board: " in g and (not square or "| GET" not in g), g
    if not square:
        g = grid("not-here-enter", *shape, "-x", "@enter,~3", LAPSIM_PERIPHERAL="none", **env)
        assert "This board has no Bluetooth sending." in g and "NOT HERE" in g, g
    g = grid("here", *shape, *page, **env)
    assert "NOT HERE" not in g and "Not for this board" not in g and "GET" in g, g
print("PASS an app this board cannot run says so and stays out")
