"""Replay received BLE adverts through the shared classifier and WATCH core."""
import shutil
import subprocess
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
NODE = HERE.parent
MAIN = NODE / "main"

with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "watch_test.exe"
    subprocess.run([
        shutil.which("gcc") or "cc", "-std=c11", "-Wall", "-Wextra", "-Wshadow", "-Werror",
        "-I", str(MAIN), "-I", str(NODE / "components/rid/include"),
        str(HERE / "watch_test.c"), str(MAIN / "node_classify.c"),
        str(MAIN / "watch_core.c"), "-lm", "-o", str(exe),
    ], check=True)
    subprocess.run([str(exe)], check=True)
