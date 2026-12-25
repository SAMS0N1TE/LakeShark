"""WARDRIVE: where a find stands with how sure that is, and what is said of a
kind nobody listened for (lssim_wardrive.c)."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get("LSSIM_TEST_OUT", Path(__file__).resolve().parents[1] / "build-blocks/wardrive-place"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
base.update(LSSIM_UNITS="ft")
SHAPES = {"up": [], "side": ["-l"], "square": ["--corep4x"]}


def grid(name, shape, keys, script, **env):
    return subprocess.check_output([exe, "wardrive", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-k", keys, "-x", script,
                                    "-o", str(out / f"{name}-{shape}.bmp")], env=dict(base, **env), text=True)


for shape in SHAPES:
    g = grid("place", shape, "3", "~99,~60" + (",28:26,~9" if shape == "square" else ""))
    assert "WHERE IT STANDS" in g and re.search(r"\+-\d+ ft", g) and re.search(r"heard at \d+ places", g), (shape, g)
print("PASS the picked find's place stands with its error")

# A kind that nobody listens for is a dash, never a 0; an empty list says what the drive hears.
for has, hears in (("none", "No radio here listens"), ("ble", "This drive hears BT DRONE")):
    for shape in SHAPES:
        env = dict(LSSIM_WD="idle", LSSIM_WD_HAS=has)
        g = grid("live-" + has, shape, "s", "~20", **env)
        assert re.search(r"WI-FI +-", g) and re.search(r"(AIR|DRONE) +-", g) and " listening " not in g and not re.search(r"WI-FI +\d", g), (has, shape, g)
        assert bool(re.search(r"BT +-", g)) == (has == "none"), (has, shape, g)
        g = grid("hunt-" + has, shape, "s4", "~3", **env)
        assert hears in g or has == "ble", (has, shape, g)
print("PASS what nobody listened for is not called 0")

# 3D: the loudest signs carry a name and a level, one without a name only when it is a target.
TAG = re.compile(r"([WBCDRAL!]) ([^|]{1,20}?) (-\d+)|! [A-Z]+ \S+")
for shape in SHAPES:
    g = grid("signs", shape, "2", "~99,~99,~99,~90")
    tags = TAG.findall(g)
    assert 1 <= len(tags) <= 8 and not any(re.fullmatch(r"(hidden )?[0-9a-f]{2}:[0-9a-f]{2}", t[1]) for t in tags), (shape, tags, g)
# FIT ALL frames the drive, not the aircraft forty miles off: a count in each patch, and a tap says in words what stands there.
for shape in ("up", "side"):
    g = grid("fit", shape, "2", "~99,~99,+a,~70")
    lone = [(int(m[0]), m.start(), int(l[:3])) for l in g.splitlines() if re.match(r" *\d+ ", l) for m in re.finditer(r"(?<=\?)\d{1,3}(?=\?)", l[4:])]
    assert len(lone) >= 5 and not re.search(r"\d+ (WI-FI|BT) ", g), (shape, lone, g)
    n, x, y = max(lone)
    g = grid("fit", shape, "2", "~99,~99,+a,~70,%d:%d,~5" % (x, y))
    said = [int(v) for v in re.findall(r"(\d+) (?:WI-FI|BT|CELL|DRONE|RF|AIR|LORA) ", g)]
    assert re.search(r"\d+ WI-FI", g) and abs(sum(said) - n) <= 5, (shape, n, said, g)     # the drive goes on between the two pictures
print("PASS the 3D view's signs and FIT ALL")
