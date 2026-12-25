"""Exercise the linked MAP, its real worker and both output paths under lag."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from map_seen import seen

exe, cells = map(Path, sys.argv[1:])
if not cells.is_dir(): sys.exit(f'no map cells in {cells}: test_cartocore_cells_fixture makes them (ctest does it first)')
for look, kind, engine in [(4, "pixels", "CCP"), (2, "cells", "CCS")]:
    for delay in (30, 50, 300, 500):
        env = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
        env.update(LSSIM_MAP_ENTRY_ZOOM="12", LSSIM_MAP_SOURCE="1", LSSIM_MAP_LOOK=str(look),
                   LSSIM_CELLS=str(cells), LSSIM_MAP_FRAMES="1", LSSIM_CARTO_LAG_MS=str(delay))
        with tempfile.TemporaryDirectory() as d:
            env["TEMP"] = d
            log = subprocess.check_output([exe, "map", "-A", "10", "-f", "6",
                                           "-x", "~30,@right,~85", "-o", Path(d)/"map.bmp"],
                                          env=env, text=True, stderr=subprocess.STDOUT)
        seen(log, every=True)
        assert "cells/index.cci" in log and re.search(rf"lag {kind} \d+ {delay} ms z12", log), log
        frames = [dict(re.findall(r"(\w+)=(\S+)", line)) for line in log.splitlines()
                  if line.startswith("mf ")]
        first = next(i for i, f in enumerate(frames) if f["off"] == f["pend"] == "0")
        shown = frames[first:]
        held = [f for f in shown if int(f["off"]) > 0]
        assert held and held[0]["pic"] == shown[0]["pic"] != "0", shown
        assert all(f["z"] == "12" and f["v"] == engine and int(f["lost"]) < 150 for f in shown)
        assert all(f["fill"] == "0" and int(f["pend"]) < 1000 for f in held), held
        assert shown[-1]["off"] == shown[-1]["pend"] == "0", shown
        assert int(shown[-1]["pic"]) == int(shown[0]["pic"]) + 1, shown
        print(kind, delay, "ms held and settled")
