"""ROUTINES pages on a day played into the real service (lssim), on the tall
glass, sideways and on the 480x480 square."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

exe = str(Path(sys.argv[1]).resolve())
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
tmp = tempfile.TemporaryDirectory()
D = "@down,"
LAYOUTS = {"tall": [], "wide": ["-l"], "square": ["--corep4x"]}


def grid(script="", *args, seed=None, frames=None):
    cmd = [exe, "routines", "-d", "-o", "page.bmp", *args]
    if script:
        cmd += ["-x", script.strip(",")]
    if frames:
        cmd += ["-f", str(frames)]
    env = dict(base, **({"LSSIM_ROUTINES": seed} if seed else {}))
    return subprocess.check_output(cmd, env=env, text=True, cwd=tmp.name)


def on(g, text):
    """A tap on the row that shows this."""
    return "10:%d" % next(int(l[:4]) for l in g.splitlines() if text in l)


for name, a in LAYOUTS.items():
    g = grid("", *a)
    assert "Cameras downtown" in g and "[ARMED]" in g and "ran " in g and "1 mistake" in g, g
    # A rule that ran, with what each line said then and says now.
    # A small screen shows the last lines after some steps down.
    g = grid(D * 6 + "@enter", *a) + grid(D * 6 + "@enter," + D * 12, *a)
    for t in ("At the office", "RAN: arrived at office", "WHEN", "IT DID", "now: ", "YES", "DONE", "IF NOT, DO"):
        assert t in g, (name, t, g)
    # Its day, this moment and its last run, in clock times of the setting.
    # The down key goes on to the end of the page, below the last line that can be changed.
    g = "".join(grid(D * 6 + "@enter," + D * n, *a) for n in range(0, 27, 6))
    for t in ("LAST 24 HOURS", "ran 1 #", "IF IT HAPPENED NOW", "LAST RUN", "EACH TIME", "8:59a", "arrived at office"):
        assert t in g, (name, t, g)
    # Held back, with the reason.
    g = grid("+h", *a)
    assert "RESTING" in g and "more" in g and "Bodycam near" in g, (name, g)
    g = grid(D * 8 + "@enter,+d", *a, frames=60)
    assert "It would have run 3 times today" in g and "held back 1" in g and "WOULD RUN" in g, (name, g)
    assert "Bluetooth" in g and "7h12m" in g, (name, g)
    g = grid("+p", *a)
    assert "office" in g and "you are here" in g and "mi away" in g, (name, g)
print("PASS list, rule, history, dry run and places on three screens")
g = grid(D * 8 + "@enter")
assert "ran 3 ###" in g and "held back 1 x" in g and "It rests [" in g and "until 1:20p" in g and "resting 4m more" in g, g
base["LSSIM_24H"] = "1"
g = grid(D * 8 + "@enter")
assert "until 13:20" in g and "11:01 " in g, g
del base["LSSIM_24H"]
print("PASS a rule's day, its rest and its last run")

g = grid("", seed="new")
assert "TURN ON" in g and "OFF" in g and "[PAUSED]" in g and "RAN" not in g, g
# With no rules the page is the shelf of ready ones.
for name, a in LAYOUTS.items():
    g = grid("", *a, seed="empty")
    for t in ("no rules yet", "READY TO USE", "Make your own", "Warn me when a tracker follows", "detect tracker for 10m", "moving", "[sweep start camera"):
        assert t in g, (name, t, g)
    steps = g.replace("|]", "")                          # the battery drawing
    assert steps.count("[") == steps.count("]"), (name, g)      # a step is shortened, never cut open
    # A tap only looks at it: back, and nothing was kept.
    g = grid("@down,@enter", *a, seed="empty")
    assert "[READY]" in g and "Something follows me" in g and "Needs Bluetooth and GPS" in g and "NOT KEPT" not in g, (name, g)
    g = grid("@down,@enter,@esc", *a, seed="empty")
    assert "no rules yet" in g and "READY TO USE" in g, (name, g)
    # Switched on it is kept, and routines are offered to be turned on with it.
    g = grid("@down,@enter,+o", *a, seed="empty")
    assert "ROUTINES ARE OFF" in g, (name, g)
    faces = re.search(r"\|( *Turn them[^|]*)\| *\|? *(Leave them[^|]*)\|[^\n]*\n *\d+ \|([^|]*)\| *\|([^|]*)\|", g)
    assert faces, (name, g)
    assert " ".join((faces[1] + " " + faces[3]).split()) == "Turn them on", (name, g)
    assert " ".join((faces[2] + " " + faces[4]).split()) == "Leave them off", (name, g)
    g = grid("@down,@enter,+o,@enter,@esc", *a, seed="empty")
    assert "1 armed" in g and "[ARMED]" in g and "READY TO USE" in g and "Warn me when a tracker follows" not in g, (name, g)
g = grid("@down,@enter,+o,@down,@enter,@esc", seed="empty")
assert "[PAUSED]" in g, g
g = grid("@enter", seed="empty")
assert "New rule" in g and "[OFF]" in g, g
print("PASS nothing runs before it is turned on")

# A new rule is off, and one part changes by tapping it.
g = grid("+n,@enter")
assert "[OFF]" in g and "detect tracker" in g and "SWITCH ON" in g, g
WHEN = on(g, "|>detect tracker")      # the part OPEN would open
g = grid("+n,@enter," + WHEN)
assert "WHAT" in g and "WHILE YOU MOVE" in g and "SOMETHING ELSE" in g, g
g = grid("+n,@enter," + WHEN + ",+3")
assert "detect tracker moving" in g and "Kept" in g, g
# A time that can be left out: it comes in at a usual value and goes again.
g = grid("+n,@enter," + WHEN + ",+2")
assert "By 10 min" in g and "10m" in g, g
assert re.search(r"\|\| +Leave it +\|[^\n]*\n[^\n]*\|\| +out +\|", g), g
g = grid("+n,@enter," + WHEN + ",+2,@right,@esc")
assert "detect tracker for 20m" in g, g
g = grid("+n,@enter," + WHEN + ",+2,@down,@down,@down,@down,@enter")
assert "detect tracker for" not in g and "AT ONCE" in g, g
print("PASS a rule is built and changed part by part")

# Not whole yet: it says what is missing and the last one stays.
half = "+n,@enter,+a,@enter,@enter,+b"
g = grid(half)
assert "NOT KEPT YET" in g and "not finished" in g and "last one stays in use" in g, g
g = grid(half + ",+b")
assert "DISCARD UNFINISHED EDITS?" in g and "NOT KEPT YET" in g, g
assert re.search(r"\| +Keep +\|\| +Discard +\|[^\n]*\n[^\n]*\| +editing +\|\| +edits +\|", g), g
for cancel in ("@enter", "@esc"):
    g = grid(half + ",+b," + cancel)
    assert "DISCARD UNFINISHED EDITS?" not in g and "NOT KEPT YET" in g and "+- IF" in g, g
g = grid(half + ",+b,@down,@enter")
assert "New rule" in g and "NOT KEPT" not in g and "[OFF]" in g, g
g = grid(half + ",+u")
assert "NOT KEPT" not in g and "+- IF" not in g, g
print("PASS a half made rule never replaces a whole one")

# Back from a rule the list stands at that rule, on every glass; back from a
# line the rule stands at that line.
for name, a in LAYOUTS.items():
    assert "Night scan" in grid(D * 11 + "@enter,@esc", *a) and "Pressure falling" in grid(D * 9 + "@enter,@esc", *a), name
g = grid(D * 6 + "@enter," + D * 7 + "@enter,@esc", "--corep4x")
assert "WHEN IT IS OVER" in g, g
print("PASS going back keeps your place")
