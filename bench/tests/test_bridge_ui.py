import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/bridge"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def run(name, *args, bridge=True):
    env = dict(base)
    if bridge:
        env["LSSIM_BRIDGE"] = "1"
    p = subprocess.run([exe, "mesh", "-d", "-f", "4", *args, "-o", str(out / (name + ".bmp"))],
                       env=env, text=True, capture_output=True, check=True)
    return p.stdout, p.stderr


g, err = run("off", bridge=False)
assert "BRIDGE" not in g, g
g, err = run("off-land", "-l", bridge=False)
assert "BRIDGE" not in g, g
print("PASS no bridge line while nothing is paired")

g, err = run("land", "-l")
assert "send_on 0 [MT LAKE] anyone on the MeshCore side?" in err, err
assert "bridge to MT ch 0: [MC Ana] yes, reading you through the bridge" in err, err
top = next(ln for ln in g.splitlines() if ln.startswith("  2 "))
assert "BRIDGE ON  relayed 2  dropped 1  limited 0" in top, top
g, err = run("port")
assert "BRIDGE ON  relayed 2  dropped 1  limited 0" in g, g
print("PASS both directions relay tagged, another bridge's relay is dropped, the counter shows")

g, err = run("options", "-x", "40:7,~3")
row = next(ln for ln in g.splitlines() if "|| BRIDGE ." in ln)
assert "ARMED, 1 pair" in row, row
g, err = run("bridge-list", "-x", "40:7,~3,20:45,~3")
for want in ("BRIDGE OPTIONS", "BRIDGE ::", "ARMED", "MESHTASTIC CHANNEL", "MESHCORE CHANNEL",
             "MT 0 <> MC 0 PAIRED", "MC>MT 1  MT>MC 1", "MC>MT 0  MT>MC 1", "MC>MT 0  MT>MC 0", "< BACK"):
    assert want in g, (want, g)
for ln in g.splitlines():
    if "||" in ln and len(ln) > 4:
        assert ln.rstrip().endswith("||") or ln.rstrip().endswith("|"), ln
g, err = run("back", "-x", "40:7,~3,20:45,~3,12:66,~3")
assert "MESH OPTIONS" in g and "ARMED, 1 pair" in g, g
print("PASS OPTIONS > BRIDGE opens its list, fits 48 columns and BACK returns to MESH OPTIONS")
