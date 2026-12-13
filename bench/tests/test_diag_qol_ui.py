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

# SEND REPORT remains reachable by touch from the overview in both postures.
# On short panes the Options tree provides the route.
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    rows = grid("list" + sfx, *land)
    find(rows, "touch ")
    find(rows, "rebuild ")
    if any("P REPORT" in row for row in rows):
        x, y = find(rows, "P REPORT")
        assert rows[y - 1][x - 1] == "+" and rows[y + 1][x - 1] == "+", rows[y - 1:y + 2]
        script = "%d:%d,~3" % (x - 4 + 3, int(rows[y][:4]))
    else:
        x, y = find(rows, "OPTIONS")
        options_tap = "%d:%d,~3" % (x - 4 + 2, int(rows[y][:4]))
        options = grid("report-options" + sfx, *land, "-x", options_tap)
        x, y = find(options, "SEND REPORT")
        script = options_tap + ",%d:%d,~3" % (x - 4 + 2, int(options[y][:4]))
    sheet = grid("report" + sfx, *land, "-x", script)
    find(sheet, "SEND A REPORT")
print("PASS report can be opened by touch in both postures")
