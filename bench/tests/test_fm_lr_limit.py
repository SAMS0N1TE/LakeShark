"""RECEIVER must show the lock limit on the page with no USB radio."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

exe = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    for shape in ("-p", "-l", "--corep4x"):
        for hz in (84000000, 84600000, 84999999, 85000000):
            env = dict(os.environ, LSSIM_LORA="lr2021", LSSIM_RTL="absent", LSSIM_FM_HZ=str(hz))
            grid = subprocess.check_output([exe, "fm", "--no-tabs", shape, "-d", "-A", "500",
                                            "-f", "24", "-o", "screen.bmp"],
                                           cwd=tmp, env=env, text=True, errors="replace")
            warning = "LR2021 min 85 MHz" in grid or "LR2021: 85-2740 MHz" in grid
            assert warning == (hz < 85000000), (shape, hz, grid)
            if warning:
                assert "or a LoRa radio" not in grid
            else:
                assert "LR2021" in grid
