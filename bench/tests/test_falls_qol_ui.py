"""FALLS: a waiting waterfall names the way out, and it works."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/falls-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    e = dict(base, **env)
    return subprocess.check_output([exe, "falls", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=e, text=True)


# No first row yet: the notice says to wait or change RADIO, and a tap on
# RADIO opens the radio list.
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    rows = grid("wait" + sfx, *land, "-e").splitlines()
    g = "\n".join(rows)
    assert "Waiting for first row" in g and "Wait, or tap RADIO to change" in g, g
    assert "First row after acquisition" not in g
    y = next(i for i, l in enumerate(rows) if "RADIO" in l and "BAND" in l)
    col = rows[y].index("RADIO")
    g = grid("wait-radio" + sfx, *land, "-e", "-x", "%d:%d,~3" % (col, int(rows[y][:4])))
    assert "-RADIO-" in g and "RTL-SDR" in g, g
print("PASS waiting notice names RADIO")
