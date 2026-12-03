"""RF LAB and PACKET I/O (store apps): quality-of-life checks (lssim).
RF LAB with no radio, or one lost after a reading, says why and what to do;
PACKET I/O says its status in words and dBm, keeps the recorder and HEARD in
landscape, listens again after STOP, and a dim key does not stop it."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/lab-apps-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(app, name, script, frames, *args, radio="sim"):
    cwd = out / name
    shutil.rmtree(cwd, ignore_errors=True)
    cwd.mkdir(parents=True)
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", str(frames), "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": app, "LAPSIM_SCRIPT": script, "LAPSIM_CONSENT": "grant",
                                        "LAPSIM_RADIO": radio},
                                   text=True, cwd=cwd, stderr=subprocess.DEVNULL)


def row_with(g, word):
    return next(l for l in g.splitlines() if word in l)


# RF LAB: no radio names the way out, in full, not a lasting "looking for a radio".
g = grid("rflab", "rf-noradio", "", 80, radio="none")
assert "No radio: fit the LR2021 or plug in an SDR" in g, g
assert "NOT MEASURING" in g and "looking for a radio" not in g, g
# A radio lost after a reading: STOPPED and why on the rail, not OPENING.
g = grid("rflab", "rf-lost", "100:radio=none", 200)
assert ".STOPPED." in g and "OPENING" not in g, g
assert "! No radio: fit the LR2021 or plug in an SDR" in g, g
assert "PEAK" in g, g                       # the last reading stays below
print("PASS RF LAB says why it is not measuring")

# PACKET I/O: status in words; the last packet in dBm, not tenths.
g = grid("packet_io", "pk-live", "20:rx=3;60:rx=2", 120)
assert "PACKET I/O  SIM  " in g and " packets  0 replayed" in g, g
assert "8 bytes RX  -100.0 dBm" in g and "RSSI -1000" not in g, g
assert "CAPTURE none" in g and "state 0" not in g, g
assert "No supported packet radio fitted" in grid("packet_io", "pk-noradio", "", 60, radio="none")
assert "capture-" in (g := grid("packet_io", "pk-rec", "20:key=r;30:rx=3", 90)) and "  recording" in g, g
print("PASS PACKET I/O status in words")

# Landscape: the recorder and HEARD on the right, nothing over the keys.
g = grid("packet_io", "pk-land", "20:rx=3;60:rx=2", 120, "-l")
assert "-- RECORDER --" in row_with(g, "-- AIR -"), g
assert "SIM-RX24" in row_with(g, "-- LAST 8 bytes"), g
assert "R+---" not in g, g
print("PASS PACKET I/O landscape keeps the recorder and HEARD")

# STOP, then the same key listens again.
g = grid("packet_io", "pk-stop", "20:rx=2;50:key=x", 100)
assert "LISTEN" in row_with(g, "RF REPLAY"), g
g = grid("packet_io", "pk-listen", "20:rx=2;50:key=x;70:key=x;90:rx=2", 120)
assert "STOP" in row_with(g, "RF REPLAY") and "LISTEN" not in g, g
print("PASS STOP becomes LISTEN")

# A dim key (RF REPLAY with no capture, MARK with no recording) leaves it listening.
g = grid("packet_io", "pk-dimtx", "20:rx=2;30:key=b;31:key=m;50:rx=2", 90)
assert "STOP" in row_with(g, "RF REPLAY") and "LISTEN" not in g, g
assert "-100" in row_with(g, "\\ | /"), g
print("PASS a dim key does not stop the listening")
