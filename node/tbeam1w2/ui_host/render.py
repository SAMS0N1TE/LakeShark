"""Build ui_host.c with the node UI sources, run it, and turn its frames into PNGs
(4x, an OLED look) and GIFs for the animated runs.

    python node/tbeam1w2/ui_host/render.py [outdir] [--tiles local.pmtiles]

Needs a host gcc and Pillow."""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"
COMPONENTS = HERE.parents[2] / "components"
PMTILES = COMPONENTS / "pmtiles"
W, H = 128, 64
S = int(os.environ.get("UI_SCALE", "4"))
ON, OFF = (205, 232, 255), (6, 8, 12)


def frame_png(raw):
    img = Image.new("RGB", (W * S, H * S), OFF)
    d = ImageDraw.Draw(img)
    for p in range(8):
        for x in range(W):
            b = raw[p * W + x]
            for r in range(8):
                if b >> r & 1:
                    y = p * 8 + r
                    d.rectangle([x * S, y * S, x * S + S - 1, y * S + S - 1], fill=ON)
    return img


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path, nargs="?", default=HERE / "out")
    parser.add_argument("--tiles", type=Path,
                        default=HERE.parents[2] / "bench/fixtures/carto/franklin_z12.pmtiles")
    opts = parser.parse_args()
    out = opts.out
    out.mkdir(parents=True, exist_ok=True)
    cc = shutil.which("gcc") or shutil.which("cc")
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("ui_host.exe" if os.name == "nt" else "ui_host")
        args = [cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(MAIN),
                str(MAIN / "node_ui.c"), str(MAIN / "node_ui_draw.c"), str(MAIN / "node_ui_apps.c"), str(MAIN / "node_ui_dr.c"), str(MAIN / "node_cfg.c"), str(MAIN / "pins_core.c"),
                str(MAIN / "node_ui_receive.c"), str(MAIN / "node_ui_watch.c"),
                str(MAIN / "node_map.c"), str(MAIN / "node_ui_map.c"), str(MAIN / "node_sound.c"),
                str(MAIN / "node_map_tiles.c"), str(MAIN / "node_map_mvt.c"),
                "-I" + str(PMTILES / "compat"), "-I" + str(PMTILES / "upstream"),
                str(PMTILES / "upstream" / "zeromesh_pmtiles.c"),
                str(MAIN / "node_classify.c"), str(MAIN / "watch_core.c"),
                str(COMPONENTS / "apps" / "tui" / "ls_meters.c"),
                str(COMPONENTS / "apps" / "tui" / "experiments" / "lr433_dec.c"),
                "-I" + str(COMPONENTS / "ls_textpack" / "include"),
                str(HERE.parent / "components" / "rid" / "ls_rid.c"), "-I" + str(HERE.parent / "components" / "rid" / "include"),
                str(HERE / "ui_host.c"), "-lm", "-pthread", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        raw = Path(tmp) / "fb"
        raw.mkdir()
        env = dict(os.environ, NODE_MAP_TILES=str(opts.tiles.resolve()))
        r = subprocess.run([str(exe), str(raw)], capture_output=True, text=True, env=env)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        runs = defaultdict(list)
        for f in sorted(raw.glob("*.fb")):
            img = frame_png(f.read_bytes())
            m = re.match(r"(.+)_(\d{3})$", f.stem)
            if m:
                runs[m.group(1)].append(img)
            else:
                img.save(out / (f.stem + ".png"))
        for name, frames in runs.items():
            frames[0].save(out / (name + ".gif"), save_all=True, append_images=frames[1:], duration=66, loop=0)
            frames[len(frames) // 3].save(out / (name + ".png"))
    print("wrote", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
