"""Exercise the RF glass with lssim's pixel, finger and receiver fixtures."""
import os
from pathlib import Path
from PIL import Image, ImageChops
import re
import subprocess
import sys
import tempfile

sim = Path(sys.argv[1]).resolve()
env = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
env["LSSIM_RECEIVER"] = "1"
square = ("--corep4x",)
pull = "S21:26>21:16"
turn = ",S40:23>8:23"
scratch = tempfile.TemporaryDirectory()


def run(action, page="3", shape=square, app="fm", frames=14, **fixture):
    cmd = [sim, app, *shape, "--no-tabs", "-d", "-A", "77", "-f", str(frames),
           "-o", str(Path(scratch.name) / "frame.bmp")]
    if page:
        cmd.extend(["-k", page])
    if action:
        cmd.extend(["-x", action])
    return subprocess.check_output(cmd, text=True, env=dict(env, **fixture), timeout=20)


def receiver(output):
    return tuple(map(int, re.search(r"dial=(\d+) applied=(\d+) effective=(\d+)", output).groups()))


def mark(output):
    return int(re.search(r" mark=(\d+)", output)[1])


def m5_page_bar():
    with Image.open(Path(scratch.name) / "frame.bmp") as image:
        handle = image.convert("RGB").crop((200, 299, 280, 307))
        rows = [{x for x in range(handle.width)
                 if (c := handle.getpixel((x, y)))[1] > c[0] + 50 and c[2] > c[0] + 50}
                for y in range(handle.height)]
    assert len(rows[0]) == 6 and all(columns == rows[0] for columns in rows), rows
    return 200 + (min(rows[0]) + max(rows[0]) + 1) // 2


def line(output):
    return next(row.index(":") for row in output.splitlines() if row.startswith(("  5 ", "  6 ", "  7 ")) and ":" in row)


for shape, page, tap, tune in [
        (square, "1", "35:11", "39:3"), (square, "3", "35:11", "39:3"),
        ((), "3", "38:28", "45:12"), (("--tft",), "3", "38:28", "45:12"),
        (("-l",), "3", "80:18", "110:9"), ((), "1", "38:28", "46:36"),
        (("-l",), "1", "96:11", "110:15")]:
    before = run(tap, page, shape)
    hz = mark(before) or round(float(re.search(r" MARK (\d+\.\d+)", before)[1]) * 1e6)
    assert "TUNE" in before and receiver(before) == (162550000, 0, 162550000), before
    assert hz > 162550000 and (hz - 162550000) % 12500 == 0, hz
    after = run(tap + "," + tune, page, shape)
    assert receiver(after) == (hz, hz, hz) and mark(after) == 0, after
print("PASS mark, snap and receiver readback across VFO and SPECTRUM")

def free_rows(text):
    y, free, limit = map(int, re.findall(r"Waterfall y=(\d+) free=(\d+) limit=(\d+)", text)[-1])
    assert y + free <= limit and free > 0
    return y, free, limit, int(re.search(r" pushes=(\d+)", text)[1])


for app, page in [("fm", "3"), ("falls", "")]:
    closed = run("35:11", page, app=app, frames=168)
    opened = run("35:11," + pull, page, app=app, frames=168)
    # Check the card and TUNE key against the waterfall's full width.
    # The scale and tuned readout share the top line above the live plot.
    for action in (pull, "35:11," + pull):
        grid = run(action, page, app=app, frames=168)
        scale = re.search(r"(?m)^  1 +(\d+\.\d+) +(\d+\.\d+) +[\w-]+ .+? +(\d+\.\d+) *$", grid)
        assert scale and float(scale[1]) < float(scale[2]) < float(scale[3]), grid
        with Image.open(Path(scratch.name) / "frame.bmp") as im:
            for y in (130, 163, 281, 298):
                assert im.crop((0,y,480,y+1)).getbbox()==(15,0,465,1), (app,action,y)
            assert im.crop((0,315,480,316)).getbbox() is None, (app,action)
        assert re.search(r"(?m)^ 18 +(?:RECEIVER|FALLS) +1/\d+ *$", grid), grid
    later = run("35:11," + pull + turn, page, app=app, frames=204)
    _, full, bottom, _ = free_rows(closed)
    top, visible, limit, pushes = free_rows(opened)
    # FALLS keeps its four page keys above the handle.
    assert visible * 2 >= full and limit == bottom == (26 if app == "fm" else 21), (app, visible, full, limit, bottom)
    assert visible*17>=150 and (top-1)*17>=60
    assert free_rows(later)[3] > pushes and free_rows(later)[1] * 2 >= full
    assert mark(opened) == mark(later) != 0 and "TUNE" in later
    if app == "fm":
        assert re.search(r"12% OPEN(?! [OS])", opened), opened
    print(f"PASS {app} live rows {visible}/{full} above the tray at 18/27")

