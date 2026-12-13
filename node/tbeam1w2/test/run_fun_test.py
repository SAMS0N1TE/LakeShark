"""Host checks for captured positions, GPS breadcrumbs, MVT and buzzer tunes."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"

with tempfile.TemporaryDirectory() as tmp:
    binary = Path(tmp) / ("fun_test.exe" if os.name == "nt" else "fun_test")
    cc = shutil.which("gcc") or shutil.which("cc")
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(MAIN),
                    str(HERE / "fun_test.c"), str(MAIN / "node_map.c"), str(MAIN / "node_sound.c"),
                    str(MAIN / "node_map_mvt.c"),
                    "-lm", "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
