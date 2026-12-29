"""Check the shared ADS-B submenu BACK face with raw finger taps in lssim."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def check_layout(sim, folder, flags):
    env = {key: value for key, value in os.environ.items() if not key.startswith("LSSIM_")}
    env.update(LSSIM_LAYOUT="1", LSSIM_RECEIVER="1", LSSIM_TOUCH_TRACE="1")

    def run(route):
        log = subprocess.check_output(
            [sim, "adsb", *flags, "--no-tabs", "-f", "6", "-o", "adsb.bmp", "-x", route],
            env=env, cwd=folder, text=True, timeout=20,
        )
        grid, *frame = log.rsplit("layout-frame ", 1)[1].splitlines()
        keys = [json.loads(line[11:]) for line in frame if line.startswith("layout-key ")]
        entries = [line for line in frame if line.startswith("layout-entry ")]
        return tuple(map(int, grid.split(",")[:4])), keys, entries, log

    root = "+o,~4"
    (ox, oy, cw, ch), keys, parent, _ = run(root)
    voice = [key["box"] for key in keys if key["kind"] == "sheet"][1]
    vx, vy, vw, vh = voice
    route = f"{root},{(vx+vw//2-ox)//cw}:{(vy+vh//2-oy)//ch},~4"
    _, keys, child, _ = run(route)
    assert child and child != parent, flags
    x, y, w, h = next(key["box"] for key in keys if key["kind"] == "navigation")
    cx, cy = x+w//2, y+h//2

    def tap(gesture, expected):
        _, _, entries, log = run(f"{route},`p{gesture},~4")
        assert "app tap:" in log, (flags, gesture, "tap did not reach the picker")
        assert entries == expected, (flags, gesture, "wrong picker after tap")

    # The reported M5 gap is still within the BACK key's logical cell.
    if flags == ("--corep4x",):
        assert route == "+o,~4,17:21,~4", route
        tap("58:400", child)

    # The trace insets each side by four pixels. The continuous rules are
    # three pixels from the centres of the first and last cells.
    top = y-4+ch//2-3
    bottom = top+((h+8)//ch-1)*ch+6
    for inside, outside in ((top, top-1), (bottom, bottom+1)):
        tap(f"{cx}:{inside}", parent)
        tap(f"{cx}:{outside}", child)
        tap(f"{cx}:{outside}>{cx}:{inside}", child)
        tap(f"{cx}:{inside}>{cx}:{outside}", child)

    # With fractional edge cells, reject the unpainted pixels within them.
    for edge, blank in ((x, x-1), (x+w-1, x+w)):
        if (edge-ox)//cw == (blank-ox)//cw:
            tap(f"{edge}:{cy}", parent)
            tap(f"{blank}:{cy}", child)
            tap(f"{blank}:{cy}>{edge}:{cy}", child)
            tap(f"{edge}:{cy}>{blank}:{cy}", child)
    print("PASS", " ".join(flags) or "T-Display upright")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("sim", type=Path)
    parser.add_argument("tall", type=Path, nargs="?")
    parser.add_argument("--build", choices=("square", "tall"))
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        if args.build != "tall":
            check_layout(args.sim.resolve(), folder, ("--corep4x",))
        if args.build != "square":
            for layout in ((), ("-l",), ("--tft",), ("--tft", "-l")):
                check_layout((args.tall or args.sim).resolve(), folder, layout)