for page in ("1", "3"):
    land = run(pull + turn, page, LSSIM_LAND_BAND="1")
    assert m5_page_bar() == 230
    assert re.search(r" 19 =---------= =---------= =---------= =---------=", land), land
    land = run(pull + turn * 2, page, LSSIM_LAND_BAND="1")
    assert m5_page_bar() == 240
    assert re.search(r"\| *BAND *\|.*\n 21 .*\|VHF land \|", land), land

start = run("")
assert "TUNE" in start and "DOWN" not in run("21:26")
assert mark(run("35:11,12:7")) < 162550000
for speed in ("1", "14"):
    for x, end, y in [(22, 30, 7), (22, 14, 15), (2, 11, 12), (44, 35, 7)]:
        drag = f"S{x}:{y}>{end}:{y}"
        mid, release = [run(drag + suffix, LSSIM_SWIPE_FRAMES=speed) for suffix in ("?", "")]
        dial, applied, center = receiver(release)
        assert (dial, applied) == receiver(start)[:2] and mark(release) == 0, release
        assert center == dial-int((end-x)*256000/45), release
        assert line(mid) == line(release) and (line(release)-line(start))*(end-x) > 0, (mid, release)
for far, arrow in (("S2:9>42:9", "162.550000 > MUTED"), ("S42:9>2:9", "< 162.550000 MUTED")):
    shifted = run(far)
    assert arrow in shifted and "TUNE" in shifted and receiver(shifted)[:2] == receiver(start)[:2], shifted
    arrow_row = next(line for line in shifted.splitlines() if arrow in line)
    tune_row = next(line for line in shifted.splitlines() if line.startswith("  3 ") and "TUNE" in line)
    return_tap = f"{arrow_row[4:].index(arrow) + len(arrow) // 2}:{int(arrow_row[:4])}"
    tune_tap = f"{tune_row[4:].index('TUNE') + 2}:{int(tune_row[:4])}"
    for reset in (return_tap, tune_tap):
        restored = run(far+","+reset)
        assert receiver(restored)==receiver(start) and "MUTED" not in restored, restored
    assert receiver(run(far+","+far+","+tune_tap))==receiver(start)
assert receiver(run("S2:9>42:9,S42:9>2:9"))==receiver(start)
goal = mark(run("35:11"))
action = "35:11," + pull + ",S20:12>27:12"
live = run(action)
assert mark(live) == goal and "GAIN" in live and line(live) > line(start), live
dismissed = run(action + ",39:3")
assert "GAIN" not in dismissed and mark(dismissed) == goal and receiver(dismissed)[:2] == receiver(start)[:2], dismissed
assert receiver(run(action + ",39:3,39:3")) == (goal, goal, goal)
assert "162.486" in run("pair:130:220:300:220,pair:50:220:420:220,pair:up")
portrait_pull = "S26:69>26:44"
assert "GAIN" in run(portrait_pull, shape=())
assert "GAIN" in run(portrait_pull + ",#rotate", shape=())
assert "GAIN  28.0 dB" not in run("+;,+;")
options = run("+o")
handle = re.search(r"(?m)^ *(\d+) +NFM OPTIONS", options)
assert handle and "FRONT END" in options, options
assert "NFM OPTIONS" not in run(f"+o,S20:{handle[1]}>20:24")
print("PASS fast, slow, near-edge, release, pinch, rotation and tray arbitration")

for fixture, target in [
        (dict(LSSIM_W16="1", LSSIM_W16_SWEEP="1", LSSIM_NO_LORA="1"), "W16 pass center"),
        (dict(LSSIM_LORA="lr2021", LSSIM_LRIQ="1", LSSIM_LR_CHIP="1"), "LR chip center")]:
    goal = mark(run("35:11", "", app="falls", **fixture))
    # TUNE asks where; HERE is the first of the list.
    after = run("35:11,39:3,~3,5:20,~3", "", app="falls", **fixture)
    # The W16 keeps sweeping, around the mark now.
    assert goal and (f"{target} {goal}" in after or "914.066 " in after) and f"{goal/1e6:.6f}" in after, after
chip = dict(LSSIM_LORA="lr2021", LSSIM_LRIQ="1", LSSIM_LR_CHIP="1")
for shape in (square, (), ("--tft",), ("-l",), ("--tft", "-l")):
    view = run("", "", shape, "falls", **chip)
    assert "LR2021" in view and "250 kHz" in view and "433.9200" in view, view
