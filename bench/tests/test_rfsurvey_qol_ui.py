"""RF SURVEY: quality-of-life checks (lssim). Key height, the empty strip,
the RADIO picker's own rows."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/rfsurvey-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "rfsurvey", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


def below(lines, a, b):
    """b on the row under a, both inside the same key."""
    return any(a in lines[i] and b in lines[i + 1] for i in range(len(lines) - 1))


# Portrait: five-row keys, label and value each on a line of its own.
lines = grid("keys").splitlines()
assert below(lines, " RADIO ", "SX1262") and below(lines, " BAND ", "PAGERS"), "\n".join(lines[-14:])
assert not any("RADIO SX1262" in l for l in lines), "\n".join(lines[-14:])
print("PASS portrait keys are five rows")

# Landscape keeps its one row of keys.
g = grid("keys-land", "-l")
assert "START" in g and "OPTIONS" in g, g
print("PASS landscape keys unchanged")

# Before a pass the strip says what fills it; after one, the busy counts.
hint = "bars rise after a pass; tap a number for its MHz"
for land in ([], ["-l"]):
    g = grid("empty" + ("-land" if land else ""), *land)
    assert hint in g, g
g = grid("walked", LSSIM_RFS="1")
assert hint not in g and "busy " in g, g
print("PASS the empty strip explains itself")

# The RADIO picker's own rows are whole.
g = grid("radio", "-f", "6", "-x", "+r,~3")
assert "pretend TXs on a pretend walk ||" in g, g
print("PASS RADIO picker rows fit")
