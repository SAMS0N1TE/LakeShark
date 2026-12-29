"""Exercise the ADS-B direct keys, gain tray and empty mini map in lssim."""

import json
import os
from pathlib import Path
import subprocess
import sys


sim = Path(sys.argv[1]).resolve()
work = sim.parent / "adsb-handheld-ui"
work.mkdir(exist_ok=True)


def draw(name, flags, script="~18", **settings):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
    env.update(LSSIM_LAYOUT="1", LSSIM_RTL="absent", LSSIM_LORA="lr2021",
               LSSIM_GPS_WALK="8", LSSIM_MAP_SOURCE="1", LSSIM_MAP_TRACE="1")
    env.update(settings)
    result = subprocess.run(
        [str(sim), "adsb", "-e", "--no-tabs", *flags, "-x", script, "-d",
         "-o", str(work / f"{name}.bmp")],
        cwd=work, env=env, capture_output=True, text=True, encoding="utf-8",
        errors="replace", check=True, timeout=20,
    )
    assert "layout-overflow" not in result.stdout, name
    frame = result.stdout.rsplit("layout-frame ", 1)[1].splitlines()
    grid = tuple(map(int, frame[0].split(",")))
    keys = [json.loads(line[11:]) for line in frame if line.startswith("layout-key ")]
    tray = [tuple(map(int, line[12:].split(","))) for line in frame if line.startswith("layout-tray ")]
    cells = "\n".join(line[4:] for line in frame if line[:4].strip().isdigit())
    return grid, keys, tray, cells, result.stdout


for name, flags in (("td-portrait", ()), ("td-landscape", ("-l",)),
                    ("tft-portrait", ("--tft",)), ("tft-landscape", ("--tft", "-l"))):
    grid, keys, tray, cells, trace = draw(name, flags)
    assert not tray, name
    assert len(keys) == 11 and all(k["kind"] == "tray" for k in keys), name
    assert all(k["box"][3] >= 44 for k in keys), name
    assert all(label in cells for label in ("FULL MAP", "SET HOME", "MAP ONLY", "FOLLOW",
                                            "ZOOM+", "ZOOM-", "RADIO", "OPTIONS")), name
    assert "OFFLINE" in cells and "LOADING MAP" not in cells and "committed" in trace, name

    _, _, tray, cells, _ = draw(name + "-gain", flags, "+;,~18")
    assert len(tray) == 1 and tray[0][5] >= 2 * grid[3], name
    assert cells.count("GAIN") == 1 and cells.count("MAX") == 1, name
    assert "GAIN 13/13" in cells, cells
    assert sum("ADSB" in line for line in cells.splitlines()) == 2, name

    ox, oy, cw, ch = grid
    x, y, w, h = keys[2]["box"]
    tap = f"{(x+w//2-ox)//cw}:{(y+h//2-oy)//ch}"
    _, _, _, cells, _ = draw(name + "-map-only", flags, tap + ",~18")
    assert "MAP ONLY" not in cells and "LIST" in cells and "MINI MAP" in cells, name

_, _, _, cells, _ = draw("map-unavailable", (), LSSIM_CARTO_NO_EMBEDDED="1")
assert "NO MAP" in cells and "No map installed" in cells and "LOADING MAP" not in cells
grid, _, tray, cells, _ = draw("td-small-font", ("-F", "4"), "+;,~18")
assert len(tray) == 1 and tray[0][5] >= 2 * grid[3] and "MAX" in cells
print("ADS-B handheld UI passed on AMOLED and TFT, portrait and landscape")
