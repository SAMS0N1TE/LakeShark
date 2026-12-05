"""REC (SUB-GHZ's recorder and player): quality-of-life checks (lssim)."""
import os
from pathlib import Path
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


# The player says LEFT/RIGHT moves the selected pulse, and it does.
for land in ([], ["-l"]):
    g = grid("player" + ("-land" if land else ""), *land)
    assert "Yellow = selected pulse; LEFT/RIGHT moves it" in g, g
    assert "#1 HIGH" in g, g
    assert "#3 HIGH" in grid("player-right", *land, "-K", "right,right")
print("PASS the player names the keys that move the pulse")
