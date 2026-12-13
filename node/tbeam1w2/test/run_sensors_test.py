"""Build and run the Node SENSORS and METERS host tests with GCC."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

NODE = Path(__file__).resolve().parents[1]
APP = NODE / "sdk" / "apps" / "sensors"
BENCH = NODE.parents[1] / "bench"
COMPONENTS = BENCH.parent / "components"
LR433 = COMPONENTS / "apps" / "tui" / "experiments"


def main():
    gcc = shutil.which("gcc") or shutil.which("x86_64-w64-mingw32-gcc")
    if not gcc:
        raise SystemExit("Host GCC is required")
    build = APP / "build"
    build.mkdir(exist_ok=True)
    suites = {
        "decoder recordings, noise and EV1527 PWM": [
            BENCH / "harness" / "ls_test.c", APP / "tests" / "recordings.c",
            APP / "tests" / "remotes.c", APP / "s4_dec.c",
        ],
        "app sessions and receive-only LR2021 commands": [
            *sorted(c for c in APP.glob("*.c") if c.name != "s4ui.c"), APP / "tests" / "app_session.c",
        ],
        "METERS IQ16 dwell decoder": [
            NODE / "test" / "meter_iq_test.c", NODE / "main" / "meter_iq.c", LR433 / "lr433_dec.c",
        ],
    }
    with tempfile.TemporaryDirectory(dir=build) as tmp:
        env = dict(os.environ, TMP=tmp, TEMP=tmp, TMPDIR=tmp)
        exe = Path(tmp) / ("sensors.exe" if os.name == "nt" else "sensors")
        includes = [APP, NODE / "sdk" / "include", NODE / "components" / "rid" / "include",
                    BENCH / "harness", BENCH / "tests", NODE / "main", LR433,
                    COMPONENTS / "ls_textpack" / "include"]
        for name, sources in suites.items():
            subprocess.run([gcc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                            *("-I" + str(p) for p in includes), *map(str, sources),
                            "-lm", "-o", str(exe)], env=env, check=True)
            subprocess.run([str(exe)], env=env, cwd=tmp, check=True)
            print("PASS", name, flush=True)


if __name__ == "__main__":
    main()