lr = dict(LSSIM_LORA="lr2021", LSSIM_LRIQ="1", LSSIM_LR_IQ="1", LSSIM_FM_LR="1")
goal = mark(run("35:11", **lr))
assert goal and receiver(run("35:11,39:3", **lr)) == (goal, goal, goal)
print("PASS LR chip, FM LR IQ and W16 pass")

# Each selection starts with a fresh simulated radio. A level occupies two slots.
index = 2
for page, keys in enumerate((
        ("SQUELCH", "VOLUME"),
        ("DOWN", "UP", "STEP", "KEYPAD", "SEEK <", "SEEK >", "SAVE", "LOCK"),
        ("MODE", "BAND", "RADIO", "COLOURS", "CONTRAST", "PEAKS", "ZOOM"),
        ("HOLD", "DETAIL", "SPEED", "SPLIT", "AVG", "RANGE", "REF", "MUTE"),
        ("OPTIONS", "VFO", "SPECTRUM", "SCAN", "CALLS", "HERE", "SWEEP"))):
    base = pull + turn*page
    face = run(base)
    rows = {int(l[:4]): l[4:] for l in face.splitlines() if l.startswith((" 20 ", " 24 "))}
    assert f"{page + 1}/5" in face, face
    if page == 4:
        assert rows[24] == "|  CALLS  | |  HERE   | |  SWEEP  |" + " " * 12, rows[24]
    for key in keys:
        level = key in ("SQUELCH", "VOLUME")
        caption = r"\| *(?:- *)?" + re.escape(key) + r" *(?:\+ *)?\|"
        hits = [(row, hit) for row, text in rows.items() if (hit := re.search(caption, text))]
        assert len(hits) == 1, (key, face)
        row, hit = hits[0]
        col = hit.end() - 3 if level else (hit.start() + hit.end()) // 2
        touch = run(f"{base},{col}:{row}")
        keyboard = run("+;" + ",@right"*index + ",@enter")
        assert receiver(touch) == receiver(keyboard), (key, touch, keyboard)
        for expected in {"DOWN": ["162.537500"], "UP": ["162.562500"], "OPTIONS": ["OPTIONS /"],
                         "COLOURS": ["ICE"], "HOLD": ["HELD"], "RANGE": ["|   12    |"],
                         "DETAIL": ["ascii"], "SPEED": ["1/2"], "ZOOM": ["2x"],
                         "SPLIT": ["1/2"], "AVG": ["x2"], "CONTRAST": ["norm"]}.get(key, []):
            assert expected in touch and expected in keyboard, (key, touch, keyboard)
        if level:
            minus = run(f"{base},{hit.start() + 2}:{row}")
            def value(text):
                return next(line for line in text.splitlines() if line.startswith(f"{row+1:3} "))
            assert value(minus) != value(touch), key
        index += 1
print(f"PASS {index} M5 NFM actions by tap and keyboard")
for key, value in [("32:20", "29.7"), ("3:20", "25.4"), ("+-", "25.4"),
                   ("++", "29.7"), ("S9:20>26:20", "28.0"),
                   ("S32:20>32:20", "37.2"), ("40:20,++", "0.0")]:
    out = run("+;,=220," + key, LSSIM_SWIPE_FRAMES="14")
    assert f"GAIN  {value} dB" in out and "LEVEL 42% NOISE 8%" in out, out
assert "GAIN  AUTO" in run("+;,32:20,40:20")
assert "GAIN  AUTO" in run("+;,32:20,+a")
for reading, scale in [(None, "[----+----+----+----]"), ("0", "[>---+----+----+----]"),
                       ("296", "[====|====|>---+----]")]:
    fixture = {} if reading is None else {"LSSIM_RTL_AUTO_GAIN": reading}
    out = run("+;,40:20", **fixture)
    assert re.search(r"GAIN  AUTO.*\n 21 .*" + re.escape(scale), out), out
