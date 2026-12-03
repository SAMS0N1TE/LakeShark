"""LORA LABS: the key hint fits whole, and an uncalibrated BEARING says
where calibration is."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/labs-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "labs", "-d", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


# The hint was cut after R radio, leaving '(S setup ...' open and K
# calibrate off the row. Every group now shows, on both panels.
for panel in ([], ["--tft"]):
    g = grid("hint" + ("-tft" if panel else ""), "-l", *panel, "-k", "4")
    row = next(l for l in g.splitlines() if "F10 help" in l)
    assert "(" not in row, row
    for key in ("D direct", "M labs", "B band", "E record", "S setup", "R radio", "K calibrate", "O options"):
        assert key in row, (key, row)
print("PASS the LABS hint fits whole, K calibrate included")

# BEARING uncalibrated names the way to calibrate, both orientations.
for land in ([], ["-l"]):
    g = grid("bearing" + ("-land" if land else ""), *land, "-k", "4")
    assert "NOT CALIBRATED: OPTIONS or K" in g and "CALIBRATION REQUIRED" not in g, g
print("PASS BEARING says OPTIONS or K calibrates")
