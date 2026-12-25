"""TIME MACHINE: quality-of-life checks (lssim). TIMELINE's keys are
five rows tall; off, one key records; W writes a clip; with no event the
page shows the ring and what it knows about it."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/tmach-qol"))
out.mkdir(parents=True, exist_ok=True)
card = out / "lssim_tmach"          # where the simulator keeps the clips: under TEMP
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")} | {"TEMP": str(out)}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "tmach", "-d", "-f", "6", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


# TIMELINE, portrait: label and value on their own lines, not run together.
g = grid("timeline", "-k", "v", LSSIM_TMACH="1")
lines = g.splitlines()
assert "OPTIONS TIME MACHINE" not in g and "VIEW TIMELINE" not in g, "\n".join(lines[-16:])
assert any(" OPTIONS " in lines[i] and "TIME MACHINE" in lines[i + 1] for i in range(len(lines) - 1)), "\n".join(lines[-16:])
assert any(" NEWER " in line for line in lines) and any(" OLDER " in line for line in lines)
print("PASS TIMELINE keys are five rows")

# TAPE keeps its three tall keys.
g = grid("tape", LSSIM_TMACH="1")
assert " REPLAY " in g and "tm0001" in g, g
print("PASS TAPE keys unchanged")

# Off: the big key turns recording on, in every shape.
def key_row(g, word):
    return next(i for i, line in enumerate(g.splitlines()) if word in line)
for shape, args in (("up", ()), ("land", ("-l",)), ("square", ("--corep4x",))):
    g = grid("off-" + shape, *args, LSSIM_TMACH="off")
    assert "recording off" in g and "RECORD " in g and "turn it on" in g and "OPEN RECEIVER" not in g, (shape, g)
    line = g.splitlines()[key_row(g, " RECORD ")]
    tap = "%d:%d,~4" % (line.index(" RECORD ") + 3 - 4, int(line[:4]))
    for script in (tap, "+w,~4"):
        g = grid("off-on-" + shape, *args, "-x", script, LSSIM_TMACH="off")
        assert "recording off" not in g and "OPEN RECEIVER" in g, (shape, script, g)
print("PASS off, one key turns recording on")

# On: W writes what is held to the card: the 12 s since the receiver last retuned, with the burst
# that began 7.8 s back and lasted 0.9 s in its place. A page that only says so does not pass.
def clips():
    return {p.name: p.stat().st_size for p in card.glob("tm*.*")}
g = grid("quiet", LSSIM_TMACH="quiet")
assert not clips() and "no clip" in g, (clips(), g)
g = grid("on-w", "-x", "+w,~200", LSSIM_TMACH="quiet")
meta = json.loads((card / "tm0001.json").read_text())
iq, rate = (card / "tm0001.cs8").read_bytes(), meta["source_rate"] // meta["decim"]
assert len(iq) == 2 * meta["pairs"] and abs(meta["pairs"] - 12 * rate) < rate // 10 and meta["center_hz"] == 444444000, (len(iq), meta)
def loud(back):                                    # the level that many seconds before the end
    at = len(iq) - int(back * rate) * 2
    return sum(abs(b - 256 if b > 127 else b) for b in iq[at:at + rate // 5]) / (rate // 5)
assert loud(7.4) > 5 * loud(9) and loud(7.4) > 5 * loud(3), [loud(s) for s in (9, 7.4, 3)]
assert "tm0001" in g and "s kept on the card" in g, g
print("PASS on, W writes the 12 s that are held, burst and all: %d bytes" % len(iq))

# On with no receiver: the big key opens one, and nothing is claimed to be held.
for name, args, script in (("open-up", (), "+w,~3"), ("open-land", ("-l",), "+w,~3"), ("open-square", ("--corep4x",), "8:24,~3")):
    g = grid(name, *args, LSSIM_TMACH="idle")
    assert "OPEN RECEIVER" in g and "fill the ring" in g and "WHAT WAS THAT?" not in g and "* REC" not in g, (name, g)
    g = grid(name + "-tap", *args, "-x", script, LSSIM_TMACH="idle")
    assert "LAKESHARK  RECEIVER" in g or "HOME     RECEIVER" in g, (name, g[-400:])
print("PASS with no receiver the big key opens the receiver")

# No events: the ring, in every shape. Before a receiver ran only its room and what a press would
# cut from a full one; then what is held, what a press cuts now, and the loudest moment (7 s back).
def one(pattern, g):
    m = re.search(pattern, g)
    assert m, (pattern, g)
    return m[1]
for shape, args in (("up", ()), ("land", ("-l",)), ("square", ("--corep4x",))):
    g = grid("ring-idle-" + shape, *args, LSSIM_TMACH="idle")
    assert one(r"([\d.]+) s\b.*\n.*\bof \d+ s", g) == "0.0" and one(r"\bto (\d+) s", g) == "30" and "dB" not in g, (shape, g)
    g = grid("ring-start-" + shape, *args, LSSIM_TMACH="start")
    held = float(one(r"([\d.]+) s\b.*\n.*\bof 33 s", g))
    assert 8 < held < 10 and abs(int(one(r"\bcuts (\d+) s", g)) - held) < 1, (shape, g)
    g = grid("ring-" + shape, *args, LSSIM_TMACH="quiet")
    assert one(r"([\d.]+) s\b.*\n.*\bof 33 s", g) == "12.0" and one(r"\bcuts (\d+) s", g) == "12", (shape, g)
    assert int(one(r"\+(\d+) dB", g)) > 20 and 6.8 <= float(one(r"([\d.]+) ?s (?:back|ago)", g)) <= 7.9, (shape, g)
    assert "DETECTOR" not in g and "Start FM" not in g, (shape, g)
print("PASS the ring says what it holds, what a press cuts and when it was loudest, in three shapes")

# Nothing written yet: how long the ring is at each width, and a tap takes another.
for shape, args in (("up", ()), ("land", ("-l",))):
    g = grid("widths-" + shape, *args, LSSIM_TMACH="idle")
    rows = [l for l in g.splitlines() if re.search(r"(NARROW|VOICE|WIDE|BROAD) +\d+ kHz", l)]
    assert [one(r"(\d+) s\b[^s]*$", r) for r in rows] == ["70", "35", "17", "8"] and "> VOICE" in rows[1], (shape, g)
    g = grid("widths-tap-" + shape, *args, "-x", "%d:%d,~4" % (rows[3].index("BROAD") - 4, int(rows[3][:4])), LSSIM_TMACH="idle")
    assert "> BROAD" in g and "> VOICE" not in g and "of 8 s" in g, (shape, g)
print("PASS a tap takes another width and the ring follows")
