"""MESHTASTIC (store app): quality-of-life checks (lssim). CHAT says what the
radio is doing, a tap on a dim key says why it is off, hints name MORE >
OPTIONS, the strip says BACK when its middle goes back, cut hints fit."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/meshtastic-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}


def grid(name, script="", *args):
    return subprocess.check_output([exe, "lap", "-A", "40", "-f", "30", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, "LAPSIM": "meshtastic", "LAPSIM_SCRIPT": script},
                                   text=True, cwd=out, stderr=subprocess.DEVNULL)


def rows(g):
    return [line[4:] for line in g.splitlines()[2:] if line[:4].strip().isdigit()]


# CHAT's empty page says what the radio does, as the title bar does.
g = grid("chat")
assert "Listening on 906.875 MHz" in g and "LISTENING" in g, g
g = grid("busy", "0:radio=none")
assert "RADIO BUSY" in g and "Radio busy: RADIOS on the top bar" in g and "Listening on" not in g, g
g = grid("scan", "10:key=5;12:key=g;14:key=1")
assert "SCAN has the radio" in g and "Listening on" not in g, g
print("PASS CHAT says busy / scanning / listening")

# A tap on the dim SEND (TRANSMIT off) says why and where to turn it on.
r = rows(grid("keys"))
key_row = next(i for i, line in enumerate(r) if "SEND" in line and "QUICK" in line)
col = r[key_row].index("SEND") + 1
g = grid("tap-send", "", "-x", "%d:%d,~2" % (col, key_row))
assert "SEND: TRANSMIT is off: MORE > OPTIONS > TRANSMIT" in g, g
assert "Turn TRANSMIT on in MORE > OPTIONS to talk." in g and "(OPTIONS)" not in g, g
print("PASS a dim key says why")

# The strip's middle reads BACK over an open page, the tab count otherwise.
g = grid("chats", "10:key=c")
assert "CHATS" in g and "BACK" in g, g
g = grid("langs", "10:key=6;11:key=x")
assert "LANGUAGES" in g and "MORE LANGUAGES" in g and "6/6" not in g, g
g = grid("nodes", "10:key=2")
assert "2/6" in g, g
print("PASS the strip says BACK")

# Hints that used to run past the panel edge fit inside it (portrait).
for name, script, text in (("wpt", "10:key=3;11:key=j", "Mesh waypoints land here and on the MAP."),
                           ("scanpage", "10:key=5", "PIN, ENTER or a 2nd tap: listen on one row."),
                           ("map", "10:key=3", "Needs GPS or MORE > OPTIONS > POSITION")):
    line = next(l for l in rows(grid(name, script)) if text in l)
    assert line.rstrip().endswith("|") and line.index(text) + len(text) < len(line.rstrip()) - 1, line
g = grid("tx")
assert "tx0.0%" in g, g
print("PASS hints fit, airtime is a percent")


# The primary mesh is followed while the app runs: switched to Meshtastic
# (MESH OPTIONS or the console), it keeps running after it is left; switched
# back to MeshCore, it lets the radio go, open or in the background.
def services(script, frames="520"):
    r = subprocess.run([exe, "lap", "-A", "40", "-f", frames, "-d", "-o", str(out / "svc.bmp")],
                       env={**base, "LAPSIM": "meshtastic", "LAPSIM_SCRIPT": script},
                       text=True, cwd=out, capture_output=True)
    return [ln for ln in r.stderr.splitlines() if ln.startswith(("services count", "service id"))]

got = services("5:services;30:primary=meshtastic;200:services;300:primary=meshcore;500:services")
assert got == ["services count=0", "services count=1",
               next(ln for ln in got if ln.startswith("service id=meshtastic shown=1")),
               "services count=0"], got
got = services("30:primary=meshtastic;200:hide;500:services")
assert any(ln.startswith("service id=meshtastic shown=0") for ln in got), got
got = services("30:primary=meshtastic;200:hide;250:services;300:primary=meshcore;500:services")
assert sum(ln.startswith("service id=meshtastic") for ln in got) == 1, got
print("PASS the app follows the primary mesh, shown and in the background")

# The picker accepts only the app's copy of the firmware's phrases.
def quick(name, keys):
    g = subprocess.check_output([exe, "lap", "-f", "6", "-d", "-x", keys, "-o", str(out / (name + ".bmp"))],
                                text=True, cwd=out, stderr=subprocess.STDOUT, errors="replace",
                                env={**base, "LAPSIM": "meshtastic", "LSSIM_LAYOUT": "1"})
    assert "simulator contract: lap_picker_add" not in g, g
    return g.rsplit("layout-frame ", 1)[-1]


def quick_page(g, page, phrase):
    assert re.search(rf"(?m)^ *\d+ +QUICK REPLY \(SENT IN SPANISH\) +{page + 1}/3 *$", g), g
    assert phrase in g, g
    hits = [int(i) for i in re.findall(r"(?m)^layout-hit (\d+)$", g)]
    assert hits == list(range(page * 16, page * 16 + 16)), g


arm = "44:66,~3,6:55,~3,6:63,~3,10:61,~3"      # MORE, OPTIONS, TRANSMIT, then its heading closes it
g = quick("quick-armed", arm + ",+q,~3")
assert "TX ARMED" in g, g
quick_page(g, 0, "Thanks")
print("PASS QUICK lists its phrases")

# Both entry points expose all 48 phrases with TRANSMIT off.
for entry, keys in (("key", "+q,~3"), ("tap", "20:66,~3")):
    for page, phrase in enumerate(("Thanks", "On my way", "Back online")):
        g = quick(f"quick-{entry}-{page}", keys + ",@pgdn" * page + ",~3")
        quick_page(g, page, phrase)
        assert "RX ONLY" in g and "TX ARMED" not in g, g
g = quick("quick-refused", "+q,~3,44:55,~3")
assert "RX ONLY" in g and "TRANSMIT is off" in g and "TX ARMED" not in g and "MESSAGE TO EVERYONE" not in g, g
print("PASS QUICK opens with TRANSMIT off and sends nothing")
