"""HOME: an initial typed again steps to the next item with that initial."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/home-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def screen(name, *args):
    return subprocess.check_output([exe, "home", "-d", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


def title(g):
    row0 = next(l for l in g.splitlines() if l.lstrip().startswith("0 "))
    return row0.split("0 ", 1)[1].replace("LAKESHARK", "").replace("< HOME", "").strip()  # a long title takes the brand's place


# RADIO opens with RECEIVER selected. R jumps to RADIO, wraps back to
# RECEIVER, then advances to RADIO again.
for keys, app in (("r", "RADIO"), ("rr", "RECEIVER"), ("rrr", "RADIO")):
    for land in ([], ["-l"]):
        g = screen("find-" + keys + ("-land" if land else ""), *land,
                   "-x", "+1,+%s,@enter,~3" % keys)
        assert title(g) == app, (keys, title(g))
print("PASS a repeated initial cycles through matching RADIO apps and wraps")

# An initial on an app opens it: FREQS is RADIO's only F.
g = screen("find-app", "-x", "+1,+f,@enter,~3")
assert title(g) == "FREQS", title(g)
print("PASS an initial lands on an app too")

base["LSSIM_KEYPAD"] = "1"
g = screen("keys", "-l", "-x", "@f10")
del base["LSSIM_KEYPAD"]
assert "KEYS" in g and "A-Z" in g, g
print("PASS F10 names A-Z")
