"""The CoreP4X face (45x27, no keyboard) of SUB-GHZ and the other radio tools:
what a page offers when it cannot run, that its keys answer, and that no row
goes to a tip (lssim)."""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

exe = os.path.abspath(sys.argv[1])
TIPS = ("Tap one", "Tap a ", "Press RECORD", "Press START", "SETTINGS > Radio")


def grid(app, script="", **env):
    keep = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
    with tempfile.TemporaryDirectory() as d:
        args = [exe, app, "--corep4x", "-d", "-A", "60", "-f", "6"]
        if script:
            args += ["-x", script]
        out = subprocess.run(args + ["-o", "x.bmp"], cwd=d, env={**keep, **env},
                             capture_output=True, text=True, errors="replace", timeout=60).stdout
    for tip in TIPS:
        assert tip not in out, (app, script, tip, out)
    return out


# SUB-GHZ: the home names the radio and the last capture; READ listens at once.
g = grid("subghz")
assert "RTL-SDR OOK" in g and "LAST 433.920" in g and "READ" in g and "ANALYZER" in g, g
assert "LIVE" in grid("subghz", LSSIM_SUBGHZ_LIVE="1")
assert "LISTENING" in grid("subghz", "8:19,~4")
assert "CAPTURE #" in grid("subghz", "20:12,~2")
# RECORD RAW on a radio that cannot: one key, and it mends it.
g = grid("subghz", "30:19,~2", LSSIM_SUBGHZ_SRC="lora")
assert "USE RTL-SDR" in g, g
assert "USE RTL-SDR" not in grid("subghz", "30:19,~2,22:9,~2", LSSIM_SUBGHZ_SRC="lora")
# A swipe goes to the next place, and stays put while a recording is armed.
assert "RECORD RAW" in grid("subghz", "S35:15>10:15,~2,S35:15>10:15,~2")
g = grid("subghz", "30:19,~2,38:24,~2,S35:15>10:15,~2")
assert all(label in g for label in ("RECORD RAW", "RECORDING", "STOP", "ARMED")), g
print("PASS SUB-GHZ on the square face")

# SWEEP: one START, what the last session held, and a tap on a contact hunts it.
g = grid("sweep")
assert "NOT LISTENING" in g and "START" in g and "TRACKER" in g, g
g = grid("sweep", LSSIM_WIFI="none")
assert "NO WI-FI ADD-ON" in g and "START" not in g and "BAND SWEEP" in g, g
assert "ANALYZER" in grid("sweep", "20:24,~3", LSSIM_WIFI="none")
g = grid("sweep", LSSIM_WIFI="none", LSSIM_LORA_ROM="1", LSSIM_SWEEP_READER="1")
assert "31 channels" in g and "STOP" in g, g
sim = {"LSSIM_SWEEP": "1", "LSSIM_SWEEP_RADAR": "1"}
g = grid("sweep", **sim)
assert "NEW 15" in g and "most at once 15" in g and "STOP" in g, g
hunt = grid("sweep", "20:13,~2", **sim)
assert "FIND" in hunt and "-60 s" in hunt, hunt
other = grid("sweep", "20:13,~2,S30:10>10:10,~2", **sim)
assert "FIND" in other and other.split("dBm")[0] != hunt.split("dBm")[0], other
assert "STOP" in grid("sweep", "20:13,~2,`l,~2", **sim)      # back is the list
g = grid("sweep", "35:24,~2", **sim)
assert "15 HEARD" in g and "NEAREST" in g and "START" in g, g
print("PASS SWEEP on the square face")

