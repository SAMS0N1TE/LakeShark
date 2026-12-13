"""Run the Node POCSAG native-stream test with host GCC and the bench generator."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


NODE = Path(__file__).resolve().parents[1]
APP = NODE / "sdk" / "apps" / "pocsag"
BENCH = NODE.parents[1] / "bench"


def main():
    gcc = shutil.which("gcc") or shutil.which("x86_64-w64-mingw32-gcc")
    if not gcc:
        raise SystemExit("Host GCC is required")
    build = APP / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        exe = Path(tmp) / ("test.exe" if os.name == "nt" else "test")
        env = dict(os.environ, TMPDIR=tmp, TEMP=tmp, TMP=tmp)
        common = [
            gcc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", str(APP), "-I", str(NODE / "sdk" / "include"),
            "-I", str(NODE / "components" / "rid" / "include"),
            "-I", str(BENCH / "fixtures"), "-I", str(BENCH / "harness"),
            str(APP / "pg_dec.c"), str(BENCH / "fixtures" / "pocsag_gen.c"),
        ]
        for test, sources in [
            ("native_stream.c", ["pg_lr.c"]),
            ("app_session.c", ["pocsag.c"]),
        ]:
            subprocess.run([*common, str(APP / "tests" / test),
                            *(str(APP / src) for src in sources), "-o", str(exe)],
                           check=True, env=env)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
