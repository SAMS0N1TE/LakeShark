"""Every app on the TFT, upright, with the tabs hidden as the board ships:
nothing is laid out on the rows the camera takes, in any of the three fonts.
The mask under the lens hides text that starts too high, so this looks at the
cells beside it as well. Usage: test_tft_page_top.py LSSIM"""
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
NOT_PAGES = {"splash", "desk"}


def apps():
    out = subprocess.run([str(SIM)], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=30).stdout
    names = next(line for line in out.splitlines() if line.startswith("  apps ")).split()[1:]
    assert "home" in names and len(names) > 20, names
    return [n for n in names if n not in NOT_PAGES]


def look(job):
    app, font = job
    with tempfile.TemporaryDirectory() as folder:
        r = subprocess.run([str(SIM), app, "--tft", "-p", "--no-tabs", "-F", str(font), "-d",
                            "-o", str(Path(folder, "x.bmp"))], cwd=folder, timeout=120,
                           capture_output=True, text=True, encoding="utf-8", errors="replace",
                           env=dict(os.environ))
    if r.returncode:
        return "%s font %d: exit %d %s" % (app, font, r.returncode, r.stdout[-200:])
    lens = LENS.search(r.stdout)
    if not lens:
        return "%s font %d: the simulator has no camera" % job
    _, y, _, h = map(int, lens.groups())
    rows = {}
    for line in r.stdout.splitlines():
        m = ROW.match(line)
        if m:
            rows.setdefault(int(m[1]), m[2].strip(" |"))
    if len(rows) < 30:
        return "%s font %d: only %d rows in the dump" % (app, font, len(rows))
    high = [(n, rows[n]) for n in range(1, y + h) if rows.get(n)]
    return "%s font %d: laid out beside the camera %s" % (app, font, high) if high else None


jobs = [(a, f) for a in apps() for f in (0, 1, 2)]
with cf.ThreadPoolExecutor(3) as pool:
    bad = [b for b in pool.map(look, jobs) if b]
print("\n".join(bad))
print("%d pages, %d begin too high" % (len(jobs), len(bad)))
sys.exit(bool(bad))
