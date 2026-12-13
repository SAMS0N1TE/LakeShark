"""Render an SD app's screens on the PC: the app's sources, the node's drawing
code, ui_host/app_host.c (the SDK's stand-ins) and ui_host/scenes/<app>.c.

    python node/tbeam1w2/ui_host/app_render.py <app dir name> [outdir]

PNG per still (4x, crisp), GIF per run (NAME_000.fb ...). Needs a host gcc and Pillow."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

from PIL import Image

HERE = Path(__file__).resolve().parent
NODE = HERE.parent
MAIN = NODE / "main"
W, H = 128, 64
S = int(os.environ.get("UI_SCALE", "4"))
ON, OFF = (205, 232, 255), (6, 8, 12)


def frame_png(raw):
    img = Image.new("RGB", (W, H), OFF)
    px = img.load()
    for p in range(8):
        for x in range(W):
            b = raw[p * W + x]
            for r in range(8):
                if b >> r & 1:
                    px[x, p * 8 + r] = ON
    return img.resize((W * S, H * S), Image.NEAREST)


def main():
    app = sys.argv[1]
    out = Path(sys.argv[2]) if len(sys.argv) > 2 else HERE / "out" / app
    out.mkdir(parents=True, exist_ok=True)
    src = NODE / "sdk" / "apps" / app
    cc = shutil.which("gcc") or shutil.which("cc")
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("app_host.exe" if os.name == "nt" else "app_host")
        # the app's files with napp.h; the node's with its own headers
        objs = []
        common = ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-DNAPP_HOST=1", "-DNAPP_BUILD=1"]
        for c in sorted(src.glob("*.c")) + [HERE / "scenes" / (app + ".c")]:
            o = Path(tmp) / (c.stem + ("_scene.o" if c.parent.name == "scenes" else "_app.o"))
            r = subprocess.run([cc, *common, "-I" + str(NODE / "sdk" / "include"), "-I" + str(src), "-I" + str(HERE),
                                "-I" + str(NODE / "components" / "rid" / "include"), "-c", str(c), "-o", str(o)], capture_output=True, text=True)
            if r.returncode:
                sys.stdout.write(r.stdout + r.stderr)
                return r.returncode
            objs.append(str(o))
        args = [cc, *common, "-I" + str(MAIN), "-I" + str(HERE), "-I" + str(NODE / "sdk" / "include"), str(MAIN / "node_ui_draw.c"), str(MAIN / "node_cfg.c"),
                str(HERE / "app_host.c"), str(NODE / "components" / "rid" / "ls_rid.c"), "-I" + str(NODE / "components" / "rid" / "include"),
                *objs, "-lm", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        raw = Path(tmp) / "fb"
        raw.mkdir()
        r = subprocess.run([str(exe), str(raw)], capture_output=True, text=True)
        sys.stdout.write(r.stdout[-3000:])
        if r.returncode:
            sys.stdout.write(r.stderr)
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
            frames[0].save(out / (name + ".gif"), save_all=True, append_images=frames[1:], duration=33, loop=0)
    print("wrote", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
