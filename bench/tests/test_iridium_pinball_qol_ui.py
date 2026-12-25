"""IRIDIUM BURSTS and PINBALL (store apps): quality-of-life checks (lssim).
IRIDIUM listens as soon as it is open, takes no carrier for a satellite and
says what it hears meanwhile; PINBALL's title says what the radios hear, and the
keyboard's keys are in OPTIONS."""
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/iridium-pinball-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(app, name, script, frames, *args, kept=None, **env):
    cwd = out / name
    shutil.rmtree(cwd, ignore_errors=True)
    cwd.mkdir(parents=True)
    if kept:
        (cwd / kept[0]).parent.mkdir(parents=True)
        (cwd / kept[0]).write_bytes(kept[1])
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": script, "LAPSIM_CONSENT": "grant",
                                        "LAPSIM_RADIO": "sim", **env},
                                   text=True, cwd=cwd, stderr=subprocess.DEVNULL)


def screen(g):
    return "\n".join(l for l in g.splitlines() if not l.startswith("[app "))


# IRIDIUM listens from the start. The simulator's carriers are no satellite: no
# call is counted, and the page says how long it has listened and the noise.
for name, args in (("ir-live", ()), ("ir-live-land", ("-l",)), ("ir-live-square", ("--corep4x",))):
    g = screen(grid("iridium", name, "", 300, *args))
    assert "LISTENING FOR THE FIRST ONE" in g and "on the channel, noise -" in g, g
    assert "SKY: 0 HEARD NOW" in g and "0 calls so far" in g and "+50k" in g, g
print("PASS IRIDIUM listens from the start and counts no carrier as a satellite")
g = screen(grid("iridium", "ir-none", "", 60, LAPSIM_RADIO="none"))
assert "No radio: fit the LR2021 or plug in an SDR" in g, g
g = screen(grid("iridium", "ir-back", "60:radio=none;200:radio=sim", 330))
assert "*LIVE*" in g, g
print("PASS IRIDIUM names what is missing and comes back by itself")

# A pass kept with a later clock than now (the clock was changed) has no age.
def passes(*when):
    body = b"".join(struct.pack("<If4H4B", w, 0, 900, 40, 30, 400, 55, 4, 20, 1) for w in when)
    h = 2166136261
    for c in body:
        h = (h ^ c) * 16777619 & 0xffffffff
    return b"LSAV" + struct.pack("<4I", 1, 1, len(body), h) + body


now = 1792756800                 # the simulator's clock: 23 Oct 2026, 12:00
later = ("sdcard/apps_data/iridium/save_passes", passes(now + 30 * 86400, now - 2 * 86400 - 7200))
g = screen(grid("iridium", "ir-later", "10:key=v;20:key=v", 60, kept=later))
assert "PASSES HEARD: 2" in g and g.count("earlier") == 1 and "10:00 -2d" in g and "49710" not in g, g
print("PASS IRIDIUM gives no age to a pass later than the clock")

# PINBALL: the title names the machines, what the radios hear and its keys, and
# no keyboard's keys; those are in OPTIONS.
for name, args in (("pb-title", ()), ("pb-title-land", ("-l",)), ("pb-title-square", ("--corep4x",))):
    g = screen(grid("pinball", name, "", 10, *args))
    for word in ("REEF CLUB", "ION STORM", "NORMAL", "PLAY", "CAUGHT 0", "OPTIONS", "AIR  ", "MESH  "):
        assert word in g, (name, word, g)
    for word in ("ENTER", "Z A M L", "TOP LEFT", "SHAKE"):
        assert word not in g, (name, word)
g = screen(grid("pinball", "pb-options", "2:key=o", 10))
assert "KEYBOARD" in g and "ENTER  SPACE" in g and "LEFT FLIPPER" in g, g
g = screen(grid("pinball", "pb-title-top", "2:key=2;3:key=v", 10))
assert "[TOP]" in g, "the view key does not name the view"
print("PASS PINBALL title without a key list, OPTIONS with it")
