"""Build and run the mesh TX host test (send gate, PA latch, link drop,
queue, listen before talk, PA table and the radio command order in
main/mesh_tx.c, against a fake LR2021) with warnings as errors.

    python node/tbeam1w2/test/run_mesh_tx_test.py

Uses the host gcc. The build goes to a temporary folder."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"
LRIQ = HERE.parent / "components" / "lriq" / "include"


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
        exe = Path(tmp) / ("mesh_tx_test.exe" if os.name == "nt" else "mesh_tx_test")
        args = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(MAIN), "-I" + str(LRIQ),
                str(MAIN / "mesh_tx.c"), str(MAIN / "mesh_line.c"), str(HERE / "mesh_tx_test.c"), "-lm", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    sys.exit(main())
