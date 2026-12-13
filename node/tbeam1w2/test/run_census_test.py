"""Build and run the census host test (synthetic 433.92 MHz bursts through
main/census_dsp.c) with warnings as errors.

    python node/tbeam1w2/test/run_census_test.py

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
        exe = Path(tmp) / ("census_test.exe" if os.name == "nt" else "census_test")
        args = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(MAIN),
                str(MAIN / "census_dsp.c"), str(HERE / "census_test.c"), "-lm", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    sys.exit(main())
