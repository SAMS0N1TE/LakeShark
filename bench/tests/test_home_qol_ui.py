"""HOME: an initial typed again steps to the next item with that initial."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/home-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def screen(name, *args):
    return subprocess.check_output([exe, "home", "-d", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


def where(g):
    """The folder HOME is in, from its path line."""
    m = re.search(r"RADIO / ([A-Z][A-Z -]*[A-Z])", g)
    return m.group(1) if m else None


def title(g):
    row0 = next(l for l in g.splitlines() if l.lstrip().startswith("0 "))
    return row0.split("LAKESHARK", 1)[1].strip()


# RADIO holds RECEIVERS SPECTRUM CAPTURE SUB-GHZ RF LABS FREQS: S once is
# SPECTRUM, S again SUB-GHZ, a third time SPECTRUM again.
for keys, folder in (("s", "SPECTRUM"), ("ss", "SUB-GHZ"), ("sss", "SPECTRUM")):
    for land in ([], ["-l"]):
        g = screen("find-" + keys + ("-land" if land else ""), *land,
                   "-x", "@f1,+%s,@enter,~3" % keys)
        assert where(g) == folder, (keys, where(g))
print("PASS a repeated initial steps through the items with it")

# Past the last match it comes round again: from RECEIVERS, R is RF LABS
# and R twice is RECEIVERS.
g = screen("find-wrap", "-x", "@f1,+rr,@enter,~3")
assert where(g) == "RECEIVERS", where(g)
print("PASS the initial wraps round")

# An initial on an app opens it: FREQS is RADIO's only F.
g = screen("find-app", "-x", "@f1,+f,@enter,~3")
assert title(g) == "FREQS", title(g)
print("PASS an initial lands on an app too")

g = screen("hint", "-l")
assert "A-Z jump" in g, g
print("PASS the landscape hint names A-Z")
