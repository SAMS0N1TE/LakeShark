"""SUB-GHZ: quality-of-life checks (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/subghz-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
SUB = str(bench / "fixtures" / "cc1101-fsk-ch2-t99.sub")


def grid(name, *args):
    return subprocess.check_output([exe, "subghz", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env=base, text=True, cwd=bench)


# A refusal names the key that clears it: F during a sweep says N stops it.
for land in ([], ["-l"]):
    g = grid("refusal" + ("-land" if land else ""), *land, "-k", "4nf")
    assert "Stop SCAN before retuning (N)" in g, g
    # and N does stop it
    assert "START" in grid("refusal-n", *land, "-k", "4nfn"), "N did not stop the sweep"
print("PASS a refusal names the key that clears it")

# The player's key row lists the pulse keys it answers.
g = grid("player-land", "-l", "-r", SUB)
assert "< > pulse" in g, g
assert "#3 HIGH" in grid("player-right", "-l", "-r", SUB, "-K", "right,right")
print("PASS the player's key row lists < > for the pulse")