# LORA LABS: the channel over the labs, LISTEN in each lab, a packet per tap.
air = {"LSSIM_LABS_AIR": "1"}
g = grid("labs", **air)
assert "MESH HAS THE RADIO" in g and "mesh US" in g and "Six labs" not in g, g
g = grid("labs", "20:9,~3", **air)
assert "PACKETS MESH HAS" in g and "pauses mesh" in g, g
assert "GFSK MESH HAS" in grid("labs", "20:9,~3,S30:10>10:10,~3", **air)
heard = "20:9,~3,38:24,~120"
g = grid("labs", heard, **air)
assert "CAUGHT" in g and "relay" in g and "mesh is paused" in g, g
first = grid("labs", heard + ",20:9,~2", **air)
assert "PACKET 1 OF" in first, first
g = grid("labs", heard + ",20:9,~2,S30:14>10:14,~2", **air)
assert "PACKET " in g and g.split("MHz")[0] != first.split("MHz")[0], g
g = grid("labs", heard + ",20:9,~2,`l,~2", **air)
assert "CAUGHT" in g and "PACKET " not in g, g
assert "MESH HAS THE RADIO" in grid("labs", heard + ",38:24,~2,`l,~2", **air)
assert "COMPASS SETUP" in grid("labs", "20:23,~3,5:24,~3", **air)
lr = {"LSSIM_LORA": "lr2021", "LSSIM_LR2021": "1", "LSSIM_LRIQ": "1", "LSSIM_LR_AIR": "1"}
g = grid("lorasniff", "~4", **lr)
assert "8 CHANNELS" in g and "STOP" in g and "PLAN" in g and "SAVE" in g and "MORE" not in g, g
sheet = grid("lorasniff", "~4,`b,`p360:440,~20", **lr)   # OPTIONS is in the overflow sheet
assert "SNIFF OPTIONS" in sheet and "SIGNAL FLOOR" in sheet, sheet
assert re.search(r"\| *SAVE *\|.*\n *\d+ .*\| *off *\|", sheet), sheet
assert "|  SENDERS" in grid("lorasniff", "S35:12>10:12,~3", **lr)     # sideways: the next page
g = grid("lorasniff", "~2,20:8,~2")
assert "channel 3 of 8" in g and "918.875" in g, g          # a tap picks the SX1262's channel
g = grid("zigbee", "~200", **lr)
assert "ENERGY ON EVERY CHANNEL" in g and "STOP" in g and "CH >" in g and "MORE" not in g, g
assert "|  NETWORKS" in grid("zigbee", "~200,S35:12>10:12,~3", **lr)
g = grid("zigbee")
assert "ZIGBEE needs the LR2021 radio" in g, g
bare = {"LSSIM_NO_LORA": "1", "LSSIM_RTL": "absent", "LSSIM_WIFI": "none"}       # a board with none of it
g = grid("lorasniff", "~200", **bare)
assert "No LoRa radio answers" in g and "no radio" in g, g
g = grid("zigbee", "~10", **bare)
assert "ZIGBEE needs the LR2021 radio" in g and "SX1262" not in g, g
g = grid("labs", "~10", **bare)
assert "NO LORA RADIO" in g and "SX1262" not in g and "dBm" not in g and "RADIOS" in g, g
g = grid("labs", "20:9,~3", **bare)
assert "PACKETS NO LORA RADIO" in g and "LISTEN" not in g and "RADIOS" in g, g
assert "not fitted" in grid("labs", "20:9,~3,20:24,~3", **bare)
print("PASS LORA LABS on the square face")

