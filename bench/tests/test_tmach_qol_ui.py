"""TIME MACHINE: quality-of-life checks (lssim). TIMELINE's keys are
five rows tall; off leads to RECORDING; TAPE says what lands under it."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/tmach-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "tmach", "-d", "-f", "6", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


# TIMELINE, portrait: label and value on their own lines, not run together.
g = grid("timeline", "-k", "v", LSSIM_TMACH="1")
lines = g.splitlines()
assert "OPTIONS TIME MACHINE" not in g and "VIEW TIMELINE" not in g, "\n".join(lines[-16:])
assert any(" OPTIONS " in lines[i] and "TIME MACHINE" in lines[i + 1] for i in range(len(lines) - 1)), "\n".join(lines[-16:])
assert any(" NEWER " in line for line in lines) and any(" OLDER " in line for line in lines)
print("PASS TIMELINE keys are five rows")

# TAPE keeps its three tall keys.
g = grid("tape", LSSIM_TMACH="1")
assert " REPLAY " in g and "tm0001" in g, g
print("PASS TAPE keys unchanged")

# Off: the tape and the big key lead to OPTIONS > RECORDING.
g = grid("off", "-e")
assert "Nothing is being kept." in g and "tap to turn it on" in g and "Start FM" not in g, g
assert "off: tap to turn it on" in g, g
key_row = next(i - 2 for i, line in enumerate(g.splitlines()) if "off: tap to turn it on" in line)
for name, script in (("off-tap", "25:%d,~3" % key_row), ("off-w", "+w,~3")):
    g = grid(name, "-e", "-x", script)
    assert "TIME MACHINE OPTIONS" in g and "RECORDING" in g, (name, g)
print("PASS off leads to RECORDING")

# On: W still saves a clip.
g = grid("on-w", "-x", "+w,~3", LSSIM_TMACH="1")
assert "TIME MACHINE OPTIONS" not in g, g
print("PASS on, W saves")

# No events: TAPE says what lands there, in both orientations.
for name, args in (("empty", ()), ("empty-land", ("-l",))):
    g = grid(name, "-e", *args)
    assert "SUB-GHZ" in g and "DETECTOR" in g and "ADS-B" in g, g
print("PASS TAPE explains the empty event list")
