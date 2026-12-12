"""Build and run the NODE core host test with warnings as errors.

    python app-sdk/apps/tbeam_node/test/run_tests.py

Uses the host gcc (CLion/MinGW on Windows). The build goes to a temporary
folder; nothing is written into the repository."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
APP = HERE.parent


def compiler():
    for name in ("gcc", "x86_64-w64-mingw32-gcc", "cc"):
        p = shutil.which(name)
        if p:
            return p
    for p in (r"C:\mingw64\bin\gcc.exe",):
        if os.path.isfile(p):
            return p
    return None


def main():
    cc = compiler()
    if not cc:
        print("no host C compiler found")
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("test_node_core.exe" if os.name == "nt" else "test_node_core")
        args = [cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Wshadow", "-Wconversion", "-Wno-sign-conversion",
                "-Werror", "-I" + str(APP), str(APP / "node_core.c"), str(HERE / "test_node_core.c"), "-lm", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return 1
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            return r.returncode
        exe = Path(tmp) / ("test_node_mesh.exe" if os.name == "nt" else "test_node_mesh")
        args = [cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Wshadow", "-Wconversion", "-Wno-sign-conversion",
                "-Werror", "-I" + str(APP), str(APP / "node_mesh.c"), str(HERE / "test_node_mesh.c"), "-lm", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return 1
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout + r.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
