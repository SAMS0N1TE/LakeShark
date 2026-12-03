"""DIAG: every key on the page looks like a key and does what it says."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/diag-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "diag", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True).splitlines()


def find(rows, text):
    for y, line in enumerate(rows):
        if text in line:
            return line.index(text), y
    raise AssertionError(text + " not on screen:\n" + "\n".join(rows))


# ERROR LOG: CLEAR wears the same dithered, centred face as BACK and NEXT,
# and a tap on it arms the confirm like C does.
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    rows = grid("log" + sfx, *land, "-k", "l")
    x, y = find(rows, "C  CLEAR")
    line = rows[y]
    assert line[x - 1] == "." and line[x + len("C  CLEAR")] == ".", line
    assert ".ESC  BACK." in line or "ESC  BACK." in line, line
    tap = "%d:%d,~3" % (x - 4 + 2, int(line[:4]))
    armed = grid("log-tap" + sfx, *land, "-k", "l", "-x", tap)
    find(armed, "C CONFIRM")
    find(armed, "C again confirms")
print("PASS log clear key")

# SEND REPORT has a box to tap in both postures; the default landscape pane
# (two rows short of portrait's) used to drop it and leave only the P key.
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    rows = grid("list" + sfx, *land)
    x, y = find(rows, "P REPORT")
    assert rows[y - 1][x - 1] == "+" and rows[y + 1][x - 1] == "+", rows[y - 1:y + 2]
    find(rows, "touch ")              # the foot counters are all still there
    find(rows, "rebuild ")
    sheet = grid("report" + sfx, *land, "-x", "%d:%d,~3" % (x - 4 + 3, int(rows[y][:4])))
    find(sheet, "SEND A REPORT")
print("PASS report box in both postures")
