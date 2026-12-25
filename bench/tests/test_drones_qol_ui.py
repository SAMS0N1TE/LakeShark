"""DRONES: every hint on screen names a key or tap that does what it says."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/drones-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    e = dict(base, **env)
    return subprocess.check_output([exe, "drones", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=e, text=True)


# Watch off: the header points at the WATCH key, and W starts it again.
for land in ([], ["-l"]):
    g = grid("off" + ("-land" if land else ""), *land, "-k", "w", LSSIM_RID="1")
    assert "DRONE WATCH OFF" in g and "Tap WATCH to start" in g, g
    assert "OPTIONS to start" not in g
    g = grid("off-on", *land, "-k", "ww", LSSIM_RID="1")
    assert "DRONE WATCH ON" in g, g
print("PASS watch off hint")

# FIND steps to the next link on any tap; the page says so, and a tap
# in the middle of the tower moves 1/4 to 2/4.
for land, tap in (([], "25:30"), (["-l"], "40:12")):
    g = grid("find" + ("-land" if land else ""), *land, "-k", "4", LSSIM_RID="1")
    assert "Tap for the next link  [ ] step" in g and "1/4" in g, g
    g = grid("find-tap" + ("-land" if land else ""), *land, "-k", "4", "-x", tap + ",~2", LSSIM_RID="1")
    assert "2/4" in g, g
print("PASS find next-link hint")

# REMOTE ID with the BLE receiver off and nothing heard: the box offers a
# tap, and the tap starts receiving (R did; touch had only OPTIONS).
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    rows = grid("rid-off" + sfx, *land, "-k", "3").splitlines()
    y = next(i for i, l in enumerate(rows) if "Tap here to receive" in l)
    assert "R Receive" not in "\n".join(rows)
    col = rows[y].index("Tap here") - 4
    g = grid("rid-off-tap" + sfx, *land, "-k", "3", "-x", "%d:%d,~3" % (col, int(rows[y][:4])))
    assert "Nothing heard for 0:" in g and "Hears drones that say who they are." in g and "O receiver options" not in g, g
    assert "Tap here or R" not in g
print("PASS remote id tap to receive")
