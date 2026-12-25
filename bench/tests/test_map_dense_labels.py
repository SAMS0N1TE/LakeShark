"""Regression replays for dense live labels and names competing with streets."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from map_seen import seen

exe, cells = (Path(x).resolve() for x in sys.argv[1:3])
mini = Path(__file__).resolve().parents[2] / "data/sample_mini.ctile"


def replay(grid, z, look, saturated=None):
    with tempfile.TemporaryDirectory() as tmp:
        env = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
        env.update(LSSIM_GRID=grid, LSSIM_MAP_ENTRY_ZOOM=str(z), LSSIM_MAP_ZOOM=str(z),
                   LSSIM_MAP_AT="40.9047,-73.7567", LSSIM_MAP_FRAMES="1")
        args = ["map"]
        if z == 12:
            env.update(LSSIM_MAP_VIEW="0", LSSIM_MAP_NODES="1")
        else:
            env.update(LSSIM_MAP_SOURCE="1", LSSIM_MAP_LOOK=str(look))
            if z == 10:
                env["LSSIM_CELLS"] = str(cells.resolve())
            else:
                env.update(LSSIM_CTILE=shutil.copy(mini, tmp), LSSIM_CARTO_DIR=tmp)
                args = ["desk", "-x", "!map,~35,Kc:f11,Uc,~60"]
        if grid == "118x31":
            args += ["-x", "~20,+x,~20"]    # with the keys up two of the aircraft lie off the ten rows left
        if saturated:
            env.update(LSSIM_STICKY_FULL="1", LSSIM_SQUAWK=saturated)
            args += ["-x", "~30,+]],~30"]
        log = subprocess.check_output([exe.resolve(), *args, "-A", "40", "-f", "30", "-d",
                                       "-o", Path(tmp)/"map.bmp"], env=env, text=True, cwd=tmp,
                                      stderr=subprocess.STDOUT)
        if z != 12: seen(log, every=True)      # z12 is the outline view here
        assert f" z={z} " in log and grid+" cells" in log, log[-800:]
        return log


for grid in ("120x45", "52x70", "118x31"):
    for look in (4, 0, 1, 2, 3):
        view = replay(grid, 10, look)
        for name in ("N55EM", "SQ7700", "UAL442", "FDX903"):
            assert name in view, (grid, look, name)
        assert "0 overlaps" in view
wide = replay("164x45", 14, 0)
assert wide.count("New Rochelle") >= 1
assert "Premium Millpond" in wide and "Titus Mill" in wide
field = replay("120x45", 12, None)
assert "GPS" in field and "GPS1.91" not in field and "GPS3.0" not in field   # the line's length may give way

# Select LIFE1 independently of the emergency. One occurrence is on
# the card. A second must be on the map, even with no sticky slots.
for code in ("7500", "7600", "7700"):
    view = replay("120x45", 10, 4, code)
    assert view.count("LIFE1") == 2 and "N55EM" in view and "SQ"+code in view
    assert "0 overlaps" in view
