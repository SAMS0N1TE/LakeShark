"""EXPERIMENTS: RS41 flight pages say plainly what they have and how to get in."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/experiments-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
RS41 = ["-k", "h"]          # LSSIM_RS41 lands on RS41; H opens its flights


def grid(name, *args, **env):
    e = dict(base, LSSIM_RS41="1", **env)
    return subprocess.check_output([exe, "experiments", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=e, text=True)


# A sonde heard but never placed: its detail says NO FIX YET, not "FIX -1s ago",
# and RECOVER stays dim (there is nothing to recover to).
g = grid("nofix", *RS41, "-x", "@down,@down,@down,@enter,~2", LSSIM_RS41_NOFIX="1")
assert "N9999999" in g and "NO FIX YET / BATT 2.9 V / #77" in g, g
assert "FIX -1" not in g
g = grid("fix", *RS41, "-x", "@enter,~2")
assert re.search(r"FIX \d+s ago / BATT 3\.1 V", g), g
print("PASS no-fix detail")

# The flight list's hint names what opens a flight: by hand that is a tap
# on it and a second tap (touch()); with the keyboard, ENTER.
for land in ([], ["-l"]):
    sfx = "-land" if land else ""
    rows = grid("list" + sfx, *land, *RS41).splitlines()
    assert any("Tap a flight, tap it again for detail" in l for l in rows), "\n".join(rows)
    y = next(i for i, l in enumerate(rows) if "N1234561 / frame" in l)
    col = rows[y].index("N1234561") - 4
    tap = "%d:%d" % (col, int(rows[y][:4]))
    g = grid("list-tap2" + sfx, *land, *RS41, "-x", tap + ",~2," + tap + ",~2")
    assert "G recover in COMPASS / ESC list" in g and "-N1234561-" in g, g
    g = grid("list-keys" + sfx, *land, *RS41, LSSIM_KEYPAD="1")
    assert "ENTER detail / ESC back" in g and "Tap a flight" not in g, g
print("PASS flight list hint")
