"""Build and run the mesh line host test (frame lines, send parts, LoRa
options and airtime in main/mesh_line.c) with warnings as errors.

    python node/tbeam1w2/test/run_mesh_line_test.py

Uses the host gcc. The build goes to a temporary folder."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"


def compiler():
    for name in ("gcc", "x86_64-w64-mingw32-gcc", "cc"):
        p = shutil.which(name)
        if p:
            return p
    return None


def main():
    cc = compiler()
    if not cc:
        print("no host C compiler found")
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("mesh_line_test.exe" if os.name == "nt" else "mesh_line_test")
        args = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(MAIN),
                str(MAIN / "mesh_line.c"), str(HERE / "mesh_line_test.c"), "-lm", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    sys.exit(main())
