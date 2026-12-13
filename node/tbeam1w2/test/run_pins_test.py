"""Build and run the pin map host test (main/pins_core.c: roles, conflict
rules, the pins.txt parser, the app manifest section) with warnings as errors.
When the PINDEMO app has been built (sdk/napp.py build sdk/apps/pindemo), its
.napp_pins section is read back too.

    python node/tbeam1w2/test/run_pins_test.py

Uses the host gcc. The build goes to a temporary folder."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"
DEMO = HERE.parent / "sdk" / "apps" / "pindemo"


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
        exe = Path(tmp) / ("pins_test.exe" if os.name == "nt" else "pins_test")
        args = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(MAIN),
                str(MAIN / "pins_core.c"), str(HERE / "pins_test.c"), "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        run = [str(exe)]
        elf = DEMO / "build" / "PINDEMO.elf"
        if elf.exists():
            run += [str(elf), " ".join(json.loads((DEMO / "napp.json").read_text())["pins"])]
        return subprocess.run(run).returncode


if __name__ == "__main__":
    sys.exit(main())
