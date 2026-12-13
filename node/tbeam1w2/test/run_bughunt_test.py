"""Build and run the ported BUGHUNT detection-core host test
(test/bughunt_core_test.c against components/bughunt) with warnings as errors.

    python node/tbeam1w2/test/run_bughunt_test.py

Uses the host gcc. The build goes to a temporary folder. The core is byte
-identical to LakeShark's app-sdk/apps/bughunt, so this is the same coverage
as LakeShark's bench test_bughunt_core."""
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMP = HERE.parent / "sdk" / "apps" / "bughunt"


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
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("bughunt_core_test.exe" if os.name == "nt" else "bughunt_core_test")
        args = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-Wno-format-truncation",
                "-I" + str(COMP), "-I" + str(HERE),
                str(COMP / "bh_core.c"), str(COMP / "bh_tags.c"), str(COMP / "bh_hunt.c"),
                str(COMP / "lap_dot11.c"), str(HERE / "bughunt_core_test.c"), str(HERE / "ls_test.c"), str(HERE / "ls_test_shim.c"), "-lm", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    sys.exit(main())