clipped = run("+;", LSSIM_CLIP="1")
assert re.search(r"\n 22 =OVERLOAD-+LEVEL 100% NOISE 8%-+=", clipped), clipped
assert "OVERLOAD" not in run("+;")
weak = run("+;", LSSIM_GAIN_WEAK="1")
assert "GAIN  28.0 dB" in weak, weak
assert re.search(r"\n 22 .*LEVEL 1\.5% NOISE 0\.7%-+=", weak), weak
assert "GAIN" in run("+;", LSSIM_WFM="1")
for app, page, data in [("fm", "3", lr), ("p25", "", dict(LSSIM_P25_LR="iq"))]:
    auto = run("+;,++,+a", page, app=app, **data)
    assert re.search(r"AUTO *11/13.*\n 21 .*\[[=|]+>[-+]+\]", auto), auto
    for keys, step in [("++", 1), ("+-", 13), ("++,++", 2), ("++,+a", 11)]:
        out = run("+;," + keys, page, app=app, **data)
        mode = "AUTO" if keys.endswith("+a") else "STEP"
        assert re.search(rf"\n 20 .*{mode} *{step}/13", out), out
        relative = (step - 1) * 38
        assert f"~{relative // 10}.{relative % 10} dB REL" in out and "LR2021" in out, out
        assert re.search(r"\n 22 .*\b(?:LEVEL 42% NOISE 8%|L *42% N *8%)", out), out
out = run(pull + turn, "", app="p25")
assert all(name in out for name in ("SITE", "OPTIONS")), out
print("PASS gain tap, hold, drag, manual zero, AUTO, overload, WFM and both LR trays")
assert "GAIN" in run("+0,+;")
wfm = run("+;,++" + turn * 2 + ",5:20,17:16,+;")
assert "WFM" in wfm and "GAIN  29.7 dB" in wfm, wfm
both = dict(LSSIM_LORA="lr2021", LSSIM_LR_IQ="1")
switch = "+;,++,+;,+r,22:19,+;"
assert "GAIN  AUTO 11/13" in run(switch, **both)
assert "GAIN  29.7 dB" in run(switch + ",++,+;,+r,7:19,+;", **both)
handoff = "+;,++,!p25,+;,+-,!fm,+;"
assert "GAIN  STEP 1/13" in run(handoff, LSSIM_P25_LR="iq", **lr)
assert re.search(r"\n 20 .*STEP *13/13", run(handoff + ",!p25,+;", LSSIM_P25_LR="iq", **lr))
print("PASS scanner, mode switch, tuner swap and FM / P25 handoff")


def action(arg, grant=True):
    cmd = [sim, "fm", *square, "-a", "rx.gain " + arg, "-f", "1",
           "-o", str(Path(scratch.name) / "frame.bmp")]
    return subprocess.check_output(cmd, text=True, env=dict(env, LSSIM_TUNE_GRANT="1") if grant else env)


assert "-> 2 " in action("fm.up", False)
assert "-> 3 " in action("fm.29")
assert "-> 3 " in action("fm.garbage")
assert "index=0 auto=0 applied=0" in action("fm.0")
assert "index=12 auto=0 applied=207" in action("p25.~12")
assert "index=-1 auto=1" in action("fm.auto")
print("PASS SDK grant, argument checks, preview, manual zero and AUTO")
for mode in ("PAGER", "ACARS", "AIS", "APRS", "SAME", "AIR"):
    out = run(pull, "", **{"LSSIM_" + mode: "1"})
    assert "GAIN" in out and "VOLUME" in out, (mode, out)
assert "GAIN" in run(pull, "6", app="p25", LSSIM_DMR="1")
for script, db in (("++", "58.0"), ("++,++", "60.0"), ("++,+a", "48.0")):
    hack = run("+;," + script, LSSIM_GAIN_HACKRF="1")
    assert f"GAIN  {db} dB" in hack and "HackRF" in hack, hack
    assert re.search(r"\n 22 .*\bL *42% N *8%", hack), hack
    if script == "++":
        assert "LNA24 VGA34 AMP OFF" in hack, hack
assert m5_page_bar() == 220
run("+;")
with Image.open(Path(scratch.name) / "frame.bmp") as image:
    before_gain = image.convert("RGB").crop((0, 333, 480, 480))
run("+;,32:20")
with Image.open(Path(scratch.name) / "frame.bmp") as image:
    changed = ImageChops.difference(before_gain, image.convert("RGB").crop((0, 333, 480, 480))).getbbox()
assert changed and 0 <= changed[0] < changed[2] <= 355 and 0 <= changed[1] < changed[3] <= 68, changed
meter = re.search(r"\n 21 .*\[([=|+>\-]{19})\]", weak)
assert meter and meter[1].count(">") == 1 and all(meter[1][i] in "|+>" for i in (4, 9, 14)), weak
for app, page, owner in [("fox","","fox-hunt"), ("rfsurvey","","rfsurvey"),
                          ("compass","2","compass-find"), ("drones","","drone-watch")]:
    assert "GAIN" in run("+;",page,app=app,LSSIM_GAIN_OWNER=owner)
    assert "GAIN" not in run("+;",page,app=app,LSSIM_GAIN_OWNER="other")
print("PASS data receivers, stage display and capture ownership")
scratch.cleanup()
