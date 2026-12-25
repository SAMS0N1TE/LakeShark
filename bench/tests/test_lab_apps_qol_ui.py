"""RF LAB and PACKET I/O (store apps): quality-of-life checks (lssim).
RF LAB with no radio, or one lost after a reading, says why and what to do;
PACKET I/O says its status in words and dBm, keeps the recorder and HEARD in
landscape, listens again after STOP, and a dim key does not stop it."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/lab-apps-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(app, name, script, frames, *args, radio="sim", again=False):
    cwd = out / name
    if not again:
        shutil.rmtree(cwd, ignore_errors=True)
    cwd.mkdir(parents=True, exist_ok=True)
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
g = grid("rflab", "rf-lost", "50:key=v;100:radio=none", 200)
assert ".STOPPED." in g and "OPENING" not in g, g
assert "! No radio: fit the LR2021 or plug in an SDR" in g, g
assert "PEAK" in g, g                       # the last reading stays below
print("PASS RF LAB says why it is not measuring")
# COMPARE: a run is taken, gets a name, is the base and is still there next time, also without a radio.
g = grid("rflab", "rf-runs", "60:key=a;420:key=m;426:dialogtext=WHIP;440:key=@up", 700)
assert re.search(r"= 1 RUN =", g) and re.search(r"WHIP +\[.*BASE", g) and re.search(r"NOW +\[", g), g
g = grid("rflab", "rf-runs", "60:key=@down;70:key=a", 460, again=True)
assert re.search(r"10 s, .*, again [+-]\d+\.\d", g), g
g = grid("rflab", "rf-runs", "", 60, radio="none", again=True)
assert "NOT MEASURING" in g and re.search(r"WHIP +\[.*BASE", g) and "No radio" in g, g
g = grid("rflab", "rf-runs", "30:key=@down;34:key=x", 60, again=True)
assert "0 RUNS" in g and "WHIP" not in g, g
print("PASS RF LAB keeps its runs")

# PACKET I/O: packets by length, in dBm, and a radio that listens by itself.
g = grid("packet_io", "pk-live", "20:rx=3;60:rx=2", 120)
assert "PACKETS, 1 LENGTH" in g and "SIM  433.920 MHz LoRa SF7 125 kHz" in g, g
assert "-100 dBm" in row_with(g, "8 BYTES") and "SIM-RX24" in g, g
assert "NO RADIO FOR THIS" in grid("packet_io", "pk-noradio", "", 60, radio="none")
assert "REC " in (g := grid("packet_io", "pk-rec", "20:key=r;30:rx=3", 90)) and " blocks" in g, g
print("PASS PACKET I/O status in words")

# STOP stays stopped until its owner says otherwise.
g = grid("packet_io", "pk-stop", "20:rx=2;50:key=x", 100)
assert ", STOPPED" in g, g
g = grid("packet_io", "pk-listen", "20:rx=2;50:key=x;70:key=x;90:rx=2", 120)
assert "STOPPED" not in g and "0 s ago" in g, g
print("PASS STOP and LISTEN AGAIN")

# A made-up sensor: the byte that counts, the packets it says were missed, and the checksum.
def crc(b):
    c = 0xFFFF
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = (c << 1 ^ 0x1021 if c & 0x8000 else c << 1) & 0xFFFF
    return bytes(b) + c.to_bytes(2, "big")
says = [crc([0xAA, 7, n + (n > 9) * 2, 100 + n * 5 % 9, n * 97 % 251, 1, 9]) for n in range(16)]
steps = ";".join("%d:packethex=%s" % (10 + 5 * i, b.hex()) for i, b in enumerate(says))
g = grid("packet_io", "pk-bytes", "8:packethex=00;" + steps + ";92:key=@down;93:key=@enter;94:key=@right;95:key=@right", 98)
assert "9 BYTES, " in g and "CRC-16 1021 holds, 2 not heard" in g and "BYTE 2 COUNTS BY 1" in g, g
g = grid("packet_io", "pk-only", "8:packethex=00;" + steps + ";92:key=@down;93:key=@enter;95:key=o", 98)
assert "WITH AA IN BYTE 0" in g, g
print("PASS PACKET I/O tells what the bytes are")

# Nothing goes on the air without a yes.
g = grid("packet_io", "pk-send", "20:rx=2;30:key=t;34:dialogtext=hello;40:dialogpick=0", 80)
assert "Sent" not in g and "SENDING" not in g, g
print("PASS PACKET I/O asks before it sends")
