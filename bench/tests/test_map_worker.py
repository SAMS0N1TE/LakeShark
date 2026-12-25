"""Exercise MAP with the production carto-idle pump and desk router."""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

from map_seen import seen

exe, cells, case = sys.argv[1:]
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
root = Path(__file__).resolve().parents[1]


def exercise(app="map", script="~30", **options):
    with tempfile.TemporaryDirectory() as d:
        env = dict(base, TEMP=d, LSSIM_MAP_FRAMES="1", **options)
        r = subprocess.run([exe, app, "-A", "40", "-f", "6", "-x", script, "-o", Path(d)/"frame.bmp"],
                           cwd=root, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           timeout=60)
        assert r.returncode == 0, r.stdout[-2000:]
        return r.stdout


if case in ("epoch", "regrid_cache"):
    result = exercise(LSSIM_CELLS=cells, LSSIM_WORKER_CHECK=case)
    seen(result, every=True)
    assert "PASS worker " + case in result, result[-2000:]
elif case == "close_shell":
    result = exercise("desk", "!run,~6,!map,~35,Ka:f4,Ua,~20", LSSIM_GRID="120x45",
                      LSSIM_MAP_SOURCE="1", LSSIM_MAP_LOOK="4", LSSIM_CELLS=cells)
    seen(result, every=True)
    assert "carto arenas" in result and "PASS: MAP leave released" in result, result
elif case == "snapshot":
    result = exercise(script="~30,@right,~25", LSSIM_MESH_STALLED="500",
                      LSSIM_MAP_SOURCE="1", LSSIM_MAP_LOOK="4", LSSIM_CELLS=cells)
    seen(result, every=True)
    assert "peer snapshot held" in result and "off=0 pend=0" in result, result
elif case == "io_guard":
    result = exercise(script="~30,@right,~20,@left,~30", LSSIM_MAP_VIEW="0", LSSIM_FIELD_GUARD="1")
    assert "FIELD worker" in result and re.search(r"v=FLD .*pic=[1-9]\d* off=0 pend=0", result), result
    result = exercise(LSSIM_FIELD_GUARD="missing", LSSIM_MAP_VIEW="0")
    assert "FIELD offline" in result and "FIELD worker" not in result, result
else:
    raise ValueError(case)
