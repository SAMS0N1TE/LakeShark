"""Build and run the ported Remote ID decoder host test
(test/rid_test.c against components/rid) with warnings as errors.

    python node/tbeam1w2/test/run_rid_test.py

Uses the host gcc. The build goes to a temporary folder. The decoder is
LakeShark's ls_rid.c with a pthread lock on the host, and the test is
LakeShark's bench test_rid less its console checks, plus the Wi-Fi entry."""
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
COMP = HERE.parent / "components" / "rid"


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
        exe = Path(tmp) / ("rid_test.exe" if os.name == "nt" else "rid_test")
        args = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Wshadow", "-Werror",
                "-I" + str(COMP / "include"), "-I" + str(HERE),
                str(COMP / "ls_rid.c"), str(HERE / "rid_test.c"), str(HERE / "ls_test.c"), str(HERE / "ls_test_shim.c"), "-lm", "-pthread", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    sys.exit(main())
