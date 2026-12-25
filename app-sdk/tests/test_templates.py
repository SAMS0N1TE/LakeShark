"""Every lsdk template, out of the box: it builds for the board, runs in the
simulator, shows something in its first second, and says plainly when the
board lacks what it uses (a Nano has no SDR and no motion sensor).

    python app-sdk/tests/test_templates.py [OUTDIR]

Reads the simulator's own cell dump (lssim -d), so the checks are on the
words on the screen. Writes contact sheets (first second, a few seconds,
no radio) to OUTDIR when Pillow is here. Needs the RISC-V toolchain and the
bench's host tools, as lsdk does.
"""
import math
import os
import random
import shutil
import sys
import tempfile
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import airfile  # noqa: E402
import lsdk  # noqa: E402

# per template: what the screen says by frame 25 (one second) with the SIM
# radio, and with no radio at all (the Nano)
EXPECT = {
    "blank": (["HELLOS", "none yet"], ["HELLOS"]),
    "catch": (["SIM", "learning what is always here"], ["No radio"]),
    "sky": (["Waiting for a first position"], ["Waiting for a first position"]),
    "radio": (["SIM radio", "SIM  peak"], ["NO RADIO", "No radio here gives a spectrum", "RTL-SDR"]),
    "dots": (["rolling"], ["rolling"]),
    "3d": (["drag, or the arrow keys"], ["drag, or the arrow keys"]),
    "cells": (["STRONGEST FIRST", "MHz", "dB"], ["Plug in an RTL-SDR", "Nothing heard yet"]),
    "arcade2d": (["SCORE 0"], ["SCORE 0"]),
    "flight3d": (["ARROWS/WASD"], ["ARROWS/WASD"]),
    "biome": ([], []),                          # a picture, no words
    "service": (["watching in the background", "nothing decoded yet"], ["watching in the background"]),
    "web": (["Let phones and computers"], ["Let phones and computers"]),       # the board's own question comes first
    "map": (["NO FIX", "z"], ["NO FIX"]),
}
# the two examples a newcomer reads whole: short, and right in every shape. The place is made up.
SHORT = ("catch", "sky")
FAILS = []


def check(what, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + what + ("" if ok else "  " + str(detail)[-900:]), flush=True)
    if not ok:
        FAILS.append(what)


def screen(app, frames, no_radio=False, script=None):
    text = []
    out = lsdk.sim_frames(app, frames, script=script, no_radio=no_radio, text=text)
    return text[0], out


def signal():
    """Made-up samples, u8 at 1 MS/s: a carrier that is always there, and 6 s on a tone beside it for 0.4 s, twice."""
    rate, rnd, parts = 1000000, random.Random(1), []
    for tone in (0, 50):
        out = bytearray()
        for i in range(rate // 10):                             # 0.1 s holds whole turns of both, so it can follow itself
            c, t = 2 * math.pi * (i * -250000 % rate) / rate, 2 * math.pi * (i * 60000 % rate) / rate
            out.append(int(127.5 + 14 * math.cos(c) + tone * math.cos(t) + rnd.gauss(0, 3)))
            out.append(int(127.5 + 14 * math.sin(c) + tone * math.sin(t) + rnd.gauss(0, 3)))
        parts.append(bytes(out))
    quiet, loud = parts
    return quiet * 60 + loud * 4 + quiet * 20 + loud * 4 + quiet * 20


def keep_signal(app, samples):
    airfile.write(app, {"files": {"room.cu8": {"format": "u8", "rate": 1000000, "center": 433920000}}})
    (airfile.folder(app) / "room.cu8").write_bytes(samples)


def in_every_shape(app, t, air, outdir):
    if t == "catch":
        keep_signal(app, air)
    for shape in ("tall", "wide", "square"):
        text = []
        if t == "catch":                                        # 240 frames of 40 ms: the second tone has just been
            out = lsdk.sim_frames(app, 240, shape, text=text, air="room.cu8")
            said = ["MHz, 4", "over the quiet", "number 2 since the start", "433.42", "434.42"]
        else:
            out = lsdk.sim_frames(app, 60, shape, text=text, script="2:gps=10.0,20.0")
            said = ["over the horizon", "SUN" if "SUN" in text[0] else "MOON" if "MOON" in text[0] else "VEGA", "NORTH IS UP"]
        for want in said:
            check("%s %s says '%s'" % (t, shape, want), want in text[0], text[0][-3000:])
        last = out / "last.png" if (out / "last.png").exists() else out / "last.bmp"
        if outdir:
            shutil.copy(last, outdir / ("tpl-%s-%s%s" % (t, shape, last.suffix)))


def sheet(paths, dest):
    try:
        from PIL import Image
    except ImportError:
        return
    ims = [Image.open(p) for p in paths]
    w = sum(i.width for i in ims)
    out = Image.new("RGB", (w, max(i.height for i in ims)))
    x = 0
    for i in ims:
        out.paste(i, (x, 0))
        x += i.width
    out.resize((w // 2, out.height // 2)).save(dest)
    print("wrote", dest)


def main():
    outdir = Path(sys.argv[1]) if len(sys.argv) > 1 else None
    work = Path(tempfile.mkdtemp(prefix="lsdk-templates-"))
    air = signal()
    only = os.environ.get("TEMPLATES", "").split() or list(EXPECT)                      # TEMPLATES="catch sky": those alone
    for t in only:
        with_sim, without = EXPECT[t]
        app = lsdk.new_app("tpl_" + t, t, work, "test")
        res = lsdk.build(app)
        check("%s builds for the board" % t, res.ok and not [p for p in res.problems if p["severity"] == "error"],
              res.problems or res.output)
        sb = lsdk.sim_build(app, say=lambda s: None)
        check("%s builds into the simulator" % t, sb.ok, sb.problems or sb.output[-1500:])
        if not sb.ok:
            continue
        txt, out = screen(app, 25)
        first = out / "last.png" if (out / "last.png").exists() else out / "last.bmp"
        keep = []
        if outdir:
            outdir.mkdir(parents=True, exist_ok=True)
            keep.append(shutil.copy(first, outdir / ("tpl-%s-1s%s" % (t, first.suffix))))
        for want in with_sim:
            check("%s says '%s' within a second" % (t, want), want in txt, txt[-2500:])
        txt, out = screen(app, 25, no_radio=True)
        for want in without:
            check("%s with no radio says '%s'" % (t, want), want in txt, txt[-2500:])
        if outdir:
            last = out / "last.png" if (out / "last.png").exists() else out / "last.bmp"
            keep.append(shutil.copy(last, outdir / ("tpl-%s-noradio%s" % (t, last.suffix))))
            sheet(keep, outdir / ("tpl-%s.png" % t))
        if t in SHORT:
            lines = len((lsdk.TEMPLATES / t / "main.c").read_text(encoding="utf-8").splitlines())
            check("%s stays under 100 lines" % t, lines < 100, lines)
            in_every_shape(app, t, air, outdir)
    pics = SDK / "studio" / "web" / "templates"
    bare = [t for t in lsdk.TEMPLATE_INFO if not (pics / (t + ".png")).is_file()]
    check("every template has its picture on Studio's start page (bench/tools/template_pics.py)", not bare, bare)
    if "service" in only:                     # a decode reaches the service's tick
        app = work / "tpl_service"
        txt, _ = screen(app, 40, script="20:page=FIRE ON MAIN ST;22:page=THIS IS A TEST")
        check("service sees a page decode and matches TEST", "decodes seen  2" in txt and "matches       1" in txt, txt[-2500:])
    print("FAIL: %d" % len(FAILS) if FAILS else "PASS: all")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
