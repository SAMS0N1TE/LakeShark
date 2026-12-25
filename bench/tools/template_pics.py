"""The start page's pictures: each template made, run and looked at in the simulator.

    python bench/tools/template_pics.py [NAME ...]        (default: those without one)

Needs Pillow and the simulator.
"""
import shutil
import sys
import tempfile
from pathlib import Path

from PIL import Image

SDK = Path(__file__).resolve().parents[2] / "app-sdk"
sys.path.insert(0, str(SDK))
sys.path.insert(1, str(SDK / "tests"))
import lsdk  # noqa: E402
import test_templates  # noqa: E402

OUT = SDK / "studio/web/templates"
STEPS = {"service": "20:page=TEST FROM THE LAKE;40:aprs=WX 72F;60:page=THIS IS A TEST;80:page=ANOTHER TEST;100:ais=SOG 7.2;120:page=TEST AGAIN",
         "cells": "60:key=@down", "blank": "10:key=h;60:key=h;100:key=h;500:key=h;700:key=h", "sky": "2:gps=10.0,20.0",
         "web": "20:dialogpick=1", "map": "5:gps=40.7549,-73.9840;40:tap=150,430;70:tap=420,500;100:tap=390,760"}
FRAMES = {"blank": 760, "catch": 240}
NAMES = {"3d": "scene", "blank": "hello", "cells": "towers2"}
TOP = {"biome": 180, "3d": 296, "flight3d": 646, "web": 745, "map": 380}                # where its best part starts; under the board's bar for the rest
lsdk.SHAPES['tall'] = []                       # these rows, and STEPS, count from under the HOME, MESH, RADIOS, SET row


def main():
    want = sys.argv[1:] or [t for t in lsdk.TEMPLATE_INFO if not (OUT / (t + ".png")).exists()]
    tmp = Path(tempfile.mkdtemp(prefix="tplpics-"))
    try:
        for t in want:
            app = lsdk.new_app(NAMES.get(t, t), t, tmp)
            built = lsdk.sim_build(app, quick=True)
            if not built.ok:
                raise SystemExit(built.output)
            if t == "catch":
                test_templates.keep_signal(app, test_templates.signal())
            im = Image.open(Path(lsdk.sim_frames(app, FRAMES.get(t, 150), "tall", script=STEPS.get(t),
                                                 air="room.cu8" if t == "catch" else None)) / "last.png").convert("RGB")
            top = TOP.get(t, 126)
            im = im.crop((14, top, 554, top + 450))
            px = im.load()
            for y in range(im.height):                           # the simulator's no-picture colour
                for x in range(im.width):
                    if px[x, y][0] > 190 and px[x, y][1] < 10 and px[x, y][2] > 150:
                        px[x, y] = (0, 0, 0)
            im.resize((270, 225), Image.LANCZOS).quantize(64).save(OUT / (t + ".png"), optimize=True)
            print(t, (OUT / (t + ".png")).stat().st_size, "bytes")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
