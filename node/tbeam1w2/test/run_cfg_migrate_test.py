"""Build and run the UI config migration test (test/cfg_migrate_test.c): a
fw 0.5.0 (v3) config read into v4 keeps every setting and puts BUG HUNT after
WARDRIVE. node_cfg.c alone, warnings as errors.

    python node/tbeam1w2/test/run_cfg_migrate_test.py"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"


def main():
    cc = shutil.which("gcc") or shutil.which("cc")
    if not cc:
        print("no host C compiler found")
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("cfg_migrate_test.exe" if os.name == "nt" else "cfg_migrate_test")
        args = [cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(MAIN),
                str(MAIN / "node_cfg.c"), str(HERE / "cfg_migrate_test.c"), "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write(r.stdout + r.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
