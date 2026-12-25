"""REC (SUB-GHZ's recorder and player): quality-of-life checks (lssim)."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/rec-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
SUB = str(bench / "fixtures" / "cc1101-fsk-ch2-t99.sub")


def grid(name, *args):
    return subprocess.check_output([exe, "subghz", "-d", "-r", SUB, *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True, cwd=bench)


# The page does not write the keys any more; they still step through the pulses,
# there and back, and the page says which one is marked.
def pulse(name, *args):
    g = grid(name, *args)
    found = re.findall(r"#(\d+) (ON|OFF)\b", g)
    assert len(found) == 1, (found, g)
    return found[0]


for tag, land in (("", []), ("-land", ["-l"])):
    assert pulse("player" + tag, *land) == ("1", "ON")
    assert pulse("player-right" + tag, *land, "-K", "right,right") == ("3", "ON")
    assert pulse("player-left" + tag, *land, "-K", "right,right,left") == ("2", "OFF")
print("PASS LEFT and RIGHT step through the pulses in both orientations")
