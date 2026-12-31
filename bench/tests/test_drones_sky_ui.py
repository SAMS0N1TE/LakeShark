"""DRONES, REMOTE ID: where in the sky to look, against made-up drones whose
places are known (lssim_field.c, LSSIM_RID_FLY)."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get("LSSIM_TEST_OUT", Path(__file__).resolve().parents[1] / "build-blocks/drones-sky"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
base.update(LSSIM_RID_FLY="1", LSSIM_UNITS="ft")
SHAPES = {"up": [], "side": ["-l"], "square": ["--corep4x"]}


def grid(name, shape, keys, compass="HIGH", keys_first="3", **env):
    e = {k: v for k, v in dict(base, LSSIM_COMPASS_QUALITY=compass, **env).items() if v}
    return subprocess.check_output([exe, "drones", "--no-tabs", *SHAPES[shape], "-d", "-A", "100", "-k", keys_first, "-x", keys,
                                    "-o", str(out / f"{name}-{shape}.bmp")], env=e, text=True)


def row_of(g, text):
    return next(int(l[:4]) for l in g.splitlines() if text in l)


# B hovers 95 m up and 214 m south of the board: 312 ft, 0.13 mi, by its own height above take-off.
g = grid("hover", "up", "~60")
assert re.search(r"(69\d|70\d|71\d) ft S\b", g) and "312 ft above take-off" in g and "HOVERS" in g, g
assert "LEFT" in g or "RIGHT" in g, g
print("PASS the nearest drone, how far, how high and which height that is")

# A flies past the board 90 m to the south-east: 297 ft, whichever moment is looked at.
g = grid("pass", "up", "~60")
g = grid("pass", "up", f"~60,20:{row_of(g, 'LS-DEMO-001')},~2")
feet, off = map(int, re.search(r"passes (\d+) ft SE, \+-(\d+) ft, in \d:\d\d", g).groups())
assert abs(feet - 297) <= max(2 * off, 30) and off < 150, (feet, off)
print("PASS the course says how near it comes: %d ft +-%d, 297 is true" % (feet, off))

# E sends neither height nor pilot: no angle is made up for it.
g = grid("bare", "up", "~60")
g = grid("bare", "up", f"~60,20:{row_of(g, 'LS-DEMO-005')},~2")
assert "not known" in g and "height not sent" in g and "pilot's place not sent" in g, g
print("PASS no height sent, no angle shown")

# Without a compass to trust: the state is named, the bearing stands in degrees and north is up.
for quality, says in (("DISTURBED", "COMPASS DISTURBED"), ("UNCALIBRATED", "COMPASS NOT CALIBRATED")):
    for shape in SHAPES:
        g = grid("compass-" + quality.lower(), shape, "~60", quality)
        assert says in g, g
        assert "LOOK S" in g and "LEFT" not in g, g
print("PASS a compass that is not to be trusted is named and not used")

# No fix of its own: around the pilot, no direction to look in.
g = grid("nofix", "up", "~60", LSSIM_RID_NOFIX="1")
assert "AROUND ITS PILOT" in g and "LOOK" not in g and "NORTH UP" in g, g
print("PASS no fix here: drawn around the pilot")

# What a sky without a link is worth depends on who listened: never quiet on a board that hears nothing.
CLAIMS = {"none": ("NO RADIO LISTENING", None), "rid": ("REMOTE ID ONLY", "0:0"), "turn": ("QUIET, 6 OF 7 LISTENING", "0:0"),
          "all": ("SKY QUIET", "0:0")}
for heard, (claim, since) in CLAIMS.items():
    for shape in SHAPES:
        g = grid("claim-" + heard, shape, "~99", LSSIM_DW=heard, LSSIM_DV="home" if heard in ("turn", "all") else "", LSSIM_RID_FLY="", keys_first="1")
        assert claim in g, (heard, shape, g)
        for other, _ in CLAIMS.values():
            assert other == claim or other not in g, (heard, shape, other)
        assert ("No drone link heard" in g) == (heard == "all"), (heard, shape, g)
        assert bool(re.search(r"\bfor \d:\d\d", g)) == bool(since), (heard, shape, g)
        # Each silent source names the part it needs: 5.8 GHz a HackRF, the others the LoRa radio.
        assert ("no HackRF plugged in" in g) == (heard != "all"), (heard, shape, g)
        assert g.count("no LoRa radio fitted") == (4 if heard in ("none", "rid") else 0), (heard, shape, g)
print("PASS no radio, Bluetooth alone, a shared radio and every source each claim what they can")
