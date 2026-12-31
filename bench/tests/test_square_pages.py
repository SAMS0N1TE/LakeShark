"""Pages of the square face (CoreP4X) by what they say: a script of taps, swipes
and sheet keys, then the words that must and must not be on the glass.
Usage: test_square_pages.py LSSIM"""
import concurrent.futures as cf
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
# app, environment, script, words to find, words that must be gone
CASES = [
    # MESH: one key starts it, the line to type on, a node by one tap, sideways the next node
    ("mesh", {}, "`d1", ["START MESH", "OFFLINE"], ["OPTIONS starts", "ARM TX"]),
    ("mesh", {}, "`d1,20:25", ["#public _", "ARM TX"], ["START MESH", "TAP TO TYPE"]),
    ("mesh", {}, "20:25,+hi,@enter", ["kept: ARM TX, then SEND"], []),
    ("mesh", {}, "`d2,40:25", ["#public _", "ARM TX"], ["ARMED"]),
    ("mesh", {}, "S30:10>10:10", ["CHANNEL NOW", "N0CALL"], ["twice"]),
    ("mesh", {}, "35:3", ["CHANNEL NOW"], []),
    ("mesh", {}, "S30:10>10:10,20:10", ["MESSAGE", "INSPECT", "2 / 6"], []),
    ("mesh", {}, "S30:10>10:10,20:10,S30:10>10:10", ["HARBOR ROOM", "3 / 6"], ["N0CALL"]),
    ("mesh", {"LSSIM_INBOX": "1"}, "S30:2>10:2", ["2/5"], []),
    ("mesh", {"LSSIM_NO_LORA": "1"}, "~1", ["NO LORA RADIO", "RADIOS", "bringing the handheld"], ["START", "0.000", "SF0", "OFFLINE"]),
    ("mesh", {"LSSIM_NO_LORA": "1"}, "20:24,~1", ["LAKESHARK  RADIOS"], []),
    ("mesh", {"LSSIM_NO_LORA": "1", "LSSIM_W16": "1"}, "~1", ["LISTEN", "on the W16"], ["START MESH", "NO LORA RADIO"]),
    ("home", {"LSSIM_NO_LORA": "1", "LSSIM_W16": "1"}, "~1", ["LAKE TV", "W16 ready", "RADIO"], []),
    ("home", {"LSSIM_NO_LORA": "1"}, "~1", ["RADIO"], ["LAKE TV"]),
    ("learn", {}, "~20", ["Bluetooth, up to date", "36 signals", "SORT", "SYNC"], ["no link"]),
    ("learn", {}, "~20,20:8,~3", ["HOURS", "BURSTS", "OPEN IN", "IGNORE"], ["36 signals"]),
    ("learn", {"LSSIM_LEARN": "none"}, "~5", ["no link to the 1W", "IN NODE"], ["BLUETOOTH"]),
    ("rtltcp", {"LSSIM_NO_LORA": "1", "LSSIM_RTLTCP": "none"}, "~1", ["24 to 1766 MHz", "Plug an RTL-SDR into the USB-A port"], ["LR2021", "2740"]),
    ("rtltcp", {"LSSIM_NO_LORA": "1", "LSSIM_RTLTCP": "off"}, "~1", ["RTL-SDR", "on USB"], ["LR2021", "not there"]),
    ("store", {"LSSIM_WIFI": "none", "LSSIM_STORE_OFFLINE": "1"}, "~4", ["NO WI-FI ADD-ON", "none on the card"], ["MINE"]),
    # CHAT: OK on the glass keyboard sends, and a refusal keeps the words beside SEND
    ("chat", {}, "20:24,+hello,@enter,~3", ["hello", "SEND", "slow down", "5/280"], ["Be kind"]),
    # Cross the extra day divider when the 40-minute fixture straddles midnight.
    ("chat", {}, "S20:8>20:20", ["dispatch on P25 tonight"], ["Be kind", "what gain"]),
    ("chat", {"LSSIM_HUB": "offline"}, "~1", ["NO WI-FI", "WI-FI"], ["Settings", "ADD-ON"]),
    ("chat", {"LSSIM_HUB": "offline"}, "41:24", ["LAKESHARK  LINK"], []),
    ("chat", {"LSSIM_HUB": "offline", "LSSIM_WIFI": "none", "LSSIM_INBOX": "1"}, "~1", ["NO WI-FI ADD-ON", "LAST BY RADIO", "MESH"], ["not on"]),
    ("chat", {"LSSIM_HUB": "offline", "LSSIM_WIFI": "none"}, "41:24", ["LAKESHARK  MESH"], []),
    ("chat", {"LSSIM_HUB": "offline", "LSSIM_WIFI": "none", "LSSIM_NO_LORA": "1"}, "~1", ["NO WI-FI ADD-ON"], ["by radio", "not on"]),
    # MUSIC: the list to start from, then the sound; sideways a track, the bar a place in it
    ("music", {}, "~1", ["The art of dying", "Night Dive"], ["1/4"]),
    ("music", {}, "22:23", ["forge-test", "1/4", "0:02", "16k"], ["Night Dive"]),
    ("music", {}, "22:23,S30:8>10:8", ["The art of dying", "2/4"], []),
    ("music", {}, "20:8", ["The art of dying", "2/4"], []),
    ("music", {}, "22:23,S10:18>24:18", [" 0:04 "], ["2/4"]),
    ("music", {}, "22:23,40:18", [" 0:07 "], []),
    ("music", {}, "22:23,20:8", ["-84"], ["16k"]),
    ("music", {}, "22:23,`d0", ["Midnight radio"], []),
    ("music", {"LSSIM_MUSIC_EMPTY": "1"}, "~1", ["forge-test", "1/4", "0:02", "16k"], ["Night Dive"]),
    # FILES: a folder opens on one tap, a file shows its keys, sideways the next capture
    ("files", {"NOCARD": "1"}, "~2", ["READ THE CARD"], ["OPTIONS", "tries again"]),
    ("files", {}, "~2,20:2,~2", ["gate_a.sub", "OPEN", "IN THIS FOLDER"], ["notes.txt", "again to open"]),
    ("files", {}, "~2,20:2,~2,10:24,~3", ["gate_a.sub", "433.9200 MHz", "REPLAY", "THE WHOLE CAPTURE"], ["gate_b.sub"]),
    ("files", {}, "~2,20:2,~2,10:24,~3,S30:10>10:10,~3", ["gate_b.sub", "REPLAY"], ["gate_a.sub"]),
    ("files", {}, "~9", ["2 files", "notes.txt"], ["no date", "2026-12"]),
    ("files", {}, "~2,20:4,20:4,~2", ["porch rail antenna"], ["glyphs"]),
    ("files", {}, "`d0,~2", ["SENT 4", "RECEIVED 3", "UPLOAD"], ["terminalbay.com/locker"]),
    ("files", {"LSSIM_HUB": "offline", "LSSIM_WIFI": "none"}, "~2,`d0,~2", ["NO WI-FI ADD-ON", "FILES"], ["Settings"]),
    ("files", {"LSSIM_HUB": "offline", "LSSIM_WIFI": "none"}, "~2,`d0,~2,20:24,~2", ["notes.txt"], ["ADD-ON"]),
    ("files", {}, "~4", ["13.3 GB free of 31.9 GB"], []),
    # FREQS: one tap picks, TUNE under the thumb, sideways the next band
    ("freqs", {}, "~5,20:6", ["121.500 in", "by band", "TUNE", "FIND"], ["twice"]),
    ("freqs", {}, "~5,S30:8>10:8,~3", ["2 of 32", "CB CH9 EMERGENCY", "27.065 in"], ["AIR DISTRESS"]),
    ("freqs", {}, "~5,40:24,+zzz,@enter,~3,10:24,~3", ["32 of 32"], ["nothing matches"]),
    ("freqs", {"LSSIM_FREQS_HEARD": "1"}, "~5,`d3,~2", ["NOT RECORDED YET", "06", "TUNE"], ["UHF"]),
    ("freqs", {}, "~5,`d3,`d3,~2", ["BUILT-IN", "banda ciudadana", "HEARD ON"], ["UHF"]),
    # NOTES: a tap opens, a swipe is the next note or the other page, DONE keeps the text
    ("notes", {}, "~5", ["KEPT", "NEW NOTE", "Sep 24, 6:40p", "Battery and kit list", "WHERE"], ["OPEN reads", "2026-"]),
    ("notes", {}, "~3,20:5,~3", ["Walked the ridge", "EDIT", "GO TO"], ["Tap "]),
    ("notes", {}, "~3,20:5,~3,S30:8>10:8,~3", ["Strong MeshCore"], ["Walked the ridge"]),
    ("notes", {}, "~3,20:9,~3,10:6,~4", ["[ ] RTL-SDR", "2 left to do"], ["[x] RTL-SDR"]),
    ("notes", {}, "~3,10:24,~3,+hello,~1", ["# hello", "DONE", "not saved yet", "INSERT"], ["bytes"]),
    ("notes", {}, "~3,10:24,~3,+hello,10:13,~4", ["hello", "EDIT"], ["DONE"]),
    ("notes", {}, "~3,S30:8>10:8,~3", ["Ridge trail", "WHEN KEPT", "NOW", "heading", "KEEP THIS", "RECORD"], ["CSV"]),
    # a part the board does not have has no row, and what it does have takes the place
    ("notes", {"LSSIM_BARE": "1", "LSSIM_WIFI": "Harbor House", "LSSIM_BATT": "62"}, "~3,S30:8>10:8,~3",
     ["RIGHT NOW", "motion", "battery", "62%", "wi-fi", "Harbor House"], ["uT", "nothing heard", "no GPS fix", "heading"]),
    ("notes", {"LSSIM_BARE": "2", "LSSIM_WIFI": "Harbor House", "LSSIM_BATT": "62"}, "~3,S30:8>10:8,~3", ["battery", "WHEN KEPT", "kept", "SEP 2026"], ["motion", "no sensor", "uT"]),
    ("radios", {"LSSIM_BARE": "1"}, "~4", ["nothing heard", "TURN OFF"], ["searching", "satellites"]),
    ("radios", {}, "~4", ["GPS"], ["nothing heard"]),
    ("gps", {"LSSIM_BARE": "1"}, "~4", ["NOTHING HEARD"], ["LOOKING FOR THE SKY", "best"]),
    ("notes", {"LSSIM_BARE": "1"}, "~3,S30:8>10:8,~3,20:5,~3", ["KEPT WITH IT", "motion"], ["uT", "nothing heard", "no GPS fix"]),
    ("notes", {}, "~3,S30:8>10:8,~3,20:5,~3", ["KEPT WITH IT", "Mesh reception"], ["LAST SAVED"]),
    ("notes", {"STAMP": "1"}, "~5", ["Dec 20", "gate code"], ["2026-12"]),
    ("notes", {"NOCARD": "1"}, "~3", ["NEW NOTE", "CHECKLIST", "NOTE THIS PLACE"], ["FIND", "NO NOTES"]),
    ("notes", {"NOCARD": "1"}, "~3,20:16,~2", ["# ", "- [ ]", "DONE"], ["CHECKLIST"]),
    # DIAG: every part on one page, a tap opens one, the errors and the report under the thumb
    ("diag", {"LSSIM_HEAP": "1"}, "~3", ["MEMORY", "RECEIVER", "GPS", "SD CARD", "THIS BOOT", "ERRORS", "SEND REPORT"], ["largest blk"]),
    ("diag", {"LSSIM_HEAP": "1"}, "~3,20:1,~3", ["LARGEST BLOCK", "PSRAM", "kB to"], ["BACK", "WHY IT MATTERS"]),
    ("diag", {}, "~3,20:1,~3,S30:8>10:8,~3", ["ENDPOINT", "TRIAL"], ["B/C/X"]),
    ("diag", {}, "~3,10:24,~3,S30:8>10:8,~3", ["SAVED ERROR 2 OF 2", "2 of 2", "CLEAR"], ["BACK"]),
    ("diag", {}, "~3,10:24,~3,20:24,~1", ["sure?"], ["again confirms"]),
    ("diag", {}, "~3,S30:8>10:8,~3", ["THE ONE BEFORE", "1 bad", "NEXT PROBLEM", "no response"], ["Send:", "GitHub"]),
    ("diag", {}, "~3,35:24,~3", ["WHAT GOES", "WHAT HAPPENED", "SEND"], ["Tap to say", "press SEND"]),
    # STORE: the shelf, then one app with the key that gets it; what it has when it cannot go online
    ("store", {}, "~4", ["UPD", "FLD", "MESHTASTIC", "UPDATE ALL", "3 waiting"], ["CREDITS"]),
    ("store", {}, "~4,20:11,~2", ["WIFI SURVEY", "4 of 14", "GET", "60 KB to the card"], ["UPDATE ALL"]),
    ("store", {}, "~4,20:11,~2,S30:12>10:12,~2", ["5 of 14"], ["4 of 14"]),
    ("store", {}, "~4,20:5,~2,38:24,~1", ["sure?"], ["keeps data"]),
    ("store", {"LSSIM_WIFI": "none"}, "~4", ["NO WI-FI ADD-ON", "PINBALL"], ["UPDATE ALL", "WIFI SURVEY"]),
    ("store", {"LSSIM_WIFI": "none"}, "~4,3:2,~2,20:12,~2", ["NO WI-FI ADD-ON", "4 of 14"], ["60 KB to the card"]),
    ("store", {"LSSIM_STORE_OFFLINE": "1"}, "~4", ["NO WI-FI", "no catalog yet", "join a network"], ["LINK"]),
    ("store", {"LSSIM_STORE_JOB": "wifi_survey:24000:61440"}, "~4,20:11,~2", ["GETTING IT", "23 of 60 KB"], ["to the card"]),
    ("store", {"LSSIM_WIFI": "none", "LSSIM_STORE_OFFLINE": "1", "LSSIM_LAPS": "1"}, "~4", ["NO WI-FI ADD-ON", "NET DIAG", "ping trace dns", "307 KB"], ["no store apps"]),
    # PACKS: the globe and the key for around here, every pack on the second page
    ("packs", {}, "~4", ["United States", "GET MY AREA", "Florida", "ON CARD", "2 on card"], ["HERE in P25", "KINDS"]),
    ("packs", {}, "~4,12:6,~2", ["Alabama", "MARKED", "P25 DMR FM", "GET THESE", "UNMARK"], ["GET MY AREA"]),
    ("packs", {}, "~4,12:10,~2", ["Georgia", "MARKED", "REMOVE"], ["GET THESE"]),
    ("packs", {"LSSIM_PACKS_STATE": "fetching"}, "~4", ["GETTING", "292K of 638K"], ["GET MY AREA"]),
    ("packs", {"LSSIM_PACKS_STATE": "nowifi"}, "~4", ["NO WI-FI", "join a network"], ["LINK"]),
    ("packs", {"LSSIM_WIFI": "none"}, "~4", ["NO WI-FI ADD-ON", "Florida"], ["GET MY AREA", "join a network"]),
    ("packs", {"NOCARD": "1"}, "~4", ["no list of packs here yet", "GET THE LIST"], ["REFRESH fetches", "MAP"]),
    # PARTY: the radar, who, what was found, the walkie and the files, a swipe apart; the lobby and its steps
    ("party", {}, "~4", ["RADAR", "NIGHT OWLS", "channel 3", "1.0 mi", "MARK", "FIND", "N0CA"], ["NEAR", "with you"]),
    ("party", {}, "~4,S30:12>10:12,~2", ["ORCA", "0.3 mi NE", "25 mph S by car"], ["dBm"]),
    ("party", {}, "~4,23:2,~2,10:10,~2", ["FIND POLICE", " ft"], ["BUZZES"]),
    ("party", {}, "~4,32:2,~2", ["GFSK 200 kb/s", "N0CALL", "no voice", "nobody hears you yet"], ["HOLD TO TALK", "MARK"]),
    ("party", {}, "~4,42:2,~2", ["flock-list.csv", "route.gpx"], ["tap one"]),
    ("party", {"LSSIM_PARTY": "lobby"}, "~4", ["COMMUTE", "1 of 2", "join NIGHT OWLS", "WATCH FOR"], ["Tap to pick"]),
    ("party", {"LSSIM_PARTY": "lobby"}, "~4,S30:12>10:12,~2,10:24,~2", ["TRAIL CREW", "RADAR"], ["WATCH FOR"]),
    ("party", {"LSSIM_PARTY": "new"}, "~4,20:24,~2,30:24,~2", ["none yet", "at least 4 letters", "BACK", "NEXT"], ["SET UP"]),
    ("party", {"LSSIM_PARTY": "new"}, "~4", ["you", "place", "SET UP A PARTY"], ["what each finds"]),
    # PINS: a part, its lines, the pins they may have; a test takes the pins' place
    ("pins", {}, "~3", ["Pins for i2c2.sda", "SCAN THE BUS", "saved"], ["Tap a role", "T works"]),
    ("pins", {}, "~3,16:12,~1", ["G25 *", "changed"], ["Nothing changed"]),
    ("pins", {}, "~3,22:3,20:18,~1,5:24,~3", ["GPIO33 now", "HIGH", "STOP", "PULL"], ["Pins for"]),
    ("pins", {}, "~3,S30:12>10:12,~1", ["Pins for uart.rx", "serial in"], ["bus 2"]),
    ("pins", {}, "~3,`d3,~3", ["EVERY FREE PIN", "FROM ZERO", "STOP"], ["Pins for"]),
    ("pins", {}, "~3,5:24,~1", ["Map a pin to this role first"], ["STOP"]),
    # TERMINAL: the output, four questions, the line and RUN; sideways is history
    ("terminal", {}, "~4", ["lakeshark> heap", "STATUS", "ERRORS"], ["KEYS to type", "AGAIN"]),
    ("terminal", {"LSSIM_TERM_EMPTY": "1"}, "~4", ["STATUS"], ["QUICK", "tap one"]),
    ("terminal", {}, "~4,4:20,~2,S10:12>30:12,~1", ["> status_", "1 back in history", "RUN"], ["AGAIN"]),
    ("terminal", {}, "~4,4:20,~2,36:24,~1", ["AGAIN"], ["RUN"]),
    ("terminal", {"LSSIM_TERM_NOMEM": "1"}, "~4", ["low memory, stop a radio"], ["RADIOS"]),
    # and COMMANDS: every name as a key, a letter goes to its part, one tap puts it in the line
    ("terminal", {"LSSIM_TERM_MANY": "1"}, "~4,`d3,~4,31:1,~2", ["OUTPUT", "WATCH", "SAVE", "safemode", "rtltcp"], ["adsb", "ERRORS"]),
    ("terminal", {"LSSIM_TERM_MANY": "1"}, "~4,`d3,~4,5:4,~2", ["> adsb_", "RUN", "ERRORS"], ["OUTPUT"]),
    ("terminal", {}, "~4,4:20,~2,`d3,~4,14:20,~3", ["watching status", "STOP"], ["OUTPUT"]),
    # NFC (inside MIX-RF): the card's blocks, one tap or a swipe for the bytes of another
    ("mixrf", {}, "~3,+c,~2", ["NO NFC READER", "SAVED CARDS", "none on the SD card yet"], ["CARD WORKBENCH", "SCAN", "READ A CARD"]),
    ("mixrf", {"LSSIM_NFC": "card"}, "~3,+c,~2,9:5", ["BLOCK 1, SECTOR 0", "LAKE TRA", "4 wrong key", "SAVE"], ["Purple NAK"]),
    ("mixrf", {"LSSIM_NFC": "part"}, "~3,+c,~2", ["STOP", "25 of 64"], ["READ A CARD"]),
    # Store apps on this glass: one row of framed keys, nothing past the edge
    ("lap", {"LAPSIM": "spectre"}, "~6", ["TUNE", "OPTIONS", "MARK", "NOW AND THE HELD PEAKS"], ["SAVE"]),
    ("lap", {"LAPSIM": "spectre"}, "~6,16:5,~2", ["HOW OFTEN"], ["NOW AND THE HELD PEAKS"]),
    ("lap", {"LAPSIM": "spectre"}, "~6,S30:8>10:8,~2", ["434.176"], ["433.920"]),
    ("lap", {"LAPSIM": "spectre"}, "~6,36:5,~2", ["THIS ONE", "ORDER", "RAREST first"], ["HOW OFTEN"]),
    ("lap", {"LAPSIM": "tap"}, "~6", ["8 bytes, SF7 sync 0x12", "|  PAUSE "], []),
    ("lap", {"LAPSIM": "throughput"}, "~3", ["NO PLACE MEASURED YET", "MEASURE  ", "WI-FI HERE"], []),
    # MAP puts its controls in the drag-up panel. Details stay on the map.
    ("map", {}, "~20", ["1.99mi", "LAKESHARK  MAP"], ["FOLLOW", "MEASURE", " nm", "0.5 mi"]),
    ("map", {}, "~20,S22:26>22:12,~5", ["1/2", "ZOOM+", "ZOOM-", "GO TO", "ROUTE", "OPTIONS", "FOLLOW", "GOTO GPS", "MARK"], ["LAYERS", "SELECT", "HIDE"]),
    ("map", {}, "~20,S22:26>22:12,~5,S39:24>5:24,~6", ["2/2", "DRAW", "LAYERS", "SET HOME", "LOOK", "STYLE", "SELECT", "HIDE"], ["ZOOM+", "ZOOM-"]),
    ("map", {}, "~20,+d,~3,20:10,~3,30:14,~5", ["LINE: 2 POINTS"], ["PLACED"]),
    ("map", {}, "~20,+j,~8", ["BASE CAMP", "GRID     FN", "0.94 mi NW"], []),
    ("map", {}, "~20,+j,~8,+q,~5", ["1.99mi"], ["RENAME", "PLACED"]),
    ("map", {}, "~20,41:18,~5", ["HEAVY JET", "FROM YOU", "FDX903", " mi "], [" km"]),
    ("map", {}, "~20,+y,~5", ["MEASURE", "tap a place"], []),
    ("map", {}, "~20,+w,~5", ["THEN ", "2 min", "NOW"], ["FOLLOW"]),
    ("map", {"LSSIM_UNITS": "m"}, "~20,+j,~8", ["1.52 km NW"], [" mi "]),
    ("diag", {"LSSIM_WIFI": "none"}, "~3,35:24,~3", ["NO WI-FI ADD-ON", "KEEP THE LOG"], ["to the team"]),
]