# WARDRIVE: the drive with its finds by kind, START over the last drive's road,
# every page a sideways swipe away and nothing the list hides from a finger.
clear = "~170"                                               # past the alert notice
g = grid("wardrive", clear)
assert "REC " in g and "FOUND" in g and "NEWEST" in g and "STOP" in g and "mph" in g, g
assert "NO WI-FI ADD-ON" in grid("wardrive", clear, LSSIM_WIFI="none")
g = grid("wardrive", "+s,~170")
assert "LAST DRIVE" in g and "START" in g and "GPS ONLY" in g and "2.4 mi" in g, g
off = grid("wardrive", "+s,~170,15:17,~2")
assert off.count("off") == g.count("off") + 1, off           # BT is not listened for
g = grid("wardrive", "+s,~170", LSSIM_WIFI="none")
assert "NO WI-FI ADD-ON" in g and g.count("no radio") == 3, g
left = "S38:14>8:14,~3"
g = grid("wardrive", clear + "," + left)
assert "SORT" in g and "loudest at" in g, g
assert "OPEN WI-FI" in grid("wardrive", "+3," + clear + ",8:24,~2,8:24,~2")
assert "BY KIND" in grid("wardrive", ",".join([clear, left, left]))
assert "5-9 of 10" in grid("wardrive", "+4," + clear + ",S20:20>20:12,~3")
assert "FLIPPER ZERO" in grid("wardrive", "+4," + clear + ",S20:20>20:12,~3,10:18,~3")
g = grid("wardrive", "+4," + clear + ",+a,~3")
assert "TEST" in g and "BANNER+BUZZ" in g and "10 on" in g, g
assert "9 on" in grid("wardrive", "+4," + clear + ",+a,~3,6:3,~3")
g = grid("wardrive", ",".join([clear, left, left, left]))
assert "USB SDR" in g and "AUTO" in g, g
assert "COVERAGE" in grid("wardrive", ",".join([clear, left, left, left, left, "22:24,~3"]))
g = grid("wardrive", "+s,~170,+d,~10")
assert "SAVED DRIVES" in g and "636 found" in g and "28 targets" in g and "CLOSE" not in g, g
assert "LAST DRIVE" in grid("wardrive", "+s,~170,+d,~10,`l,~10")          # back is a swipe
g = grid("wardrive", "+s,~170,+d,~10,15:3,~60")
assert "SLOWER" in g and "FASTER" in g and "END" in g, g
print("PASS WARDRIVE on the square face")

# METERS: the register and its use, the next meter a swipe or a tap away.
g = grid("meters")
assert "* HOUSE" in g and "4 METERS" in g and "an hour" in g and "last " in g and "most " in g, g
assert "+260 a day" in grid("meters", "S38:8>8:8,~3") and "+260 a day" in grid("meters", "10:16,~3")
assert "NOT LISTENING" in grid("meters", "5:24,~3")
g = grid("meters", LSSIM_METERS_HELD="1")
assert "CANNOT LISTEN" in g and "stop SUB-GHZ WATCH" in g and "HOUSE" in g, g
g = grid("meters", LSSIM_METERS_EMPTY="1")
assert "NO METER YET" in g and "bursts" in g and "read" in g and "LEVEL" in g, g
g = grid("meters", "~10", **bare)
assert "NO RTL-SDR" in g and "PICK RADIO" in g and "HOUSE" in g and "LISTEN" not in g and "912.6" not in g, g
g = grid("meters", "~10", LSSIM_METERS_EMPTY="1", **bare)
assert "NO RTL-SDR" in g and "PICK RADIO" in g and "bursts" not in g and "hears" not in g, g
print("PASS METERS on the square face")

# RF SURVEY: the plan on a card with no walk, then the last walk, the heat
# after one, the other pages sideways. The simulator's card outlives a run.
card = Path(re.search(rb"[\x20-\x7e]+sim-sd/rfsurvey(?=\0)", Path(exe).read_bytes())[0].decode())
for f in card.glob("rfs_*"):
    f.unlink()
g = grid("rfsurvey", LSSIM_GPS_AT="28.54,-81.38")
assert "PAGERS" in g and "no surveys saved" in g and "28.5400 N 81.3800 W" in g and "PLAN" in g and "82 ft cells" in g and "START" in g, g
walked = {"LSSIM_RFS": "1"}
g = grid("rfsurvey", **walked)
assert "PEAK 152.0075" in g and "1.29 mi" in g and " ft" in g and "SIM POSITION" in g, g
g = grid("rfsurvey")
assert "PAGERS" in g and "LAST SURVEY" in g and "82 ft cells" in g and "START" in g, g
g = grid("rfsurvey", "S35:8>10:8,~3", **walked)
assert "|  CHANNELS" in g and "152.2400" in g, g
assert "ON THE CARD" in grid("rfsurvey", "S35:8>10:8,~3,S35:8>10:8,~3", **walked)
g = grid("rfsurvey", "~10", LSSIM_RFS="live")
assert "STOP" in g and "PEAK" in g, g
g = grid("rfsurvey", **bare)
assert "SIM" in g and "pretend" in g, g                     # nothing to measure with, and it says so
print("PASS RF SURVEY on the square face")

