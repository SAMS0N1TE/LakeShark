"""Raw glass paths. Run with the square lssim and a -DLSSIM_SWIPE=ON build."""
from pathlib import Path
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
from collections import namedtuple

Sample = namedtuple("Sample", "i tap sheet open depth height bottom first pages gain active boundary picker")
tmp = tempfile.TemporaryDirectory()
root = Path(tmp.name)
sim = Path(sys.argv[1]).resolve()
shape = ["--corep4x"]
app = "fm"
page = "3"
rng = random.Random(536)


def stroke(x, y, dx=0, dy=0, frames=4, *, pause=250000, end=0, rest=0, noise=3):
    pts = []
    for i in range(rest + frames + 1):
        f = max(0, i-rest)/frames
        def jitter():
            return rng.randint(-noise, noise) if 0 < i < frames+rest else 0
        pts.append((16667 if i else pause, round(x+dx*f)+jitter(), round(y+dy*f)+jitter(), 1))
    if end == 2:
        pts.append((16667, x+dx, y+dy, 2))
        end = 0
    return pts + [(16667, x+dx, y+dy, end)]


def run(points, pictures=None, warm=4, cells=False, map_frames=False):
    path = root / "path"
    path.write_text("".join("%d %d %d %d\n" % p for p in points))
    env = {k:v for k,v in os.environ.items() if not k.startswith("LSSIM_")}
    env.update(LSSIM_RECEIVER="1", LSSIM_FINGERS=str(path))
    if pictures:
        env["LSSIM_PULL"] = str(pictures)
    if cells:
        env["LSSIM_CELLS_OUT"] = str(root / "cells.bin")
    if map_frames:
        env["LSSIM_MAP_FRAMES"] = "1"
    args = [sim, app, *shape, "--no-tabs", "-A", "77", "-f", str(warm), "-o", root/"end.bmp"]
    if page:
        args.extend(["-k", page])
    out = subprocess.check_output(args, text=True, env=env, cwd=root, timeout=150)
    samples = [Sample(*map(int,line.split()[1:])) for line in out.splitlines() if line.startswith("sample ")]
    assert len(samples) == len(points), out[-1200:]
    return samples, out


def glass(out):
    return tuple(map(int, re.search(r"glass (.*)", out)[1].split()))


