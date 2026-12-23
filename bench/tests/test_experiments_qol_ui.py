"""EXPERIMENTS: every page, on every panel, opens on a page of its own and says
plainly what it has. Text is read off the simulator's cells."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/experiments-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
SHAPES = {"tall": [], "wide": ["-l"], "square": ["--corep4x"]}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "experiments", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=dict(base, **env), text=True)


# A sonde heard but never placed says so, and has nothing to go to.
g = grid("nofix", "-x", "@down,@down,@down,~2", LSSIM_RS41="1", LSSIM_RS41_NOFIX="1")
assert "RS41  N9999999" in g and "NO FIX YET" in g and "Heard, waiting for its GPS" in g, g
assert "BATTERY 2.9 V" in g and "ago" in g and "-1s ago" not in g, g
g = grid("nofix-go", "-x", "@down,@down,@down,~2,+g,~2", LSSIM_RS41="1", LSSIM_RS41_NOFIX="1")
assert "SONDE TARGET" not in g, g
print("PASS no-fix sonde")

# The grid's order, and the plate each page heads with before it is started.
PAGES = [("atemos", "GARMIN COLLARS"), ("aviation", "AIRCRAFT ANSWERING"), ("dfm17", "GRAW DFM BALLOONS"),
         ("loramon", "PACKETS HEARD"), ("lr433", "WHERE THEY ARE"), ("offset", "THIS BOARD SENDS THE TONE"),
         ("p25site", "P25"), ("pagers", "PAGING"), ("radar", "THIS BOARD SENDS THE TONE"),
         ("rs41", "VAISALA RS41 BALLOONS"), ("survey", "SIGNALS FOUND"), ("uat", "UAT, 978 MHz"),
         ("wisun", "UTILITY FRAMES"), ("zwave", "FRAMES")]
HINTS = re.compile(r"\b(press|tap|swipe|hold)\b", re.I)
for shape, args in SHAPES.items():
    for i, (name, head) in enumerate(PAGES):
        g = grid(name + "-" + shape, *args, "-x", ",".join(["@right"] * i + ["@enter", "~2"]))
        rows = [l[4:] for l in g.splitlines() if re.match(r"\s*\d+ ", l)]
        page = "\n".join(rows)
        assert head in page, "%s, %s: no %r\n%s" % (name, shape, head, page)
        if "BACK" in page:
            assert "START" in page, page
        else:            # a board with sheets has the keys there: press the first two
            script = ",".join(["@right"] * i + ["@enter", "~2"])
            for key, word in ((0, "BACK"), (1, "START")):
                said = grid(name + "-" + shape, *args, "-x", "%s,`d%d,~1" % (script, key))
                assert "deck: %s answered" % word in said, "%s, %s: no %s\n%s" % (name, shape, word, said)
        assert not HINTS.search(page), "%s, %s explains its own keys:\n%s" % (name, shape, page)
        # Nothing runs, so nothing may look heard.
        assert not re.search(r"\d+s ago", page), page
print("PASS every page idle, %d of them on %d panels" % (len(PAGES), len(SHAPES)))
