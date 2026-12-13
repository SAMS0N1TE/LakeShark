"""Build and run the drone RF watch host tests with warnings as errors:
test/dwatch_test.c against sdk/apps/rfwatch (LakeShark's drone watch
evidence engine), then test/lr_link_test.c (LakeShark's ELRS/Crossfire
link cadence test, as is).

    python node/tbeam1w2/test/run_dwatch_test.py

Uses the host gcc. The builds go to a temporary folder."""
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMP = HERE.parent / "sdk" / "apps" / "rfwatch"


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
    flags = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(COMP), "-I" + str(HERE)]
    builds = [
        ("dwatch_test", [COMP / "dwatch.c", COMP / "lr_link_detect.c", HERE / "dwatch_test.c", HERE / "ls_test.c", HERE / "ls_test_shim.c"]),
        ("lr_link_test", [COMP / "lr_link_detect.c", HERE / "lr_link_test.c"]),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        for name, srcs in builds:
            exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
            r = subprocess.run([cc, *flags, *map(str, srcs), "-lm", "-pthread", "-o", str(exe)], capture_output=True, text=True)
            if r.returncode:
                sys.stdout.write(r.stdout + r.stderr)
                return r.returncode
            r = subprocess.run([str(exe)])
            if r.returncode:
                return r.returncode
    return 0

if __name__ == "__main__":
    sys.exit(main())
