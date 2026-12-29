"""RF SURVEY on the production renderer (lssim): the ground, the channels and
the card, before a walk, on one, after it, against another, in feet and in
metres, in every shape."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
tmp = tempfile.TemporaryDirectory()
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
base["LSSIM_UNITS"] = "ft"
SHAPES = ([], ["-l"], ["--corep4x"])
# The card folder is built into the exe, so a copy of it elsewhere has the same one.
CARD = Path(re.search(rb"[\x20-\x7e]+sim-sd/rfsurvey(?=\0)", Path(exe).read_bytes())[0].decode())


def grid(*args, **env):
    out = subprocess.check_output([exe, "rfsurvey", "-d", *(args if "-f" in args else ("-f", "6", *args)), "-o", tmp.name + "/a.bmp"],
                                  env={**base, **env}, text=True, cwd=bench)
    return [m[2] for m in (re.match(r"\s*(\d+) (.*)", l) for l in out.splitlines()) if m]


def has(rows, *words):
    text = "\n".join(rows)
    for w in words:
        assert w in text, (w, text)
    return text


for f in CARD.glob("rfs_*"):              # a card with nothing on it
    f.unlink()
# Portrait: a key's name and its value each on a row of its own.
rows = grid()
for i, row in enumerate(rows[:-1]):
    keys = [cell.strip() for cell in row.split("||")]
    if "RADIO" in keys and "BAND" in keys:
        values = [cell.strip() for cell in rows[i + 1].split("||")]
        assert values[keys.index("RADIO")] == "SX1262" and values[keys.index("BAND")] == "PAGERS", rows[i:i+2]
        break
else:
    raise AssertionError("\n".join(rows[-14:]))
has(rows, "HEAT", "CHANNELS", "SAVED", "no surveys saved", "8 CHANNELS TO LISTEN TO", "152.0075", "busy is 10 dB over")
print("PASS the keys say what they are set to")

# A walk: ground, loudest and where, the channel list, the level along it.
t = has(grid(LSSIM_RFS="1"), "GROUND COVERED", "acres", "1.29 mi walked", "cells of 82 ft", "LOUDEST", "ft N", "|----------| 200 ft")
assert " km" not in t and not re.search(r"\d m\b", t), t
t = has(grid("-k", "2", LSSIM_RFS="1"), "LEVEL NOW, FLOOR AND WHERE IT WAS LOUDEST", "LEVEL ALONG THE WALK", "start to end, 1.29 mi", "HOW MUCH GROUND AT EACH LEVEL", "% busy")
assert "152.0075 152.0075" not in t, t
t = has(grid(LSSIM_RFS="1", LSSIM_UNITS="m"), " ha", "2.08 km walked", "cells of 25 m")
assert not re.search(r"\d (ft|mi)\b", t), t
has(grid("-k", "2", "-A", "250", "-f", "60", LSSIM_RFS="live"), "LEVEL, PASS BY PASS")
print("PASS a walk in feet and in metres, on it and after it")

# The card: what is on it, one opened, one against another.
has(grid("-k", "3", LSSIM_RFS="1"), "ON THE CARD", "ON SCREEN", "255 rows", "PACE")
rows = grid("-f", "20", "-x", "+3,~3,@down,~3,+c,~6", LSSIM_RFS="two")
has(rows, "SINCE THE SAVED SURVEY")
print("PASS saved surveys, opened and compared")

# Every page in every shape, empty and full, with no row of keys or tips.

def sheet(*args, **env):
    """The square's keys are on its bottom sheet: OPTIONS is one of them and answers."""
    out = subprocess.check_output([exe, "rfsurvey", "-d", *args, "-x", "`k", "-o", tmp.name + "/a.bmp"], env={**base, **env}, text=True, cwd=bench)
    keys = [ln[7:] for ln in out.splitlines() if ln.startswith("sheet: ")]
    at = next((i for i, k in enumerate(keys) if "OPT" in k), None)
    assert at is not None, (args, env, keys)
    out = subprocess.check_output([exe, "rfsurvey", "-d", *args, "-x", "`d%d" % at, "-o", tmp.name + "/a.bmp"], env={**base, **env}, text=True, cwd=bench)
    assert "deck: " + keys[at] + " answered" in out, (args, env, out)
    return keys


for shape in SHAPES:
    for page in "123":
        for env in ({}, dict(LSSIM_RFS="1")):
            t = "\n".join(grid(*shape, "-k", page, **env))
            assert "Enlarge" not in t, (shape, page, t)
            if "--corep4x" in shape:
                sheet(*shape, "-k", page, **env)
            else:
                assert "OPTI" in t, (shape, page, t)
            for tip in ("Tap ", "tap ", "S start", "bars rise"):
                assert tip not in t, (shape, page, tip, t)
print("PASS every page in every shape")
