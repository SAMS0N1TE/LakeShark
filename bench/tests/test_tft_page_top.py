"""Every app on the TFT with the tabs hidden as the board ships, in the three
fonts, upright and sideways: the page takes the rows and columns beside the
camera, and no word or number lands under it. Rules and frames run on behind
the lens. Usage: test_tft_page_top.py LSSIM"""
import concurrent.futures as cf
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

SIM = Path(sys.argv[1]).resolve()
LENS = re.compile(r"camera covers cells (\d+),(\d+) (\d+)x(\d+)")
ROW = re.compile(r"^\s*(\d+)\W(.*)$")
MASKED = re.compile(r"layout-masked (\d+),(\d+),(-?\d+)")
NOT_PAGES = {"splash", "desk"}
# Upright pages that still begin below the lens (page_keeps_clear).
BELOW = {"store", "link", "bridge", "xlate", "sweep", "digi", "mixrf", "pins",
         "packs", "lap"}    # a globe in the middle of its page; games get a clear canvas


def apps():
    out = subprocess.run([str(SIM)], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30).stdout
    names = next(line for line in out.splitlines() if line.startswith("  apps ")).split()[1:]
    assert "home" in names and len(names) > 20, names
    return [n for n in names if n not in NOT_PAGES]


def look(job):
    app, font, way = job
    with tempfile.TemporaryDirectory() as folder:
        r = subprocess.run([str(SIM), app, "--tft", way, "--no-tabs", "-F", str(font), "-d",
                            "-o", str(Path(folder, "x.bmp"))], cwd=folder, timeout=120,
                           capture_output=True, text=True, encoding="utf-8", errors="replace",
                           env=dict(os.environ, LSSIM_LAYOUT="1"))
    name = "%s font %d %s" % (app, font, {"-p": "upright", "-l": "sideways", "--ccw": "sideways, lens left"}[way])
    if r.returncode:
        return name, False, "exit %d %s" % (r.returncode, r.stdout[-200:])
    lens = LENS.search(r.stdout)
    if not lens:
        return name, False, "the simulator has no camera"
    _, y, _, h = map(int, lens.groups())
    lost = {(int(m[2]), int(m[1])): chr(max(0, int(m[3]))) for m in MASKED.finditer(r.stdout)}
    words = "".join(lost[k] for k in sorted(lost) if lost[k].isalnum())
    rows = {}
    for line in r.stdout.splitlines():
        m = ROW.match(line)
        if m:
            rows.setdefault(int(m[1]), m[2].strip(" |"))
    beside = way != "-p" or any(rows.get(n) for n in range(1, y + h))
    return name, beside, "under the lens: " + words if words else None


jobs = [(a, f, w) for a in apps() for f in (0, 1, 2) for w in ("-p", "-l", "--ccw")]
with cf.ThreadPoolExecutor(4) as pool:
    done = list(pool.map(look, jobs))
bad = ["%s: %s" % (n, why) for n, _, why in done if why]
bad += ["%s: nothing beside the lens" % n for (a, _, _), (n, beside, why) in zip(jobs, done)
        if not why and not beside and a not in BELOW]
print("\n".join(bad))
print("%d pages, %d wrong" % (len(jobs), len(bad)))
sys.exit(bool(bad))
