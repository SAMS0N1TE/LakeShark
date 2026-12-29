"""Replay native touch pairs with a delayed worker, and compare two offline tile sources."""
import io
from contextlib import closing
import math
import os
from pathlib import Path
import re
import sqlite3
import struct
import subprocess
import sys
import tempfile
from PIL import Image

def option(row):
    return "+o," + "@down,"*row + "@enter"

def run(exe,cells,folder,script,flags=(),perf=False):
    env={k:v for k,v in os.environ.items() if not k.startswith("LSSIM_")}
    env.update(TEMP=str(folder),TMP=str(folder),LSSIM_CELLS=str(cells),
               LSSIM_MAP_ENTRY_ZOOM="12",LSSIM_MAP_SOURCE="1",LSSIM_MAP_LOOK="4",
               LSSIM_IMAGES=str(folder),LSSIM_CARTO_LAG_MS="90",LSSIM_MAP_FRAMES="1",LSSIM_MAP_TRACE="1")
    if perf:
        env["LSSIM_PERF"]=str(folder/"times")
    args=[str(exe),"map","--no-tabs",*flags,"-A","20","-f","8","-d","-o",str(folder/"screen.bmp"),"-x","~16,"+script]
    p=subprocess.run(args,env=env,capture_output=True,text=True,timeout=50,check=True)
    im=Image.open(folder/"screen.bmp").convert("RGB")
    if "-l" in flags:
        im=im.transpose(Image.Transpose.ROTATE_270)
    return p.stdout,im

def card(folder):
    # One nonuniform synthetic image. No map service or downloaded fixtures.
    pic=Image.new("RGB",(256,256))
    pic.putdata([((x+y)%256,x,(x*y)%256) for y in range(256) for x in range(256)])
    f=io.BytesIO()
    pic.save(f,"JPEG",quality=90)
    data=f.getvalue()
    with closing(sqlite3.connect(folder/"satellite.mbtiles")) as db, db:
        db.executescript("""pragma page_size=1024;
            create table tiles (zoom_level integer,tile_column integer,tile_row integer,tile_data blob);
            create unique index tile_index on tiles(zoom_level,tile_column,tile_row);""")
        db.executemany("insert into tiles values(12,?,1,?)",((i,b"bad") for i in range(900)))
        for x in range(1206,1211):
            d=folder/"street"/"12"/str(x)
            d.mkdir(parents=True,exist_ok=True)
            for y in range(1534,1540):
                (d/f"{y}.jpg").write_bytes(data)
                db.execute("insert into tiles values(12,?,?,?)",(x,4095-y,data))

def benchmark(exe,cells,folder,pinch):
    seq="#idle,~60,#pan,"+("S16:18>24:21,S24:21>16:18,"*6)+"#settle,~25"
    if pinch:
        tokens=[]
        for i in list(range(30))+list(range(29,-1,-1)):
            d=70+i*3
            tokens.append(f"pair:{280-d}:430:{280+d}:430")
        seq+=",#pinch,"+",".join(tokens)+",pair:up,#rest,~20"
    run(exe,cells,folder,seq,perf=True)
    data=(folder/"times").read_bytes()
    times={}
    label=""
    for record in re.finditer(b"LSPL|LSPF",data):
        offset=record.end()
        if record.group()==b"LSPL":
            label=data[offset:offset+32].split(b"\0")[0].decode()
        elif label in ("idle","pan","pinch"):
            us=sum(struct.unpack_from("<II",data,offset+4))
            times.setdefault(label,[]).append(us)
    for name,t in times.items():
        assert len(t)==(61 if name=="pinch" else 72 if name=="pan" else 60),(name,len(t))
        print(exe.name,name,len(t),"frames, mean / p95 / max us",
              round(sum(t)/len(t)),sorted(t)[math.ceil(.95*len(t))-1],max(t))

