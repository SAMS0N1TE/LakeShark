"""IRIDIUM BURSTS and PINBALL (store apps): quality-of-life checks (lssim).
IRIDIUM's empty CHANNELS bars say that nothing slot-length was counted yet,
what SPURS are, and where THRESHOLD is, live and held, in portrait and
landscape; PINBALL's title names the view key as it shows and lists the
keyboard's keys."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/iridium-pinball-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(app, name, script, frames, *args, **env):
    cwd = out / name
    shutil.rmtree(cwd, ignore_errors=True)
    cwd.mkdir(parents=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": script, "LAPSIM_CONSENT": "grant",
                                        "LAPSIM_RADIO": "sim", **env},
                                   text=True, cwd=cwd, stderr=subprocess.DEVNULL)


def screen(g):
    return "\n".join(l for l in g.splitlines() if not l.startswith("[app "))


# IRIDIUM live on the sim radio: its keyed carrier is no Iridium slot, so
# nothing is counted and the bars say so, with the spurs and the threshold.
for name, args in (("ir-live", ()), ("ir-live-land", ("-l",))):
    g = screen(grid("iridium", name, "2:key=s", 200, *args))
    assert "listening: no slot bursts yet" in g, name + ": empty CHANNELS says nothing"
    assert "SPURS: heard, not slot length" in g, name + ": SPURS unexplained"
    assert "lower THRESHOLD under OPTIONS" in g, name + ": no way to the threshold"
print("PASS IRIDIUM live with nothing counted says so, portrait and landscape")

g = screen(grid("iridium", "ir-held", "2:key=s;150:key=s", 200))
assert "held: no slot bursts counted" in g, "held with nothing counted says nothing"
assert "listening:" not in g, "held still says listening"
print("PASS IRIDIUM held with nothing counted says held")

# IRIDIUM idle (never started): the idle page, no empty-bars note.
g = screen(grid("iridium", "ir-idle", "", 6))
assert "no slot bursts" not in g, "the empty-bars note shows before START"
print("PASS IRIDIUM idle page unchanged")

# PINBALL title: the view key by the name it shows, then the keyboard keys.
g = screen(grid("pinball", "pb-title", "", 10))
assert "[3D] TOP LEFT: 3D / TOP / 2D" in g, "title does not name the view key"
assert "ENTER PLAY / < > PACE / 1 2 TABLE" in g, "title does not list the keyboard keys"
assert "Z A M L: FLIP / V: VIEW" in g, "title does not list the flipper keys"
assert "VIEW: 3D OR 2D" not in g
g = screen(grid("pinball", "pb-title-top", "2:key=2;3:key=v", 10))
assert "[TOP] TOP LEFT: 3D / TOP / 2D" in g, "the view hint does not follow the view key"
print("PASS PINBALL title names the view key and the keyboard keys")
