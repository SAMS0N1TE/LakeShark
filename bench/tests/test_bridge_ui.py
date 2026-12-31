import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/bridge"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def run(name, *args, bridge=True, layout=False):
    env = dict(base)
    if bridge:
        env["LSSIM_BRIDGE"] = "1"
    if layout:
        env["LSSIM_LAYOUT"] = "1"
    p = subprocess.run([exe, "mesh", "-d", "-f", "4", *args, "-o", str(out / (name + ".bmp"))],
                       env=env, text=True, capture_output=True, check=True)
    return p.stdout.rsplit("layout-frame ", 1)[-1], p.stderr


g, err = run("off", bridge=False)
assert "BRIDGE" not in g, g
g, err = run("off-land", "-l", bridge=False)
assert "BRIDGE" not in g, g
print("PASS no bridge line while nothing is paired")

g, err = run("land", "-l")
assert "send_on 0 [MT LAKE] anyone on the MeshCore side?" in err, err
assert "bridge to MT ch 0: [MC Ana] yes, reading you through the bridge" in err, err
top = next(ln for ln in g.splitlines() if ln.startswith("  1 "))
assert "BRIDGE ON  relayed 2  dropped 1  limited 0" in top, top
g, err = run("port")
assert "BRIDGE ON  relayed 2  dropped 1  limited 0" in g, g
print("PASS both directions relay tagged, another bridge's relay is dropped, the counter shows")

OPEN_OPTIONS = "40:7,~3"
OPEN_BRIDGE = OPEN_OPTIONS + ",32:64,~3"
g, err = run("options", "-x", OPEN_OPTIONS, layout=True)
assert re.search(r"(?m)^ *\d+ +MESH OPTIONS / SX1262 *$", g), g
assert "\tBRIDGE\tON 1 pair\n" in g and "layout-hit 11\n" in g and "| ON 1 pair |" in g, g

g, err = run("bridge-pair", "-x", OPEN_BRIDGE, layout=True)
assert re.search(r"(?m)^ *\d+ +MESH > BRIDGE *$", g), g
cells = {}
for line in g.splitlines():
    if line.startswith("layout-cell "):
        head, name, value, *_ = line.split("\t")
        cells[name] = (int(head.split()[1]), value)
assert cells["BACK"][0] == 0, g
for name, value in (("BRIDGE", "on"), ("PAIR THEM", "on"), ("MESHTASTIC", "0"), ("MESHCORE", "0"),
                    ("SENT MC>MT", "1"), ("SENT MT>MC", "1"), ("SKIP MC>MT", "0"), ("SKIP MT>MC", "1"),
                    ("HELD MC>MT", "0"), ("HELD MT>MC", "0")):
    assert cells[name][1].lower() == value, (name, cells[name], g)

g, err = run("back", "-x", OPEN_BRIDGE + ",5:55,~3", layout=True)
assert re.search(r"(?m)^ *\d+ +MESH OPTIONS / SX1262 *$", g) and "MESH > BRIDGE" not in g, g
assert "\tBRIDGE\tON 1 pair\n" in g and "layout-hit 11\n" in g, g
print("PASS OPTIONS > BRIDGE opens its list on one page and BACK returns to MESH OPTIONS")
