"""FM: labels read whole and lists stay inside their boxes."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/fm-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    e = dict(base, **env)
    return subprocess.check_output([exe, "fm", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=e, text=True)


# Landscape SPECTRUM and MESSAGES carry ten keys in one row. OPTIONS no
# longer repeats the mode MODE names, so it and RADIO read whole.
for name, keys, env in (("spec-land", "3", {}), ("acars-land", "2", {"LSSIM_ACARS": "1"})):
    g = grid(name, "-l", "-k", keys, **env)
    rows = g.splitlines()
    i = next(i for i,row in enumerate(rows) if "OPTIONS" in row)
    radio = rows[i].index("RADIO")
    assert rows[i+1][radio-1:radio+6]=="RTL-SDR" and any(word.strip()=="OPTIONS" for word in rows[i].split("|")), g
    assert "OPTN" not in g and "OPTINS" not in g
# The VFO page has the room and keeps the mode on OPTIONS.
g = grid("vfo-land", "-l")
rows = g.splitlines()
i = next(i for i,row in enumerate(rows) if "OPTIONS" in row)
x = rows[i].index("OPTIONS")
assert rows[i+1][x+2:x+5]=="NFM", g
print("PASS landscape OPTIONS and RADIO whole")

# ACARS MESSAGES: a long message stops inside the box, so every list row
# still ends on the box's right edge.
for land in ([], ["-l"]):
    rows = grid("acars-list" + ("-land" if land else ""), *land, "-k", "2", LSSIM_ACARS="1").splitlines()
    top = next(i for i, l in enumerate(rows) if "AIRCRAFT MESSAGES" in l)
    right = rows[top].rindex("+")
    for l in rows[top + 1:top + 8]:
        assert l[right] == "|", (l, rows[top])
    at = next(i for i, l in enumerate(rows) if "N456DEF Q0" in l)
    assert "Flight AB1234" in rows[at + 1], rows[at + 1]
print("PASS ACARS rows stay inside the box")