# Start each tap on a fresh map so a change cannot carry into the next case.
first = "~20,S22:26>22:12,~10,"
second = "S39:24>5:24,~10,"
hide = second + "30:24,~10"
for tap, zoom in (("5:20", 14), ("17:20", 12)):
    CASES.append(("map", {"LSSIM_MAP_START":"1", "LSSIM_MAP_SAVED":"-34.6,-58.38,13"},
                  first + tap + ",~12," + hide + ",=4000,~8,=1500,~5",
                  [f"map view saved -34.60000,-58.38000 z{zoom}"], ["ZOOM+"]))
for tap, result in (("29:20", "SEARCH"), ("41:20", "BACKTRACK"), ("5:24", "MAP OPTIONS"),
                    ("17:24,~20," + hide, "following GPS"), ("29:24,~20," + hide, "on the GPS fix"),
                    ("41:24,~20," + hide, "MARK 2"), (second+"5:20", "LINE: 0 POINTS"),
                    (second+"17:20", "HISTORY"), (second+"29:20", "USE MY GPS"),
                    (second+"41:20", "DETAILED"), (second+"5:24", "MAP STYLE"),
                    (second+"17:24", "BASE CAMP"), (hide, "1.99mi")):
    CASES.append(("map", {}, first + tap + ",~8", [result], ["ZOOM+"]))