def recorded_pulls():
    initial, out = run([(16667, 50, 100, 0)])
    w, h, _, ch, _, oy = glass(out)
    bottom = initial[0].bottom
    assert initial[0].height and bottom and h >= 480, (app, shape)
    bar_top = h - 8
    assert oy + bottom * ch <= h, (app, shape, glass(out), bottom)
    extent = initial[0].height * ch

    # Native coordinates and turning points from retry19.py, active19.py,
    # real.py and reverse.py. Each line segment keeps the same contact down.
    traces = {
        "map": [(1201, (0, 280), 25), (1226, (0, 252), 32), (1201, (0, 125, 54, 165), 25),
                (1202, (0, 89, 65, 88, 66, 102), 25)],
        "adsb": [(1201, (0, 70, 14, 82), 25), (1226, (0, 58, 12, 109), 25),
                 (1202, (0, 200), 12), (1202, (0, 34, 10, 33, 11, 47), 25)],
        "fm": [(461, (0, 123), 38), (461, (0, 46), 4), (461, (0, 57, 32, 67, 38, 82), 25)],
    }[app]
    paths, checks = [], []

    def add(points, should_open):
        start = len(paths)
        paths.extend(points)
        checks.append((start, len(paths), should_open))

    for i in range(100):
        native_y, turns, steps = traces[i % len(traces)]
        x = (w // 2, 11, w - 12)[(i // len(traces)) % 3]
        y = native_y if i < len(traces) else (bar_top - 32, bar_top, h - 1)[i % 3]
        drag = [(250000, x, y, 1)]
        for a, b in zip(turns, turns[1:]):
            # Keep every sample on each exact replay. Subsequent landings
            # use fewer UI frames at the same times along the same segments.
            frames = steps if i < len(traces) else 4
            drag.extend((11000 * (steps * j // frames - steps * (j - 1) // frames),
                         x, y - a - int((b - a) * j / frames), 1) for j in range(1, frames + 1))
            if len(turns) > 2:
                drag.append((55000, x, y - b, 1))
        drag.append((11000, x, y - turns[-1], 0))
        add(drag, True)
        # Close from inside the resting tray for a fresh next touchdown.
        close_y = h - extent + ch
        add(stroke(w // 2, close_y, dy=min(extent, h - 1 - close_y), noise=0), False)

    for i in range(100):
        x = w // 2 + i % 13 - 6
        y = bar_top - 33 - i % 7
        points = stroke(x, y, dx=(i % 3 - 1) * 35, dy=-max(90, extent // 2), noise=0)
        if i % 2:
            # Dip onto the bars, then turn up across the map.
            points.insert(1, (16667, x + 7, h - 2, 1))
        add(points, False)

    samples, trace = run(paths, map_frames=app == "map")
    for start, end, should_open in checks:
        group = samples[start:end]
        assert not any(s.sheet or s.picker for s in group), (app, paths[start], group[-1])
        assert bool(group[-1].open) == should_open, (app, paths[start], group[-1], should_open)
        assert should_open or not any(s.open for s in group[1:]) or group[0].open, (app, paths[start])
    if app == "map":
        assert any(int(flags) & 1 for flags in re.findall(r"^mf .* fl=(\d+) ", trace, re.M)), "MAP did not pan"
    print(f"{app.upper()} {w}x{h} 100/100 pulls, 0/100 pan opens", flush=True)


def rest_hem(layout, pictures):
    initial, out = run([(33333, 50, 100, 0)])
    w, h, _, ch, _, oy = map(int, re.search(r"glass (.*)", out)[1].split())
    b = initial[0]
    row = b.bottom - 1 - b.height
    x, y = w // 2, oy + (b.bottom - 1) * ch + ch // 2
    # Release halfway up so there is still visible travel while settling.
    pull = stroke(x, y, 0, -(b.height * ch // 2), 10, noise=0)
    samples, out = run(pull + [(33333, x, pull[-1][2], 0)] * 7, warm=20, cells=True)
    released, rest = samples[len(pull) - 1], samples[-1]
    assert released.open and released.depth < rest.depth == b.height, (app, layout, samples)
    assert not rest.sheet and not rest.picker, rest
    if app != "map":
        assert {s.boundary for s in samples[len(pull) - 1:]} == {row}, (app, layout, samples)

    cols, rows = map(int, re.search(r" (\d+)x(\d+) cells", out).groups())
    grid = list(struct.iter_unpack("<hBB", (root / "cells.bin").read_bytes()))
    assert len(grid) == cols * rows
    for col, (glyph, _, face) in enumerate(grid[row * cols:(row + 1) * cols]):
        # The map's terrain and the receiver's key outlines are graphics.
        byte = glyph & 0xff
        pixel_cell = -128 <= glyph <= 255 and (byte in (0x90, 0x91, 0x92, 0x93, 0xb0) or byte >= 0xc0)
        braille = 0x2800 <= glyph <= 0x28ff
        border = face & 0x80 and (face & 0x0c) != 0x0c and glyph in (61, 43, 45, 124)
        assert glyph in (0, 32) or pixel_cell or braille or border, (app, layout, row, col, glyph, face)

    if pictures:
        from PIL import Image
        pictures.mkdir(parents=True, exist_ok=True)
        with Image.open(root / "end.bmp") as bmp:
            image = bmp if bmp.size == (w, h) else bmp.transpose(Image.Transpose.ROTATE_270)
            image.save(pictures / f"{layout}-{app}-open.png")
    print("PASS", layout, app, "calm hem row", row, "pages", rest.pages)


def failures():
    pull = stroke(237, 460, 0, -152, 18)
    tests = {
        "A gain down": (pull+stroke(161,355,3,83,10), lambda s: not s[-1].open),
        "B gain sideways": (pull+stroke(205,363,-95,1,12), lambda s: s[-1].first and s[-1].gain == s[len(pull)-1].gain),
        "B gain tap": (pull+stroke(92,365), lambda s: s[-1].gain == s[len(pull)-1].gain),
        "C short closed": (stroke(70,427,0,-13,8),lambda s: not s[-1].tap),
        "C short open": (pull+stroke(403,357,1,13,7),lambda s: not s[-1].tap),
        "D flick": (stroke(231,461,0,-26,2),lambda s: s[-1].open),
        "D quarter": (stroke(231,461,1,-37,12),lambda s: s[-1].open),
        "D handle": (stroke(231,461),lambda s: s[-1].open),
        "D picture": (pull+stroke(168,205),lambda s: not s[-1].open),
        "E live layout": (pull,lambda s: len(set(p.boundary for p in s[:-1]))==1),
        "lost": (stroke(234,460,0,-77,8,end=-1),lambda s: not s[-1].depth),
        "pair": (stroke(234,460,0,-77,8,end=2),lambda s: not s[-2].depth and not s[-1].depth),
        "guard": (pull+stroke(315,361,pause=80000),lambda s: not s[-1].tap and s[-1].gain==s[len(pull)-1].gain),
    }
    bad = []
    for name, (pts, check) in tests.items():
        s, out = run(pts)
        ok = check(s)
        if not ok:
            bad.append(name)
        print("PASS" if ok else "FAIL", name, s[-1])
        if name.startswith("E "):
            print("layout",list(dict.fromkeys(re.findall("Waterfall .*",out))))
    assert not bad, bad
    # The release must be relative even if the two landings are far apart.
    for dx in (-34, 38):
        gains=[]
        for x in (122,214):
            s,_=run(pull+stroke(x,375,dx,0,9,rest=21))
            hold=s[len(pull):]
            assert not any(r.active for r in hold[:18])
            assert hold[18].active and hold[18].gain==280
            assert not hold[-1].active and hold[-1].first==0 and hold[-1].open
            gains.append(hold[-1].gain)
        assert gains[0]==gains[1] and (gains[0]-280)*dx>0
    s,_=run(pull+stroke(174,375,0,62,10,rest=21))
    assert s[-1].open and s[-1].gain==280
    for x,y,label in [(310,354,"GAIN"),(203,430,"SQUELCH"),(430,430,"VOLUME")]:
        tap,once=run(pull+stroke(x,y))
        repeat,many=run(pull+stroke(x,y,rest=37))
        assert not any(r.active for r in repeat[len(pull):len(pull)+24])
        assert repeat[len(pull)+24].active and not repeat[-1].tap
        if label=="GAIN":
            assert repeat[-1].gain>tap[-1].gain>280
        else:
            def level(out):
                return int(re.search(label+r" (\d+)%",out.rsplit("sample ",1)[-1])[1])
            assert level(many)>level(once)
    for x in (122,354):
        s,_=run(stroke(x,448))
        assert s[-1].open
    s,out=run(stroke(9,186,71,2))
    assert not any(r.sheet for r in s)
    s,out=run(stroke(16,186,71,2))
    assert not any(r.sheet for r in s) and "effective=162550000" not in out
    print("PASS relative hold, repeats, grip margins and near-edge pan")



def matrix(random_count=500):
    initial,out=run([(16667,50,100,0)])
    w,h,cw,ch,ox,oy=map(int,re.search(r"glass (.*)",out)[1].split())
    b=initial[-1]
    assert b.bottom and b.height, (app,shape,out[-900:])
    x=w//2
    y=oy+(b.bottom-1)*ch+ch//2
    grip=stroke(x,y,2,-b.height*ch,12)
    start,trace=run(grip)
    top=y-b.height*ch
    assert start[-1].open and not any(s.sheet for s in start), (app,shape,start)
    pages=max(1,start[-1].pages)
    def turn(sign):
        return stroke(x,top+2*ch,sign*54,3)
    tests=[]
    def add(pts,opened,first):
        tests.append((pts,opened,first))
    add(grip,True,0)
    step=b.height//4
    for page_no in range(pages):
        first=page_no*step
        if page_no:
            add(turn(-1),True,first)
        _,trace=run(grip+turn(-1)*page_no)
        trace=trace.rsplit("sample ",1)[-1]
        boxes={}
        for k,l,t,width,height,label in re.findall(r"box (\d+) (\d+) (\d+) (\d+) (\d+) (\S+)",trace):
            l,t,width,height=map(int,(l,t,width,height))
            boxes[k]=(ox+l*cw+width*cw//2,oy+t*ch+height*ch//2,label,width)
        if app=="map":
            boxes={i:(w*(2*(i%5)+1)//10,top+ch//2+(2*(i//5)+1)*b.height*ch//6,"map",0) for i in range(15)}
        assert boxes,trace[-900:]
        for cx,cy,name,width in boxes.values():
            xs=[cx]
            if name in ("GAIN","SQUELCH","VOLUME"):
                xs.extend([cx-width*cw//2+3*cw,cx+width*cw//2-3*cw])
            for sx in xs:
                sign=-1 if sx>w/2 else 1
                target=max(0,min(first-sign*step,(pages-1)*step))
                add(stroke(sx,cy,sign*17,1,5),True,target)
                if target!=first:
                    add(turn(-sign),True,first)
                add(stroke(sx,cy,sign*3,12,7),True,first)
                add(stroke(sx,cy,sign*6,23,2),False,0)
                add(grip,True,0)
                for j in range(page_no):
                    add(turn(-1),True,(j+1)*step)
    add(stroke(x,top,0,56,3),False,0)
    opened=False
    first=0
    for _ in range(random_count):
        r=rng.randrange(6)
        sx=rng.randrange(28,w-28)
        sy=rng.randrange(top, y-24) if opened else rng.randrange(h-40,h)
        dx=rng.choice([-1,1])*rng.randrange(22,52)
        dx=dx if 9<sx+dx<w-9 else -dx
        direction=1 if opened else -1
        end=0
        if r==0 and opened:
            dy=rng.randint(-5,5)
            first=max(0,min(first+(step if dx<0 else -step),(pages-1)*step))
            frames=rng.randint(3,13)
        else:
            dy=direction*rng.randrange(21, min(36,h-sy) if opened else 46)
            frames=2
            dx=rng.randrange(-6,7)
            if r==1:
                dy=direction*12
                frames=9
                dx=0
            elif r in (2,3):
                end=-1 if r==2 else 2
                frames=5
            else:
                opened=not opened
                first=0
        add(stroke(sx,sy,dx,dy,frames,end=end),opened,first)
    paths=[]
    rest_frames=12  # 200 ms at 60 Hz, past the tray's 180 ms settle
    for pts,_,_ in tests:
        paths.extend(pts)
        _,x,y,_=pts[-1]
        paths.extend([(16667,x,y,0)]*rest_frames)
    states,_=run(paths)
    gain=states[len(grip)-1].gain
    at=0
    for i,(pts,opened,first) in enumerate(tests):
        end=at+len(pts)
        released=states[end-1]
        group=states[at:end+rest_frames]
        at=end+rest_frames
        last=group[-1]
        assert not any(s.sheet or s.tap or s.picker or s.active or (s.gain!=gain and s.i>=len(grip)) for s in group), (app,shape,i,pts,group)
        assert (released.open,released.first)==(opened,first), (app,shape,i,released)
        assert (last.open,last.first,last.depth)==(opened,first,b.height if opened else 0), (app,shape,i,pts,group,(opened,first))
    print("PASS",app,shape,pages,"pages",len(tests),"paths",random_count,"random",len(states),"samples")

if __name__ == "__main__":
    args = sys.argv[1:]
    if len(args) == 3 and args[1] == "--recorded":
        app = args[2]
        if app != "fm":
            page = ""
            shape = []
        recorded_pulls()
        sys.exit(0)
    pictures = None
    if "--rest-pictures" in args:
        i = args.index("--rest-pictures")
        pictures = Path(args[i + 1]).resolve()
        del args[i:i+2]
    if len(args) > 1:
        receiver_apps = [("fm", "3"), ("p25", "2"), ("falls", ""), ("adsb", ""), ("map", "")]
        host, swipe = sim, Path(args[1]).resolve()
        for sim, shape, layout in [(host, ["--corep4x"], "m5"),
                                   (swipe, ["--tft"], "td-portrait"),
                                   (swipe, ["--tft", "-l"], "td-landscape")]:
            for app, page in receiver_apps:
                rest_hem(layout, pictures)
        sim, shape, app, page = host, ["--corep4x"], "fm", "3"
    failures()
    matrix()
    if len(args)>1:
        targets=[(sim,shape)]+[(swipe,flags) for flags in ([],["-l"],["--tft"],["--tft","-l"])]
        for exe,flags in targets:
            sim,shape=exe,flags
            if flags!=["--corep4x"]:
                matrix()
            for app,page in [("p25",""),("falls",""),("adsb",""),("map","")]:
                matrix(12)
            app,page="fm","3"
