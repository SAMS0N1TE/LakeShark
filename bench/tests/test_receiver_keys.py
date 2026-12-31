"""Receiver controls from the 3.7.0 stable screens, including saved swipe settings.

The reference file comes from lssim built at 0a9ec949d. Each case starts
a fresh app. Read the cell grid only, excluding the simulator's diagnostics
and its diagnostic inventory of hidden keys. Visit the FM tray where it draws
controls that the reference saw on the face. FALLS has its own four keys since
3.7.1, everything else the reference had there is in its tray.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

SHAPES = {"lr": [], "wide": ["-l"], "tft": ["--tft"], "tw": ["--tft", "-l"],
          "m5": ["--corep4x"]}
CASES = {
    "fm/vfo": ("1", "", {}), "fm/spectrum": ("3", "", {}),
    "fm/scanner": ("0", "", {}), "fm/calls": ("5", "", {}),
    "fm/here": ("17", "", {}), "fm/wfm": ("3", "", {"WFM": "1"}),
    "fm/station": ("2", "", {"WFM":"1"}),
    "fm/hf": ("1", "", {"HF": "usb"}),
    "p25/vfo": ("1", "", {}), "p25/falls": ("2", "", {}),
    "p25/scanner": ("3", "", {}), "p25/talk": ("4", "", {}),
    "p25/calls": ("5", "", {}), "p25/here": ("7", "", {}),
    "p25/dmr": ("6", "", {"DMR": "1"}), "p25/nxdn": ("6n", "", {"NXDN": "1"}),
    "falls/receiver": ("", "", {}), "falls/lr": ("", "", {"LORA":"lr2021","LR_CHIP":"1","LRIQ":"1"}),
    "falls/w16": ("", "", {"W16":"1","W16_SWEEP":"1","NO_LORA":"1"}),
    "map/view": ("", "", {}), "map/full": ("x", "", {}),
    "map/selected": ("]", "", {}), "map/measure": ("y", "", {}),
    "adsb/both": ("", "", {}), "adsb/map": ("v", "", {}),
    "adsb/list": ("g", "", {}), "adsb/log": ("l", "", {}),
    "adsb/weather": ("w", "", {}), "adsb/detail": ("", "@enter", {}),
}
for mode in ("PAGER", "ACARS", "AIS", "APRS", "SAME", "AIR"):
    CASES["fm/" + mode.lower()] = ("2", "", {mode: "1"})

# Captions with different long and short spellings use one action name.
ALIASES = {"WATERFALL":"FALLS", "SCANNER":"SCAN", "SQL":"SQUELCH", "VOL":"VOLUME",
           "KEYBOARD":"KEYPAD", "CNTRST":"CONTRAST", "CONTR":"CONTRAST",
           "COLOURS":"COLOR", "PEAKS":"PEAK", "PREV":"PREVIOUS", "SPECT":"SPECTRUM"}
CAPTIONS = """
MODE BAND VOLUME SQUELCH GAIN LOCK RADIO OPTIONS CALLS HERE MUTE VFO SPECTRUM SCAN
KEYPAD STEP SEEK TUNE HOLD COLOR ZOOM DISPLAY SPLIT AVG CONTRAST REF RANGE PEAK
DETAIL SPEED SWEEP IDENTIFY MEMORY FILTER AGC SPAN
MESSAGES ALERTS STATIONS VESSELS PAGER PAGES CHANNELS START SETUP LISTS LIST SAVE
BACK NEXT PREVIOUS SKIP STOP RESUME HANG P25 DMR NXDN TALK FALLS FOLLOW SITE
PLAY DELETE CLEAR REPLAY RECORD CANCEL GO PAUSE COPY OPEN EDIT LOG DETAILS MARK
MEASURE DRAW ROUTE LAYERS WEATHER TRACK MAP ATLAS SORT ALERT FULL
UP DOWN CLOSER WIDER LAST LOCKOUT NAME AIRBAND STATION FIND CHANNEL SPEAKER STRONGEST
CLOCK SHOW NEWER OLDER KEEP FILES ALL FM TODAY TG NEWEST LIVE PACKS GPS LANES VOICE SIDE DONE
NFM WFM AM SAM USB LSB CW DSB
""".split() + ["INSTALL MY AREA", "FULL MAP", "SET HOME", "MAP ONLY", "HIDE KEYS", "SHOW KEYS",
               "GO TO", "GOTO GPS", "FREQ", "VIEW", "FRONT END", "CAPTURE", "AVERAGE", "MAP FILES", "OPEN AT", "ZOOM+", "ZOOM-",
               "<<", ">>", "<", ">", "+", "-"]
WORDS = sorted(set(CAPTIONS) | set(ALIASES), key=len, reverse=True)
MATCH = re.compile(r"(?<![A-Z0-9<>+\-])(" + "|".join(map(re.escape, WORDS)) + r")(?![A-Z0-9<>+\-])")
FALLS_PAGE = re.compile(r"\bRADIO\b.*\bFREQ\b.*\bVIEW\b.*\bRANGE\b")
# BAND is RANGE, DISPLAY is these single keys, OPTIONS is FRONT END.
FALLS_TRAY = {"COLOR", "CONTRAST", "DETAIL", "SPEED", "PEAK", "SPLIT", "HOLD", "ZOOM", "REF", "AVERAGE",
              "SAVE", "TUNE", "CAPTURE", "FRONT END"}
TUNING_ORDER = ("GAIN", "SQUELCH", "VOLUME", "DOWN", "UP", "SEEK DOWN", "SEEK UP",
                "STEP", "KEYPAD", "MODE", "SAVE", "LOCK", "AUTO")
TUNING_CAPTION = re.compile(r"\b(?:" + "|".join(sorted(TUNING_ORDER, key=len, reverse=True)) + r")\b")


def render(exe, temp, board, case, swipe=0, extra="", saved=False, font=None):
    page, action, data = CASES[case]
    app = case.split("/")[0]
    cmd = [exe, app, *SHAPES[board], "--no-tabs", "-d", "-A", "77", "-f", "5",
           "-o", str(temp / "frame.bmp")]
    if page:
        cmd.extend(["-k", page])
    if extra or action:
        cmd.extend(["-x", ",".join(filter(None, [action, extra]))])
    if font is not None:
        cmd.extend(["-F", str(font)])
    env = {k:v for k,v in os.environ.items() if not k.startswith("LSSIM_")}
    env.update({"LSSIM_"+k:v for k,v in data.items()})
    env.update(LSSIM_SWIPE_OPTS=str(swipe), LSSIM_RECEIVER="1")
    if app == "map":
        env["LSSIM_MAP_CLASSIC"] = "1"  # Match the 3.7.0 layout. The pull-up has its own gesture suite.
    if saved:
        env.update(LSSIM_SAVED_GAIN="1", LSSIM_GAIN_WEAK="1")
    result = subprocess.check_output(cmd, text=True, errors="replace", env=env, timeout=25)
    rows = re.findall(r"^ *[0-9]{1,3} (.*)$", result, re.M)
    assert len(rows) >= 24, (case, result[-200:])
    return rows


def keys(rows):
    return {ALIASES.get(key, key) for row in rows for key in MATCH.findall(row)}


def gain_shown(rows, gain, whole=False):
    caption = gain.split(".")[0] if whole else gain + " dB"
    return any(re.search(r"\bGAIN +" + re.escape(caption) + r"(?=\s|[|]|$)", row) for row in rows)


def check_tuning_order(board, rows):
    heading = next(i for i, row in enumerate(rows) if re.fullmatch(r"\s*RECEIVER\s+1/\d+\s*", row))
    tray = rows[heading + 1:]
    captions = [(hit.group(), i) for i, row in enumerate(tray) for hit in TUNING_CAPTION.finditer(row)]
    assert tuple(name for name, _ in captions) == TUNING_ORDER, (board, tray)
    position = dict(captions)
    assert position["DOWN"] == position["UP"], (board, tray)
    assert position["SEEK DOWN"] == position["SEEK UP"], (board, tray)
    assert tray[position["DOWN"] + 1].count("12.5k") == 2, (board, tray)


def main():
    exe = Path(sys.argv[1]).resolve()
    tall = sys.argv[2] == "ON"
    reference = json.loads(Path(__file__).with_name("receiver_keys_370.json").read_text())
    errors = []
    with tempfile.TemporaryDirectory() as name:
        temp = Path(name)
        for board in SHAPES:
            if tall and board == "m5":
                continue
            for case in CASES:
                rows = render(exe, temp, board, case)
                if case.startswith("falls/"):
                    if sum(bool(FALLS_PAGE.search(row)) for row in rows) != 1:
                        errors.append((board, case, "no RADIO FREQ VIEW RANGE row"))
                    tray = keys(render(exe, temp, board, case, extra="+;,#dump" + ",@right,#dump" * 24))
                    missing = FALLS_TRAY | ({"MODE", "GAIN"} if case == "falls/receiver" else set())
                    if missing - tray:
                        errors.append((board, case, "missing tray controls", sorted(missing - tray)))
                    continue
                actual = keys(rows)
                expected = set(reference[case][board].split("|")) - {""}
                if board != "m5" and case in ("fm/spectrum", "fm/wfm"):
                    # The old DISPLAY group is now individual tray keys, and
                    # the old TUNE key is the tray's frequency KEYPAD.
                    expected -= {"COLOR", "DISPLAY", "HOLD", "TUNE", "ZOOM"}
                    visit = "+;,#dump" + ",@right,#dump" * 32
                    tray = keys(render(exe, temp, board, case, extra=visit))
                    missing_tray = {"COLOR", "CONTRAST", "HOLD", "KEYPAD", "SPLIT", "ZOOM"} - tray
                    if missing_tray:
                        errors.append((board, case, "missing tray controls", sorted(missing_tray)))
                missing = expected - actual
                if missing:
                    errors.append((board, case, sorted(missing)))
            if board == "tw":
                rows = render(exe, temp, board, "p25/dmr")
                if sum("HOLD" in row for row in rows) < 2:
                    errors.append((board, "DMR slot keys clipped by lens"))
            if tall and board in ("wide", "tw"):
                for case in ("fm/scanner", "p25/scanner"):
                    opened = render(exe, temp, board, case, extra="+;")
                    if "GAIN" not in keys(opened) or not {"SCAN", "CHANNELS"} <= keys(opened[:15]):
                        errors.append((board, case, "scanner and gain tray should both be visible"))
                    restored = render(exe, temp, board, case, extra="+;,@esc")
                    if not {"SCAN", "LISTS", "SETUP", "BACK"} <= keys(restored):
                        errors.append((board, case, "scanner keys missing after closing the tray"))
                    if any("larger radio view" in row for row in opened + restored):
                        errors.append((board, case, "scanner missing"))
            if tall or board == "m5":
                for case, action, gain in (("fm/spectrum", "+;", "12.5"),
                                           ("p25/vfo", "+;", "19.7"),
                                           ("fm/spectrum", "!p25,+;", "19.7"),
                                           ("p25/vfo", "!fm,+;", "12.5")):
                    rows = render(exe, temp, board, case, extra=action, saved=True)
                    if gain_shown(rows, gain):
                        continue
                    if board == "wide" or not gain_shown(rows, gain, whole=True):
                        errors.append((board, case, action, "applied step", gain))
                        continue
                    # Narrow gain keys print whole dB. Check the adjacent
                    # stages as well to identify the restored tuner step.
                    adjacent = ("8.7", "14.4") if gain == "12.5" else ("16.6", "20.7")
                    for key, step in zip((",+-", ",@enter"), adjacent):
                        view = render(exe, temp, board, case, extra=action + key, saved=True)
                        if not (gain_shown(view, step) or gain_shown(view, step, whole=True)):
                            errors.append((board, case, action + key, "adjacent step", step))
            if tall:
                check_tuning_order(board, render(exe, temp, board, "fm/spectrum", extra="+;"))
                # The 8x14 font fits fewer thumb-sized rows per page.
                auto = "+;" + ",@right" * TUNING_ORDER.index("AUTO")
                picked = render(exe, temp, board, "fm/spectrum", extra=auto, font=3)
                assert any(re.fullmatch(r"\s*RECEIVER\s+2/\d+\s*", row) for row in picked), (board, picked)
                applied = render(exe, temp, board, "fm/spectrum", extra=auto + ",@enter,+;,+;", font=3)
                assert any(re.search(r"\bGAIN +AUTO\b", row) for row in applied), (board, applied)
            if board != "m5":
                for swipe in (0, 4, 28):
                    rows = render(exe, temp, board, "fm/spectrum", swipe)
                    controls = keys(rows[:14])
                    want = "MODE BAND VOLUME SQUELCH LOCK RADIO OPTIONS CALLS HERE MUTE".split()
                    if not set(want).issubset(controls):
                        errors.append((board, swipe, "missing direct controls", set(want)-set(controls)))
    if errors:
        raise AssertionError(errors)
    print("PASS 3.7.0 direct key sets",len(CASES),"pages and receiver swipe preferences")


if __name__ == "__main__":
    main()
