"""Exercise the real settings tray in lssim. The host speech sink is silent."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from PIL import Image


SIM = Path(sys.argv[1]).resolve()
# Flags, optional glass size, SOUND and VOICE taps, first key centre.
CASES = [
    ([], None, "38:33,~3,38:34", 8, 43),
    (["-l"], None, "72:8,~3,80:22", 22, 19),
    (["--ccw"], None, "72:8,~3,80:22", 22, 19),
    (["--tft"], None, "38:33,~3,38:40", 8, 42),
    (["--tft", "-l"], None, "90:5,~3,80:22", 22, 19),
    (["--tft", "--ccw"], None, "90:5,~3,80:22", 22, 19),
    (["--tab5", "-p"], None, "38:33,~3,38:34", 8, 46),
    (["--tab5"], None, "72:8,~3,80:22", 22, 25),
    (["--tab5", "--ccw"], None, "72:8,~3,80:22", 22, 25),
    (["--corep4x"], None, "22:5,~3,22:22", 7, 16),
    ([], "540x1200", "38:33,~3,38:34", 8, 42),
    ([], "1200x540", "72:8,~3,80:22", 22, 19),
]


def check(image, text):
    frame = text.rsplit("layout-frame ", 1)[-1]
    keys = [json.loads(s[11:]) for s in frame.splitlines() if s.startswith("layout-key ")]
    halves = [k for k in keys if k["kind"] == "pager"]
    keys = [k for k in keys if k["kind"] == "tray"]
    if halves:
        prev, nxt = [k["box"] for k in halves]
        assert prev[2:] == nxt[2:] and prev[2]>=48
        assert nxt[0]-prev[0]-prev[2] == 10 and nxt[1] == prev[1]
        assert prev[0] == keys[0]["box"][0] and nxt[0]+nxt[2] == sum(keys[0]["box"][::2])
        assert keys[6]["box"][0]-nxt[0]-nxt[2] == 10
        for half in halves:
            x,y,w,h=half["box"]
            u,v,a,b=half["labels"][0]
            assert abs(2*u+a-2*x-w)<=1 and min(u-x,x+w-u-a)>=5
            assert image.crop((u,v,u+a,v+b)).convert("L").getextrema()[1]>60
        keys.insert(6,dict(box=[*prev[:2],2*prev[2]+10,prev[3]],labels=[]))
    assert len(keys) == 9, (image.size, keys)
    boxes = [k["box"] for k in keys]
    assert boxes[0][1] >= image.height//2
    for i, (x, y, w, h) in enumerate(boxes):
        assert h >= (48 if image.width == image.height else 44)
        assert (x, w) == (boxes[i%3][0], boxes[i%3][2])
        if i % 3:
            assert x - sum(boxes[i-1][::2]) == 10
        else:
            right = boxes[i+2]
            assert x + right[0] + right[2] == image.width and w == right[2]
        if i >= 3:
            assert y - boxes[i-3][1] - h >= 8
        # Read the actual ink and background independently of the trace.
        for u, v, a, b in keys[i]["labels"]:
            assert abs(2*u+a-2*x-w) <= 1 and min(u-x, x+w-u-a) >= 5
            face = image.crop((u, v, u+a, v+b)).convert("L")
            assert face.getextrema()[0] == 0 and face.getextrema()[1] > 60
            ink = face.point(lambda p: 255 if p > 60 else 0).getbbox()
            assert ink and abs(ink[0]+ink[2]-a) <= 5, (boxes[i], ink)
    assert boxes[6][1]-boxes[3][1] == boxes[3][1]-boxes[0][1]
    return boxes[0][2:]


def run(folder, flags, glass, sequence, voices="cockpit,robot,emergency,male"):
    env = dict(os.environ, LSSIM_LAYOUT="1", LSSIM_SPEECH="1", LSSIM_VOICES=voices, LSSIM_VOICE="cockpit",
               SDL_AUDIODRIVER="dummy")
    for key in ("LSSIM_GRID", "LSSIM_GLASS"):
        env.pop(key, None)
    if glass:
        env["LSSIM_GLASS"] = glass
    bmp = Path(folder) / "tray.bmp"
    args = [str(SIM), "set", "--no-tabs", *flags, "-x", sequence + ",~3", "-o", str(bmp), "-d"]
    p = subprocess.run(args, cwd=folder, env=env, capture_output=True, text=True,
                       errors="replace", timeout=20, check=True)
    with Image.open(bmp) as raw:
        image = raw.convert("RGB")
    if image.height > image.width and ("-l" in flags or "--ccw" in flags or flags == ["--tab5"]):
        image = image.transpose(Image.Transpose.ROTATE_90 if "--ccw" in flags
                                else Image.Transpose.ROTATE_270)
    return image, p.stdout + p.stderr


with tempfile.TemporaryDirectory() as folder:
    for flags, glass, seq, x, y in CASES:
        def draw(extra="", **kw):
            return run(folder, flags, glass, seq + extra, **kw)

        sound, closed = run(folder, flags, glass, seq.split(",~3")[0])
        assert "cockpit 100%" in closed and "=VOICE " not in closed
        # Measure the actual Sound pane. Sideways it shares the screen with
        # the status panel, and the TFT camera shortens its right edge.
        cols, rows = map(int, re.search(r"(\d+)x(\d+) cells", closed).groups())
        ox, oy = (sound.width - cols*10)//2, (sound.height - rows*17)//2
        frame = closed.rsplit("layout-frame ", 1)[-1]
        traced = [json.loads(s[11:]) for s in frame.splitlines() if s.startswith("layout-key ")]
        edges = None
        for label, count in [("Boot sound", 3), ("Notify sound", 5), ("Alert sound", 2), ("Voice", 1)]:
            line = next(s for s in closed.splitlines() if "+ " + label + " " in s)
            y0 = oy + (int(line[:3])+1)*17
            keys = [k for k in traced if k["kind"] == "setting" and y0 <= k["box"][1] < y0+17]
            assert len(keys) == count, (flags, label, keys)
            boxes = [k["box"] for k in keys]
            extent = boxes[0][0], boxes[-1][0] + boxes[-1][2]
            if edges is None:
                edges = extent
            assert sum(edges) == sum(extent) and abs(edges[0]-extent[0]) < 5, (flags, edges, extent)
            widths = [b[2] for b in boxes]
            assert len(set(widths)) == 1, widths
            assert all(c[0]-b[0]-b[2] == 10 for b,c in zip(boxes,boxes[1:])), boxes
            for k in keys:
                u,v,a,b = k["labels"][0]
                ink = sound.crop((u,v,u+a,v+b)).convert("L")
                assert ink.getextrema()[0] == 0 and ink.getextrema()[1] > 60, (flags,label,k)
        image, text = draw()
        size = check(image, text)
        choose = f",~3,{x}:{y}"
        image, text = draw(choose)
        assert check(image, text) == size
        assert "PREV" in text and "NEXT" in text and '"pager"' in text
        assert "EMERGENCY" in text and "STOP" in text.replace(" ", "")
        mid = int(re.search(r"(\d+)x\d+ cells", text)[1]) // 2
        pitch = 10 if y > 30 else 6 if "--tab5" in flags else 4
        for col, label in [(x, "GPS FIX"), (mid, "NEW"), (2*mid-x, "READ OUT")]:
            _, menu = draw(f",~3,{col}:{y+2*pitch}")
            assert label in menu, (flags, label)
            if col == mid:
                assert "ADS-B" in menu and "LOST" in menu and "POSITION" in menu, flags
        _, drag = draw(choose + f",~3,S{x}:{y}>{2*mid-x}:{y}")
        assert "GLITCH" in drag and "BUILT IN 1/2" in drag and "cockpit 100%" in drag
        names, ids = draw(choose + ",@pgdn",voices="north-tower-1234,north-tower-1235,emergency,male")
        check(names,ids)
        assert re.search(r"1 NORTH\S*1234.*2 NORTH\S*1235",ids), ids
        _, long = draw(choose + f",~3,{mid}:{y}", voices="cockpit,west-operator-12,emergency,male")
        assert "west-operator-12 100%" in long and "CARD 2/2" in long
        assert "CARD  2 " not in long and "WEST-OPERATOR-12" in long
        _, close = draw(choose + f",~3,{mid}:{y+2*pitch}")
        assert "cockpit 100%" in close and "=VOICE " not in close
        _, changed = draw(choose + f",~3,{mid}:{y}")
        assert re.search(r"=VOICE +ROBOT ", changed)
        prev = f",~3,{x//2}:{y+2*pitch}"
        _, old = draw(choose + prev)
        _, new = draw(choose + prev + f",~3,{x+x//2}:{y+2*pitch}")
        assert "EMERGENCY" in new
        assert "GLITCH" in old
        _, missing = draw(choose, voices="")
        assert "MISSING" in missing and "GLITCH" in missing
        _, back = draw(choose + f",~3,{2*mid-x}:{y+2*pitch}")
        assert "TTS" in back and "EMERGENCY" not in back
        _, returned = draw(choose + f",~3,{2*mid-x}:{y+2*pitch},~3,{2*mid-x}:{y}")
        assert "cockpit 100%" in returned and "=VOICE " not in returned
        print(image.size, "centred keys", size, "OK")
