"""BOOT LOG: quality-of-life checks (lssim). A line cut at the right edge
ends in '>', the boot before reads BEFORE and names bootlog-prev.txt."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/bootlog-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "bootlog", "-d", "-f", "6", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


def rows(g):
    """Grid rows without the row-number gutter."""
    return [line[4:] for line in g.splitlines()[2:] if line[:4].strip().isdigit()]


# Portrait cuts the long lines: the last text column says so; a short line has no mark.
r = rows(grid("cut"))
long_ = next(line for line in r if line.startswith("lakeshark 2.21.4-bench"))
assert long_.rstrip()[-2:] == ">|", long_
short = next(line for line in r if line.startswith("reset: power on"))
assert ">" not in short, short
# Slid right, the rest of that line still runs on; landscape has room: no mark.
r = rows(grid("cut-right", "-K", "right,right"))
assert any(line.startswith("-bench  board") and line.rstrip()[-2:] == ">|" for line in r), "\n".join(r[:12])
g = grid("cut-land", "-l")
assert "IDF v5.5.4 " in g and "v5.5.4>" not in g, g
print("PASS a cut line ends in >")

# The boot before: its key reads BEFORE, its hint names the file already on the card.
g = grid("before", "-k", "t")
assert "THE BOOT BEFORE" in g and "BEFORE " in g and "THE LAST" not in g, g
assert "Send: attach bootlog-prev.txt to a GitHub issue." in g, g
g = grid("this")
assert "THIS ONE" in g and "Send: SAVE, attach bootlog.txt to a GitHub issue." in g, g
print("PASS the boot before reads BEFORE")