def card(d):
    """The files FILES finds: a folder of captures and one note."""
    os.makedirs(os.path.join(d, "locker_card", "subghz"))
    raw = " ".join(["350 -10850"] + ["1050 -350" if b % 3 else "350 -1050" for b in range(24)])
    for n in ("a", "b"):
        with open(os.path.join(d, "locker_card", "subghz", f"gate_{n}.sub"), "w", newline="\n") as f:
            f.write("Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 433920000\n"
                    f"Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\nRAW_Data: {raw}\n")
    with open(os.path.join(d, "locker_card", "notes.txt"), "w", newline="\n") as f:
        f.write("porch rail antenna\n")


def packs(d):
    """A small list of frequency packs, two of them on the card."""
    p = os.path.join(d, "build", "lssim_sdcard", "lakeshark", "packs")
    os.makedirs(p)
    with open(os.path.join(p, "catalog.txt"), "w", newline="\n") as f:
        f.write("board=LS-data\n")
        for rid, kinds, box, n, on in (("lm-ar", "FM,AIR", "-73.6,-55.1,-53.6,-21.8", 88000, 0),
                                       ("lm-us-al", "P25,DMR,FM", "-88.5,30.2,-84.9,35", 171000, 0),
                                       ("lm-us-fl", "P25,FM,AIR", "-87.6,24.5,-80,31", 187000, 1),
                                       ("lm-us-ga", "P25,NXDN,FM", "-85.6,30.4,-80.8,35", 121000, 1)):
            f.write(f"pack {rid} {kinds} {box} {n} {'0' * 64} packs/{rid}.txt 20261101\n")
            if on:
                with open(os.path.join(p, rid + ".txt"), "wb") as g:
                    g.write(b"x" * n)


