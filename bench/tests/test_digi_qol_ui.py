"""DIGI: quality-of-life checks (lssim). The no-audio hint names a path
that exists; landscape panes reach the right edge."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/digi-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "digi", "-d", "-f", "6", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


# No audio: the hint points at OPTIONS > TEST (TEST is not on the bar).
for name, args in (("idle", ()), ("idle-land", ("-l",))):
    g = grid(name, *args, LSSIM_DIGI="idle")
    assert "or OPTIONS > TEST" in g and "tap TEST" not in g, g
print("PASS the no-audio hint names OPTIONS > TEST")

# ...and OPTIONS does hold TEST SIGNAL.
g = grid("opts", "-k", "o", LSSIM_DIGI="idle")
assert "TEST SIGNAL" in g, g
print("PASS OPTIONS lists TEST SIGNAL")

# Landscape: the HEARD panel's right edge is the screen's last column.
lines = [line[4:] for line in grid("land", "-l").splitlines() if "HEARD" in line]
assert lines, "no HEARD row"
row = lines[0].rstrip()
width = int(subprocess.check_output([exe, "digi", "-l", "-o", str(out / "w.bmp")], env=base, text=True,
                                    cwd=bench).split("landscape ")[1].split("x")[0])
assert row.endswith("+") and len(row) >= width - 1, (len(row), width, row)
print("PASS landscape panes use the full width")
