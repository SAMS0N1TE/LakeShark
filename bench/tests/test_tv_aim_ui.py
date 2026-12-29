"""LAKE TV, AIM: which way to turn, against a made-up station at 240 degrees true
(lssim_tv.c, LSSIM_TURN), and what is said without a level, a compass or a radio."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get("LSSIM_TEST_OUT", Path(__file__).resolve().parents[1] / "build-blocks/tv-aim"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
base.update(LSSIM_TURN="15", LSSIM_COMPASS_QUALITY="HIGH")
SHAPES = {"up": [], "side": ["-l"], "square": ["--corep4x"]}
TURN = ("TURN LEFT", "TURN RIGHT", "HOLD IT THERE")


def aim(name, shape, tv, **env):
    return subprocess.check_output([exe, "tv", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-k", "a", "-x", "~99,~99,~99,~99,~99",
                                    "-o", str(out / f"{name}-{shape}.bmp")], env=dict(base, LSSIM_TV=tv, **env), text=True)


for tv, says in (("nosignal", "no station heard"), ("live", "Station heard")):
    for shape in SHAPES:
        g = aim(tv, shape, tv)
        assert "WHICH WAY" in g and "COMPASS +-" in g and says in g and any(t in g for t in TURN), (tv, shape, g)
        way, off = map(int, re.search(r"(\d+) [NESW]+ \+-(\d+), ", g).groups())
        miss = abs((way - 240 + 180) % 360 - 180)
        assert miss <= off, (tv, shape, way, off)
    print("PASS %s: %d degrees +-%d shown, 240 is true" % (says, way, off))

for shape in SHAPES:
    g = aim("disturbed", shape, "nosignal", LSSIM_COMPASS_QUALITY="DISTURBED")
    assert "COMPASS DISTURBED" in g and not any(t in g for t in TURN), g
    assert "dB TO BEST" in g or "AT THE BEST" in g, g
print("PASS without a compass to trust it is the level against the best of it")

for shape in SHAPES:
    g = aim("noair", shape, "nosignal", LSSIM_TV_NOAIR="1")
    assert "No level yet" in g and not any(t in g for t in TURN), g
    g = aim("none", shape, "none")
    assert ("not plugged in" if shape == "square" else "No LAKE TV radio is fitted") in g, g
    assert "no station heard" not in g and "nothing came in" not in g, g
print("PASS no level and no radio are said, a silent channel is not claimed")

# No radio: said once, no key that cannot work, and what is known from before.
with tempfile.TemporaryDirectory() as d:
    card = Path(d) / "sdcard" / "tv"
    card.mkdir(parents=True)
    (card / "last.txt").write_text("1798000000 915 2 BAY\n")
    for f in ("rec-20261220-201500.lstv", "rec-20261221-190000.lstv", "snap-20261221-190500.jpg"):
        (card / f).write_bytes(b"")
    for shape in SHAPES:
        g = subprocess.check_output([exe, "tv", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-x", "~99",
                                     "-o", str(out / f"noradio-{shape}.bmp")], env=dict(base, LSSIM_TV="none"), text=True, cwd=d)
        assert "SEEN LAST" in g and "CH 2  BAY" in g and "915 MHz, " in g and "2 recordings, 1 picture" in g, (shape, g)
        if shape == "square":
            assert g.count("not plugged in") == 1 and "START" not in g and "plug in the" not in g, g
print("PASS without the radio: said once, no START, what was seen and kept before")

# A start that was refused stays on the page with its reason; one refused for memory is tried again, slowly.
for shape in SHAPES:
    def page(mode, wait):
        return subprocess.check_output([exe, "tv", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-x", wait, "-o", str(out / f"{mode}-{shape}.bmp")],
                                       env=dict(base, LSSIM_TV=mode), text=True)
    assert "Another app has the radio" in page("busy", "~99,~99"), shape
    g = page("nomem", "~90")
    assert "No memory free for the picture" in g and "listening" not in g, (shape, g)
    g = page("nomem", "~99,~99,~99")
    # The channel readout carries the frequency and the picture carries the listening state.
    assert "No memory free" not in g and "listening" in g and "915 MHz" in g and "listening on 915 MHz" not in g, (shape, g)
print("PASS a refused start says why and comes back when there is room")

# A station too far away sends broken packets only: that is said, and a silent channel does not say it.
for shape in SHAPES:
    for weak in (True, False):
        g = subprocess.check_output([exe, "tv", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-x", "~99", "-o", str(out / f"weak-{shape}.bmp")],
                                    env={**{k: v for k, v in base.items() if k != "LSSIM_TURN"}, "LSSIM_TV": "nosignal", "LSSIM_TV_WEAK": "01"[weak]}, text=True)
        assert "915 MHz" in g and "packets on 915 MHz" not in g, (shape, weak, g)
        assert ("TOO WEAK" in g and "only broken packets" in g) == weak and ("listening" in g) != weak, (shape, weak, g)
print("PASS broken packets alone are called too weak, silence is not")
