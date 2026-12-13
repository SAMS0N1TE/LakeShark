# Run the node's SUB-GHZ path against the P4 recordings and RAW parser.
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

NODE = Path(__file__).resolve().parents[1]
ROOT = NODE.parents[1]
P4 = ROOT / "components"
BENCH = ROOT / "bench"


def main():
    cc = shutil.which("gcc") or shutil.which("cc")
    sub = P4 / "lakeshark/apps/subghz"
    rec = P4 / "lakeshark/apps/rec"
    radio = P4 / "lakeshark/radio"
    lr = P4 / "apps/tui/experiments"
    includes = [NODE / "main", sub, rec, radio, lr, P4 / "lakeshark/core",
                P4 / "ls_textpack/include", BENCH / "tests", BENCH / "shims"]
    sources = [Path(__file__).with_name("subghz_test.c"), NODE / "main/subghz_core.c",
               NODE / "main/census_dsp.c", lr / "lr433_dec.c",
               rec / "rec_ism.c", rec / "rec_fsk.c", radio / "ls_sub_fsk.c",
               sub / "subghz_file.c", sub / "subghz_pwm.c"]
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("subghz.exe" if os.name == "nt" else "subghz")
        subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wno-format-truncation", *("-I" + str(p) for p in includes),
                        *map(str, sources), "-lm", "-o", str(exe)], check=True)
        subprocess.run([str(exe)], cwd=tmp, check=True)


if __name__ == "__main__":
    main()
