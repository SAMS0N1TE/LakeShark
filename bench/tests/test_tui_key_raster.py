"""Compare native key-face frames from two CartoCore-enabled simulators."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


LAYOUTS = {
    "tdp-portrait": (),
    "tdp-cw": ("-l",),
    "tdp-ccw": ("--ccw",),
    "tft-portrait": ("--tft",),
    "tft-cw": ("--tft", "-l"),
    "tft-ccw": ("--tft", "--ccw"),
    "tab5-portrait": ("--tab5", "-p"),
    "tab5-cw": ("--tab5",),
    "tab5-ccw": ("--tab5", "--ccw"),
    "corep4x": ("--corep4x",),
}


def capture(exe, cwd, flags, daylight):
    cwd.mkdir()
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(("LSSIM_", "LAPSIM"))}
    env.update(LSSIM_CLOCK="--:--", LSSIM_LAYOUT="1", LSSIM_ROWS_AUDIT="1",
               LSSIM_CAPTURE_FRAMES=str(cwd), TEMP=str(cwd), TMP=str(cwd))
    args = [exe, "map", "-e", "--no-tabs", "-A", "20", "-f", "2", *flags,
            "-x", "+o,~4,@pgdn,~3,@esc,~4,+o,~4", "-o", "final.bmp"]
    if daylight:
        args.append("-D")
    result = subprocess.run(args, cwd=cwd, env=env, capture_output=True,
                            text=True, errors="replace", check=True, timeout=45)
    trace = "\n".join(line for line in result.stdout.splitlines() if line.startswith("layout-"))
    if "layout-menu keys " not in trace:
        raise AssertionError(f"MAP options did not open for {flags}")
    paths = sorted(cwd.glob("[0-9][0-9][0-9][0-9].bmp"))
    if len(paths) < 10 or paths[0].read_bytes() == paths[-1].read_bytes():
        raise AssertionError(f"No captured tray transitions for {flags}")
    return trace, paths + [cwd / "final.bmp"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=lambda path: Path(path).resolve())
    parser.add_argument("after", type=lambda path: Path(path).resolve())
    parser.add_argument("output", type=lambda path: Path(path).resolve())
    parser.add_argument("--pictures", type=lambda path: Path(path).resolve())
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)

    cases = [(name, flags, False) for name, flags in LAYOUTS.items()]
    for name in ("tdp-portrait", "tdp-ccw"):
        cases.append((name + "-daylight", LAYOUTS[name], True))
        for font in (1, 2, 3, 4):
            cases.append((f"{name}-font-{font}", (*LAYOUTS[name], "-F", str(font)), False))

    total = 0
    for name, flags, daylight in cases:
        with TemporaryDirectory(dir=args.output) as work:
            root = Path(work)
            before_trace, before = capture(args.before, root / "before", flags, daylight)
            after_trace, after = capture(args.after, root / "after", flags, daylight)
            if before_trace != after_trace or len(before) != len(after):
                raise AssertionError(f"{name} changed layout or frame count")
            for expected, actual in zip(before, after):
                if expected.name != actual.name or expected.read_bytes() != actual.read_bytes():
                    raise AssertionError(f"{name} differs at frame {expected.stem}")
            total += len(before)
            if args.pictures:
                target = args.pictures / name
                target.mkdir(parents=True, exist_ok=True)
                for side, trace, files in (("before", before_trace, before), ("after", after_trace, after)):
                    shutil.copyfile(files[-1], target / f"{side}.bmp")
                    (target / f"{side}.txt").write_text(trace + "\n", encoding="utf-8")
    print(f"{total} byte-identical native frames across {len(cases)} layout, font and theme cases")


if __name__ == "__main__":
    main()
