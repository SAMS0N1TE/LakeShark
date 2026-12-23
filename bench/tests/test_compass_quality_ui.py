"""Render quality states with the production screen and exercise its tap key."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT',Path(__file__).resolve().parents[1] / "build-blocks/compass-quality"))
out.mkdir(parents=True,exist_ok=True)
for state in ("GOOD", "DISTURBED", "UNCALIBRATED"):
    env = dict(os.environ, LSSIM_COMPASS_QUALITY=state)
    env.pop("LSSIM_TURN", None)
    for landscape in (False, True):
        orientation = "landscape" if landscape else "portrait"
        args = [exe, "compass", "--tft", "-d"] + (["-l"] if landscape else [])
        def run(extra, name):
            return subprocess.check_output(args + extra + ["-o", str(out / name)], env=env, text=True)
        grid = run([], f"{state.lower()}-{orientation}.bmp")
        assert f"FIELD {state}" in grid, grid
        if state != "GOOD":
            assert ("MAG CAL before navigating" if state == "UNCALIBRATED" else "or tap MAG CAL") in grid
            if state == "DISTURBED":
                assert "magnet or metal nearby," in grid and "or tap MAG CAL" in grid
            tap = "73:25" if landscape else "41:61"
            changed = run(["-A", "40", "-x", tap + ",~30"], f"tap-{state.lower()}-{orientation}.bmp")
            assert "CALIBRAT" in changed.upper() and "FIELD " + state not in changed, changed
        print(f"PASS {state} {orientation}")



# OPTIONS' clear rows with nothing set say so instead of "... cleared".
env = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
for row, word in ((24, "No lock to clear"), (29, "No target to clear"),
                  (34, "No saved bearings to clear"), (44, "No FIND correction")):
    grid = subprocess.check_output([exe, "compass", "-d", "-A", "100", "-f", "6", "-k", "o", "-x",
                                    f"20:{row},~2,@enter,~2,@esc,~3", "-o", str(out / f"clear-{row}.bmp")],
                                   env=env, text=True)
    assert word in grid and "cleared" not in grid, grid
print("PASS clear rows")

# GO TO waiting for a fix offers GPS (tap or p); with a fix, p is nothing.
nofix = dict(env, LSSIM_COMPASS_TARGET="43.46,-71.62", LSSIM_RID_NOFIX="1")
def goto(extra, name, e):
    return subprocess.check_output([exe, "compass", "-d", "-A", "100", "-f", "8", *extra, "-o", str(out / name)],
                                   env=e, text=True).splitlines()
grid = goto(["-k", "3"], "goto-nofix.bmp", nofix)
y = next(i for i, l in enumerate(grid) if "GPS: see the fix  p" in l)
assert any("Waiting for a GPS fix" in l for l in grid)
assert "GPS" in goto(["-k", "3", "-x", "%d:%d,~3" % (grid[y].index("GPS") - 4, int(grid[y][:4]))], "goto-tap.bmp", nofix)[2]
assert "GPS" in goto(["-k", "3p"], "goto-p.bmp", nofix)[2]
fix = dict(env, LSSIM_COMPASS_TARGET="43.46,-71.62")
assert "COMPASS" in goto(["-k", "3p"], "goto-fix-p.bmp", fix)[2]
print("PASS GO TO no fix")