# MIX-RF: the deck of three radios, a page each, sideways for the next.
g = grid("mixrf")
assert "CC1101" in g and "NRF24" in g and "ST25R" in g and "RECEIVE" in g, g
g = grid("mixrf", "S35:12>10:12,~3")
assert "LAST CATCH" in g and "MHz" in g and "HOLD" in g, g
g = grid("mixrf", "38:3,~3")
assert "ST25R3916" in g and "looks for a card" in g and "READ" in g, g
g = grid("mixrf", LSSIM_MIXRF="none")
assert g.count("no answer") == 3 and "not found" in g and "LOOK" in g, g
print("PASS MIX-RF on the square face")

# Check a toggle, both directions of the level control, units and paging.
opened = "+o,~3"
g = grid("rfsurvey", opened)
opts = g.split("RF SURVEY OPTIONS", 1)[1]
assert all(label in opts for label in ("1/3", "ROW EVERY", "66 feet", "GROUND")), g
assert all(word not in g for word in ("PAGE UP", "PAGE DN", "::::", "< BACK")), g
g = grid("rfsurvey", opened + ",30:20,~3")
assert re.search(r"\| *GROUND *\|.*\n *\d+ .*\| *off *\|.*WALKED", g), g
more = opened + ",S40:20>8:20,~5"
g = grid("rfsurvey", more)
opts = g.split("RF SURVEY OPTIONS", 1)[1]
assert all(label in opts for label in ("2/3", "HEAT CELL", "82 feet", "DWELL", "CUSTOM LOW", "10 dB")), g
g = grid("rfsurvey", more + ",S40:20>8:20,~5")
opts = g.split("RF SURVEY OPTIONS", 1)[1]
assert "3/3" in opts and "USE CUSTOM" in opts and "10 dB" not in opts, g
assert "GROUND" in grid("rfsurvey", more + ",S8:20>40:20,~5")
assert "92 feet" in grid("rfsurvey", more + ",20:20,~3")
assert "72 feet" in grid("rfsurvey", more + ",2:20,~3")
assert "20 metres" in grid("rfsurvey", opened, LSSIM_UNITS="m")
g = grid("rfsurvey", "+r,~3")
assert "SX1262" in g and "selected" in g and "split" not in g, g
g = grid("rfsurvey", "+r,~3", **bare)
# The LoRa slot and both survey modes are visible together, all unavailable.
rows = {int(s[:3]): s[4:] for s in g.splitlines() if s[:3].strip().isdigit()}
for y, col, label, reason in ((20, 24, "LoRa", "No chip"),
                              (24, 24, "LORA SWEEP", "No LoRa"),
                              (24, 36, "LR2021 IQ", "No LoRa")):
    assert rows[y][col:col+11].strip("| ") == label, g
    assert rows[y+1][col:col+11].strip("| ") == reason, g
assert "SX1262" not in g and "selected" not in g, g
assert "OPTIONS / RTL-SDR" in grid("falls", "+o,~3")
g = grid("falls", "+o,~3", **bare)
assert "FALLS OPTIONS" in g and "RTL-SDR" not in g, g
g = grid("rfsurvey", "+b,~3,@down,@down")
assert re.search(r"\| *PUBLIC UHF\|.*\n *\d+ .*\|16 cells \|", g), g
g = grid("rfsurvey", "+b,~3,@down,@down,@enter")
assert "PUBLIC UHF" in g and "PLAN    16 ch" in g and "SPAN    451-469" in g, g
g = grid("rfsurvey", "+b,~3,@down,@down,@enter,+2,~3")
assert all(label in g for label in ("CHANNELS", "450.0-470.0", "450.6250", "1250.0 kHz")), g
for app in ("labs", "sweep"):
    assert "SX1262" not in grid(app, **bare), app
print("PASS the shared lists on the square face")
