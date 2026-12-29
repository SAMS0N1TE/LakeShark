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

OPEN_OPTIONS = "40:7,~3,@pgdn,~3"
OPEN_BRIDGE = OPEN_OPTIONS + ",19:64,~3"
g, err = run("options", "-x", OPEN_OPTIONS, layout=True)
assert re.search(r"(?m)^ *\d+ +MESH OPTIONS / SX1262 +2/2 *$", g), g
assert "\tBRIDGE\tON 1 pair\n" in g and "layout-hit 9\n" in g and "|ON 1 pair  |" in g, g

g, err = run("bridge-pair", "-x", OPEN_BRIDGE, layout=True)
assert re.search(r"(?m)^ *\d+ +BRIDGE OPTIONS +1/2 *$", g), g
for want in ("|  armed    |", "\tMESHTASTIC CHANNEL\t0\n", "\tMESHCORE CHANNEL\t0\n", "\tPAIR\tPAIRED\n", "|  paired   |", "|   BACK    |"):
    assert want in g, (want, g)
assert re.search(r"\| +- +MESHTASTIC +\+ +\|\| +- +MESHCORE +\+ +\|[^\n]*\n *\d+ \| +0 +\|\| +0 +\|", g), g

g, err = run("bridge-counts", "-x", OPEN_BRIDGE + ",@pgdn,~3")
assert re.search(r"(?m)^ *\d+ +BRIDGE OPTIONS +2/2 *$", g), g
rows = {int(line[:3]): line[4:] for line in g.splitlines() if line[:3].strip().isdigit() and line[3:4] == ' '}
for y, x, label, count in ((63, 13, "REL MC>MT", "1"), (63, 26, "REL MT>MC", "1"),
                           (63, 39, "DROP MC>MT", "0"), (67, 0, "DROP MT>MC", "1"),
                           (67, 13, "LIM MC>MT", "0"), (67, 26, "LIM MT>MC", "0")):
    face = tuple(rows[row][x:x + 13].strip(" |") for row in (y, y + 1))
    assert face == (label, count), (label, face, g)
for y in (63, 64, 67, 68):
    assert rows[y].rstrip().endswith("|"), rows[y]

g, err = run("back", "-x", OPEN_BRIDGE + ",5:63,~3")
assert re.search(r"(?m)^ *\d+ +MESH OPTIONS / SX1262 +1/2 *$", g) and "BRIDGE OPTIONS" not in g, g
g, err = run("back-pair", "-x", OPEN_BRIDGE + ",5:63,~3,@pgdn,~3", layout=True)
assert "\tBRIDGE\tON 1 pair\n" in g and "layout-hit 9\n" in g, g
print("PASS OPTIONS > BRIDGE opens its list, fits 48 columns and BACK returns to MESH OPTIONS")