def panel_cost(exe, cells, folder):
    # Hold the contact across five segments per stroke, including the
    # capture frame and the lift. LSPI bit 3 compares actual picture bytes.
    def stroke(start, stop):
        y = [start + (stop - start) * i // 5 for i in range(6)]
        return ",".join(f"S25:{a}>25:{b}" + ("?" if i < 4 else "")
                        for i, (a, b) in enumerate(zip(y, y[1:])))
    cycle = stroke(69, 52) + "," + stroke(52, 69) + ","
    run(exe, cells, folder, "~90,#idle,~60,#pull," + cycle * 4 + "#end,~5", perf=True)
    data = (folder / "times").read_bytes()
    timing = {"idle": [], "pull": []}
    serials = set()
    pictures = changes = 0
    label = ""
    for record in re.finditer(b"LSPL|LSPI|LSPF", data):
        offset = record.end()
        if record.group() == b"LSPL":
            label = data[offset:offset+32].split(b"\0")[0].decode()
        elif label in timing and record.group() == b"LSPF":
            timing[label].append(sum(struct.unpack_from("<II", data, offset+4)))
        elif label == "pull" and record.group() == b"LSPI":
            flags, serial = struct.unpack_from("<I16xI", data, offset)
            pictures += bool(flags & 1)
            changes += bool(flags & 8)
            serials.add(serial)
    assert pictures == len(timing["pull"]) == 208, (pictures, len(timing["pull"]))
    assert changes == 0 and len(serials) == 1, (changes, len(serials))
    print("PASS", pictures, "drag frames, one map serial, no picture changes")
    for name, times in timing.items():
        print(name, len(times), "frames, draw + present median / p95 us",
              sorted(times)[len(times)//2], sorted(times)[math.ceil(.95*len(times))-1])

def panel_tests(exe, cells, folder):
    def replay(script, *flags):
        return run(exe, cells, folder, script, flags)[0]

    def rows(grid):
        return {int(y): row for y, row in re.findall(r"^ *(\d+) (.*)$", grid, re.M)}

    opened = "S25:69>25:47"
    closed = "S25:52>25:69"
    words = ["ZOOM+", "ZOOM-", "GO TO", "ROUTE", "OPTIONS", "FOLLOW", "GOTO GPS",
             "MARK", "DRAW", "LAYERS", "SET HOME", "LOOK", "STYLE", "SELECT", "HIDE"]
    expected = ["z=13 ", "z=11 ", "GO TO", "BACKTRACK", "MAP OPTIONS",
                "following GPS", "on the GPS fix", "MARK 2", "0 POINTS", "LAYERS",
                "SET HOME", "DOTS", "MAP STYLE", "+-BASE CAMP", "N914QT"]
    grid = replay(opened)
    portrait = rows(grid)
    taps = {}
    for i, label in enumerate(words):
        y = 55 + i // 4 * 4
        row = portrait[y]
        x = row.index(label) + len(label) // 2
        assert x // 13 == i % 4, (label, row)
        taps[label] = f"{x}:{y}"
        result = replay(f"{opened},{taps[label]},~10")
        assert expected[i] in result, (label, result[-1900:])
        if i in (0, 1, 5, 6, 7, 11):
            assert "ZOOM+" in result, label
        if i in (8, 13, 14):
            assert "ZOOM+" not in result, label
        if i in (2, 3, 4, 9, 10, 12):
            heading = "ROUTE" if label == "ROUTE" else expected[i]
            assert "ZOOM+" not in result and re.search(rf"^ *\d+ +{heading}(?: +\d+/\d+)? *$", result, re.M), label
    kept_mark = replay(f"{opened},{taps['MARK']},{taps['HIDE']}")
    assert "+-MARK 2" in kept_mark and "PLACED" in kept_mark, kept_mark

    options = f"{opened},{taps['OPTIONS']},"
    for script in ("25:69,~10,25:52", "14:12,23:32,46:52", "S25:69>25:68", "S25:69>25:66",
                   "S25:52>25:26", f"{opened},{closed}", "@enter,@enter", options + closed):
        result = replay(script)
        assert "ZOOM+" not in result and "MAP OPTIONS" not in result, script
    assert "ZOOM+" in replay("25:69")
    assert "ZOOM+" in replay("S25:69>25:64,~10")
    assert "ZOOM+" in replay(opened + ",S25:52>25:54,~10")
    held = rows(replay("S25:69>25:59?"))
    assert held[61].strip() == "MAP" and "ZOOM+" in held[63] and "HIDE" not in held[67], held
    # Check column centres, tint and the black cells behind the type in
    # pixels. These are the native grids, independent of the layout trace.
    square = "S25:26>25:15"
    for flag, swipe, left, top, width, cols, first_row, labels in [
        ("--corep4x", square, 5, 337, 110, 4, 20, words[:8]),
        ("--corep4x", square + ",S34:20>10:20", 5, 337, 110, 4, 20, words[8:]),
        ("-l", "S50:30>50:18", 29, 415, 138, 8, 24, words),
        ("-p", opened, 25, 943, 122, 4, 55, words),
        ("--tft", "S25:66>25:43", 11, 885, 122, 4, 52, words),
    ]:
        result, image = run(exe, cells, folder, swipe + ",`j,~3", (flag,))
        assert "control:" not in result, (flag, result)
        assert 2*left + cols*width + (cols-1)*10 == image.width
        text_rows = rows(result)
        for i, label in enumerate(labels):
            row, col = divmod(i, cols)
            x = left + col * (width + 10)
            y = top + row * 68
            text = text_rows[first_row + 4*row]
            assert label in text, (flag, label, text)
            face = image.crop((x+6, y+9, x+width-6, y+51))
            # The frame and its gap are outside this rectangle. Active
            # keys invert the contrast.
            level = [max(p) for p in face.getdata()]
            active = sum(v >= 95 for v in level) > len(level)//2
            if active:
                ink = face.convert("L").point(lambda v: 255 if v < 50 else 0).getbbox()
            else:
                assert sum(v < 7 for v in level) > 80, (flag, label, "no black cells")
                assert sum(6 < v < 95 for v in level) >= 20, (flag, label, "no tinted field")
                ink = face.point(lambda v: 255 if v > 94 else 0).getbbox()
            assert ink, (flag, label)
            assert abs(ink[0]+ink[2]-face.width) <= 4, (flag, label, ink, face.size)
            assert abs(ink[1]+ink[3]-face.height) <= 5, (flag, label, ink, face.size)
    raw = replay("`p240:478^170,#slide,`j", "--corep4x")
    assert "slide side: -1" in raw and "ZOOM+" in raw and "control:" not in raw
    for rotate, shape in [("#rotate", "118 31"), ("#rotate,#rotate", "52 70")]:
        result = replay(f"{opened},{rotate},#layout,~12")
        assert "layout: " + shape in result and all(w in result for w in words), shape
    pan = "S24:10>10:10,~10"
    def header(result):
        return re.search(r"^  0 .+$", result, re.M).group()
    moved = header(replay(pan))
    assert moved != header(grid)
    plane = "12:19"
    pinch = "pair:205:300:355:300,pair:130:300:430:300,pair:up,~18"
    for panel in ("", opened + ","):
        assert header(replay(panel + pan)) == moved
        result = replay(panel + plane + ("," + plane if panel else ""))
        assert "LARGE JET" in result and "34,000 ft" in result
        result = replay(panel + pinch)
        assert "pinch n=0 scale=1.0000 z=13" in result
    folded = replay(f"{opened},{plane}")
    assert "ZOOM+" not in folded and "LARGE JET" not in folded, folded
    for gesture in (pan, pinch):
        modal = replay(options + gesture)
        assert header(modal) == header(grid) and "MAP OPTIONS" in modal, modal
        assert "pinch n=" not in modal, modal
    dismissed = replay(options + plane)
    assert "MAP OPTIONS" not in dismissed and "ZOOM+" in dismissed and "LARGE JET" not in dismissed, dismissed
    # Context shortcuts for DELETE and SEND must never shadow LOOK or STYLE.
    assert "MAP STYLE" in replay(f"{opened},{taps['MARK']},{taps['STYLE']}")
    assert "DOTS" in replay(f"{opened},{taps['MARK']},{taps['LOOK']}")
    last = replay(options + "@down," * 20 + "~1")
    assert "MEASURE" in last and "REPLAY" in last
    assert "+-MEASURE" in replay(options + "@down," * 19 + f"@enter,{taps['HIDE']}")
    assert "WHAT WAS HEARD BEFORE" in replay("~210," + options + "@down," * 20 + "@enter")
    assert "ZOOM+" in replay("+x")
    assert "ZOOM+" not in replay(options + "+x")
    assert "FINISH" in replay(f"{opened},{taps['DRAW']},15:13,28:23,{options}~3")
    print("PASS 15 keys, grip, rotation, live gestures and modal MAP OPTIONS")

def main():
    exe,cells=map(Path,sys.argv[1:3])
    with tempfile.TemporaryDirectory() as tmp:
        d=Path(tmp)
        panel_tests(exe,cells,d)
        panel_cost(exe,cells,d)
        text,_=run(exe,cells,d,"pair:205:420:355:420,pair:175:420:385:420,pair:130:420:430:420,~3,pair:up,~18")
        moves=re.findall(r"pinch n=(\d) scale=([.\d]+) z=(\d+) at=(.*)",text)
        assert moves and 1<float(moves[1][1])<2 and moves[-1][:3]==("0","1.0000","13"),moves
        assert len({m[3] for m in moves[2:]})==1,moves
        last=[line for line in text.splitlines() if line.startswith("mf ")][-1]
        assert "z=13" in last and "off=0 pend=0" in last,last
        # The worker has time to warm the next level only while held.
        text,_=run(exe,cells,d,"pair:205:420:355:420,pair:185:420:375:420,~25,"
                                "pair:130:420:430:420,~3,pair:up,~22")
        warm=re.search(r"ago  warm z +13 1",text)
        render=re.search(r"ago  render +13 ",text)
        assert warm and render and warm.start()<render.start(),text[-3000:]
        # Outrun the worker with multiple zoom levels, then stop at z13.
        text,_=run(exe,cells,d,"pair:230:420:330:420,pair:80:420:480:420,"
                                "pair:255:420:305:420,pair:180:420:380:420,pair:up,~24")
        requests=re.findall(r"ago  request +(\d+) (\d+)",text)
        renders=re.findall(r"ago  render +(\d+) (\d+)",text)
        assert {"11","13","14"}<=set(z for z,_ in requests),requests
        assert renders[-1]==requests[-1] and renders[-1][0]=="13",renders
        assert not any(z in ("11","14") for z,_ in renders),renders
        _,base=run(exe,cells,d,option(17)+",@enter,~220")
        text,_=run(exe,cells,d,option(15)+",@enter,~20")
        assert "HIDE KEYS" in text and "CONTROLS" not in text,text
        card(d)
        images=[]
        for i in range(1,4):
            _,im=run(exe,cells,d,option(17)+","+"@down,"*i+f"@enter,~{220-i}")
            images.append(im.tobytes())
        assert images[0]!=base.tobytes(),"XYZ had no effect"
        assert images[0]==images[1],"indexed MBTiles and XYZ differ"
        assert images[2]==base.tobytes(),"missing images changed the vector map"
        (d/"satellite.mbtiles").write_bytes(b"SQLite format 3\0"+bytes(2048))
        _,bad=run(exe,cells,d,option(17)+",@down,@down,@enter,~218")
        assert bad.tobytes()==base.tobytes()
        if len(sys.argv)>3:
            benchmark(Path(sys.argv[3]),cells,d,False)
            benchmark(exe,cells,d,True)
        print("PASS pinch, release, layout, XYZ, MBTiles and vector fallback")

if __name__=="__main__":
    main()
