"""SWEEP: quality-of-life checks (lssim)."""
import os
import re
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/sweep-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "sweep", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env=base, text=True, cwd=bench)


def key(g, word):
    """Width and a tap point inside the portrait key holding `word`."""
    for line in reversed(g.splitlines()):
        if not line[:4].strip().isdigit() or word not in line:
            continue
        cells = line[4:]
        col = cells.index(word)
        left = cells.rfind("|", 0, col)
        right = cells.find("|", col)
        if 0 <= left < col < right:
            return right - left - 1, f"{(left + right) // 2}:{int(line[:4])}"
    raise AssertionError((word, g))


# Portrait keys share the width: each at least seven cells, and they answer.
g = grid("keys")
for w in ("START", "VIEW", "ROOM", "OPTIONS"):
    assert key(g, w)[0] >= 7, (w, key(g, w)[0], g)
assert sum(key(g, w)[0] for w in ("START", "MUTED", "VIEW", "ROOM", "OPTIONS")) >= 35, g
assert "SELECT" not in g, g        # a tap on a row selects it
assert "STOP" in grid("tap-start", "-x", key(g, "START")[1])
assert "SWEEP OPTIONS" in grid("tap-options", "-x", key(g, "OPTIONS")[1])
print("PASS portrait keys share the width and answer taps")

# After START the receiver box says it is starting, not stopped.
for land in ([], ["-l"]):
    g = grid("start" + ("-land" if land else ""), *land, "-k", "s")
    assert "STARTING" in g and "STOPPED" not in g, g
print("PASS the receiver box reads STARTING")

# F10 names every letter key.
base["LSSIM_KEYPAD"] = "1"
g = " ".join(" ".join(ln[4:].strip(" |") for ln in grid("keys-land", "-l", "-x", "@f10").splitlines()).split())
del base["LSSIM_KEYPAD"]
for k in ("S Start/stop", "H Select", "O Options", "M Mute", "F Find"):
    assert k in g, (k, g)
print("PASS the key list names S, H and O")

# V and F need a selected device. With none they select the top one and say
# so (or why there is none) instead of doing nothing; with one V hunts it.
radar = dict(base, LSSIM_SWEEP="1", LSSIM_SWEEP_RADAR="1")


def seeded(name, keys):
    return subprocess.check_output([exe, "sweep", "-d", "-k", keys, "-o", str(out / (name + ".bmp"))],
                                   env=radar, text=True, cwd=bench)


for k in "vf":
    g = seeded("none-" + k, k)
    assert "C01 selected (1 of 15): VIEW hunts it" in g and "+- HUNT -" not in g, (k, g)
    assert "Nothing to select: START RX first" in grid("stopped-" + k, "-k", k), k
for keys in ("hv", "vv"):
    assert "+- HUNT -" in seeded("hunt-" + keys, keys), keys
print("PASS V and F with nothing selected select the top device and say so")

# QUIET is said of a receiver that hears senders and knows none of them, not of one that hears nothing.
FIGURE = {"none": ("BLE unavailable / retrying", {"LSSIM_SWEEP": "none"}), "deaf": ("no adverts for", {"LSSIM_SWEEP": "1", "LSSIM_SWEEP_QUIET": "1"}),
          "heard": ("knows none of them", {"LSSIM_SWEEP": "1", "LSSIM_SWEEP_QUIET": "heard"})}
for name, (says, env) in FIGURE.items():
    for shape in ([], ["-l"]):
        g = subprocess.check_output([exe, "sweep", "-d", *shape, "-A", "100", "-x", "~99,~99", "-o", str(out / f"claim-{name}.bmp")], env=dict(base, **env), text=True, cwd=bench)
        assert says in g, (name, g)
        assert all(s == says or s not in g for s, _ in FIGURE.values()), (name, g)
# ROOM CHECK gives no verdict without a receiver, or where nothing at all was heard.
for name, says in (("none", "BLE unavailable / retrying"), ("deaf", "NO SENDER HEARD AT ALL"), ("heard", "NONE LOUDER IN HERE")):
    g = subprocess.check_output([exe, "sweep", "-d", "-A", "100", "-k", "r1", "-x", "~99,~99,~99,~99,+2,~99,~99,~99,~99", "-o", str(out / f"room-{name}.bmp")],
                                env=dict(base, **FIGURE[name][1]), text=True, cwd=bench)
    assert says in g and (name == "heard") == ("LOUDER IN HERE" in g), (name, g)
print("PASS nothing is called quiet that was not listened to")

# ROOM CHECK before its first key: the two listens as a line of time and what comes out of them; readings go into it as they come.
for shape in ([], ["-l"], ["--corep4x"]):
    def room(keys, wait):
        return subprocess.check_output([exe, "sweep", "-d", "--no-tabs", *shape, "-A", "100", "-k", keys, "-x", wait, "-o", str(out / "room-ahead.bmp")],
                                       env=dict(base, LSSIM_SWEEP="1", LSSIM_SWEEP_ROOM="12"), text=True, cwd=bench)
    g = room("r", "~99")
    assert "OUTSIDE 30 s" in g and "INSIDE 30 s" in g and "WALK IN" in g and "ON THE AIR NOW" in g, (shape, g)
    assert all(w in g for w in ("IN THIS ROOM", "NOT SURE", "CAME IN WITH YOU", "NOT IN HERE", "SILENT NOW")), (shape, g)
    g = room("r1", "~99,~60")
    assert "WALK OUTSIDE" in g and "HEARD SO FAR" in g and re.search(r"0:1\d  \d+ heard", g), (shape, g)
    g = room("r1", "~99,~99,~99,~30,+2,~99,~99,~99,~30")
    assert "NO SENDER" not in g and re.search(r"(NONE|\d+) LOUDER IN HERE OF \d+ THAT SENT", g), (shape, g)
    # a result keeps the picture of both listens where there is room for it, and offers the second listen first
    assert "AGAIN" in g and "FORGET" in g and "WALK IN" not in g, (shape, g)
    if shape != ["--corep4x"]:
        assert "OUTSIDE 30 s" in g and "INSIDE 30 s" in g, (shape, g)
    g = room("r1", "~99,~99,~99,~30,+2,~99,~99,~99,~30,+a,~9")
    assert "OUTSIDE 60 s" in g and "INSIDE 60 s" in g and "OUTSIDE" in g and re.search(r"0:3\d +\d+ heard", g), (shape, g)
    assert "LOUDER IN HERE OF" not in g and "HEARD SO FAR" not in g, (shape, g)
    g = room("r1", "~99,~99,~99,~30,+2,~99,~99,~99,~30,+a1,~99,~99,~99,~30,+2,~99,~99,~99,~30")
    assert re.search(r"LOUDER IN HERE OF \d+ THAT SENT", g) and "AGAIN" in g, (shape, g)
print("PASS ROOM CHECK shows its two listens, what has come in, and adds a second listen to the first")