def bar_gap(path):
    """The title bar reaches the last pixel of three sides of the glass."""
    with open(path, "rb") as f:
        b = f.read()
    at, w, h, bits = (int.from_bytes(b[k:k + n], "little", signed=True) for k, n in ((10, 4), (18, 4), (22, 4), (28, 2)))
    n = bits // 8
    stride = (w * n + 3) // 4 * 4

    def px(x, y):
        k = at + (h - 1 - y if h > 0 else y) * stride + x * n
        return b[k:k + n]
    ink = px(1, 5)
    return w == 480 and any(px(x, y) != ink for x, y in [(x, 0) for x in range(w)] + [(x, y) for x in (0, w - 1) for y in range(24)])


def run(sim, case):
    app, env, script, want, gone = case
    with tempfile.TemporaryDirectory() as d:
        if app == "store" and env.get("LSSIM_WIFI") == "none" and not env.get("LSSIM_STORE_OFFLINE"):
            cache = os.path.join(d, "build", "lssim_sdcard", "lakeshark", "store")
            os.makedirs(cache)
            for i, name in enumerate(("catalog", "community")):
                shutil.copyfile(os.path.join(HERE, "..", "fixtures", "store", name + ".json"),
                                os.path.join(cache, f"catalog{i}.json"))
        if app == "files" and not env.pop("NOCARD", None):
            card(d)
        if app == "packs" and not env.pop("NOCARD", None):
            packs(d)
        if app == "notes" and not env.pop("NOCARD", None):
            shutil.copytree(os.path.join(HERE, "..", "fixtures", "notes"), os.path.join(d, "fixtures", "notes"))
            os.mkdir(os.path.join(d, "build"))
            if env.pop("STAMP", None):
                with open(os.path.join(d, "fixtures", "notes", "0009_2026-12-20T08-51-17Z.md"), "w", newline="\n") as f:
                    f.write("# 2026-12-20T08:51:17Z gate code\n2026-12-20T08:51:17Z\n\n4411\n")
        r = subprocess.run([sim, app, "--corep4x", "-d", "-x", script, "-o", os.path.join(d, "x.bmp")], cwd=d,
                           capture_output=True, text=True, errors="replace", timeout=60, env={**os.environ, "TEMP": d, **({"LSSIM_HERE": "28.54,-81.38"} if app == "packs" else {}), **env})
        gap = os.path.exists(os.path.join(d, "x.bmp")) and "  0  " in r.stdout and bar_gap(os.path.join(d, "x.bmp"))
    bad = ["the title bar stops short of the edge"] * bool(gap) + [f"no '{w}'" for w in want if w not in r.stdout] + [f"'{w}' is still there" for w in gone if w in r.stdout]
    if app=="store" and script=="~4" and "UPD" in want:
        rows = r.stdout.splitlines()
        if not any("UPD" in row and "3" in rows[i+1][row.index("UPD"):row.index("UPD")+3] for i,row in enumerate(rows[:-1])):
            bad.append("update count missing under UPD")
    if r.returncode or not r.stdout:
        bad.append(f"exit {r.returncode}")
    return f"{app} {script}: {', '.join(bad)}" if bad else None


def main():
    sim = os.path.abspath(sys.argv[1])
    with cf.ThreadPoolExecutor(3) as pool:
        bad = [b for b in pool.map(lambda c: run(sim, c), CASES) if b]
    print("\n".join(bad) if bad else f"{len(CASES)} square pages pass")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
