"""OPTIONS works the same in every app: colour, order, BACK, no page copies, key size, whole words,
black behind the letters of a key that is off, the full colour on one that is on.

    python test_options_rules.py SQUARE_LSSIM [SWIPE_LSSIM] [--app NAME,...]

The square build draws the 480 x 480 glass, a -DLSSIM_SWIPE=ON build the
568 x 1232 and 1200 x 540 ones. Every opened sheet is checked, and the whole
tree under it through the layout-option and layout-face lines.
"""
import concurrent.futures
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
SET, SWITCH, INFO, OPEN, DO, ERASE = range(6)
CYAN, GREY, MAGENTA, YELLOW, RED = 14, 7, 13, 11, 9
HUE = {SET: CYAN, SWITCH: CYAN, INFO: GREY, OPEN: MAGENTA, DO: YELLOW, ERASE: RED}

# app, extra arguments, environment, what to press; None finds the OPTIONS key
APPS = {name: (name, [], {}, "~3,+o,~4") for name in """fm p25 adsb labs lorasniff zigbee dect compass rfsurvey fox subghz
    music mixrf pins drones wardrive party tv meters sweep digi tmach radio gps map tiles falls radios freqs link home
    calls""".split()}
APPS.update({"mesh": ("mesh", [], {}, None), "notes": ("notes", [], {}, "~3,+m,~4"), "files": ("files", [], {}, "~3,+m,~4"),
             "diag": ("diag", [], {}, "~3,+k,~4"), "locker": ("locker", [], {}, None),
             "fm-usb": ("fm", [], {"LSSIM_HF": "usb"}, "~3,+o,~4"), "fm-am": ("fm", [], {"LSSIM_HF": "am"}, "~3,+o,~4"),
             **{f"fm-{m}": ("fm", [], {f"LSSIM_{m.upper()}": "1"}, "~3,+o,~4") for m in ("same", "aprs", "ais", "acars")},
             "p25-dmr": ("p25", ["-k", "6"], {"LSSIM_DMR": "1"}, "~9,+o,~4")})
EXPERIMENTS = 18         # one card each, every card with its own list
SDK = "dissect meshtastic burst detector iridium morse notices sentry spectre tbeam_node towerlight wifi_energy wifi_watch".split()
APPS.update({f"experiments {n}": ("experiments", [], {}, None) for n in range(EXPERIMENTS)})
# The same word on the page for another thing: name, label.
SAME_WORD = set()
# No list on this page, or none of its rows is left: every one has a key there.
NO_SHEET = {("mesh", "square"), ("diag", "tall"), ("diag", "wide"), ("freqs", "square"), ("chat", "square")}
# A value longer than its key loses only the unit the name or the page gives.
UNITS = (" MHz", " kHz")


def simulate(exe, app, args, env, script, folder, glass):
    clean = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}
    clean.update(LSSIM_LAYOUT="1", **env)
    command = [exe, app, *args, *glass, "--no-tabs", "-f", "6", "-o", folder / "frame.bmp"]
    if app == "lap":
        command[command.index("-f") + 1] = "60"
        command += ["-A", "40"]
    else:
        command += ["-x", script]
    done = subprocess.run(command, cwd=folder, env=clean, capture_output=True, timeout=180)
    return done.returncode, done.stdout.decode("utf-8", "replace")


def last_sheet(text):
    """The lines of the last frame that drew a whole sheet."""
    parts = text.split("layout-tray ")
    return parts[-1].splitlines() if len(parts) > 1 else []


def check(name, glass, text, page):
    bad = []
    sheet = last_sheet(text)
    grid = [int(v) for v in sheet[0].split()[0].split(",")]
    cells = [line for line in sheet if line.startswith("layout-cell ")]
    keys = []
    for line in cells:
        head, label, value, first, second = (line.split("\t") + [""] * 4)[:5]
        _, slot, kind, hue, lit, both, at = head.split()
        keys.append((int(slot), int(kind), int(hue), int(lit), int(both), label, value, first, second))
    if not keys:
        return ["no keys on the sheet"]
    for slot, kind, hue, lit, both, label, value, first, second in keys:
        if kind == -1:
            bad.append(f"BACK at the root, slot {slot}")
        elif hue != GREY and HUE.get(kind) != hue:
            bad.append(f"{label}: kind {kind} has colour {hue}")
        if label.upper() in ("BACK", "< BACK", "CLOSE") and kind != -1:
            bad.append(f"{label} is a row of the table")
    kinds = [k[1] for k in keys if k[1] >= 0]
    if kinds != sorted(kinds):
        bad.append(f"order of kinds {kinds}")
    # key: x, y, width, pitch, gaps, head, rows
    width, pitch = grid[2], grid[3]
    if width < 44 or pitch - 8 < 44:
        bad.append(f"keys of {width} x {pitch - 8} px")
    rows = {"tall": 4, "wide": 2, "square": 3}[glass]
    if grid[8] > rows:
        bad.append(f"{grid[8]} rows of keys")
    if grid[10] > 1 and grid[8] < rows:
        bad.append(f"{grid[10]} pages with {grid[8]} rows of keys")
    seen = set()
    choice = False      # the faces after layout-choices are the choices of that key
    for line in text.splitlines():
        if line.startswith(("layout-option ", "layout-choices ")):
            choice = line.startswith("layout-choices ")
        if line in seen:
            continue
        if line.startswith("layout-option "):
            seen.add(line)
            label = line.split("\t")[1]
            if label.upper() in page and (name, label) not in SAME_WORD:
                bad.append(f"{label} has a key on the page")
            if label.upper() in ("BACK", "< BACK", "CLOSE"):
                bad.append(f"{label} is a row of the table")
        elif line.startswith("layout-face "):
            seen.add(line)
            head, label, value, first, second = (line.split("\t") + [""] * 4)[:5]
            _, room, kind, both = head.split()
            whole = f"{first} {second}" if both == "1" else first
            if whole.upper() != label.upper() and first not in SHORT.get(label, ()):
                bad.append(f"{label!r} reads {whole!r} in {room} cells")
            if choice and (not second if value else both == "0" and "~" in first) or choice and "~" in second:
                bad.append(f"the choice {value or label!r} reads {second or first!r} in {room} cells")
            if choice and not value:
                continue
            if int(kind) in (SET, SWITCH) and not second or both == "1" and int(kind) in (SET, SWITCH):
                bad.append(f"{label!r} hides its value {value!r}")
            if both == "0" and second and second != value and not label.startswith("A point every") and second not in SHORT.get(value, ()) and "~" not in second \
                    and not any(value == second + unit for unit in UNITS):
                bad.append(f"{label!r}: value {value!r} reads {second!r}")
    return bad


def paint(folder, text, glass):
    """Black behind the letters of a key that is off, the full colour and dark letters on one that is on."""
    with Image.open(folder / "frame.bmp") as raw:
        image = raw.convert("RGB")
    lines = last_sheet(text[text.rfind("layout-frame "):])
    keys, cell = [], ("BACK", 0)
    for line in lines:
        if line.startswith("layout-cell "):
            cell = line.split("\t")[1], int(line.split()[4])
        elif line.startswith('layout-key {"kind":"sheet"') or line.startswith('layout-key {"kind":"navigation"'):
            key = json.loads(line[11:])
            keys.append((*(cell if key["kind"] == "sheet" else ("BACK", 0)), key["box"], key["labels"]))
    if glass == "wide" and image.height > image.width:
        image = image.transpose(Image.Transpose.ROTATE_270)
    bad = [] if keys else ["no keys painted"]
    for name, lit, (x, y, w, h), labels in keys:
        for lx, ly, lw, lh in labels:
            step = lw / max(1, round(lw / 10))      # letter by letter
            worst = 1.0
            for n in range(round(lw / step)):
                strip = image.crop((lx + int(n * step), ly, lx + int((n + 1) * step), ly + lh)).tobytes()
                worst = min(worst, sum(max(strip[i:i + 3]) < 10 for i in range(0, len(strip), 3)) * 3 / len(strip))
            if worst < 0.4 and not lit:
                bad.append(f"{name}: a letter with {worst:.0%} black behind it")
            if lit:
                words = image.crop((lx, ly, lx + lw, ly + lh)).tobytes()
                dark = sum(max(words[i:i + 3]) < 10 for i in range(0, len(words), 3)) * 3 / len(words)
                if not 0.03 <= dark <= 0.4:
                    bad.append(f"{name}: {dark:.0%} dark, no dark letters on the full colour")
        frame, ground = max(image.getpixel((x, y + h // 2))), max(image.getpixel((x + 9, y + 9)))
        low, high = (0.9, 1.05) if lit else (0.05, 0.3)
        if not low <= ground / max(frame, 1) <= high:
            bad.append(f"{name}: ground {ground} in a frame of {frame}, {'on' if lit else 'off'}")
    return bad


def lit_keys(text):
    return sum(line.split()[4] == "1" for line in last_sheet(text[text.rfind("layout-frame "):])
               if line.startswith("layout-cell "))


def many_choices(text):
    """Where to tap for the first key of the sheet with three or more choices."""
    many = {line.split("\t")[1] for line in text.splitlines()
            if line.startswith("layout-option ") and int(line.split()[3]) > 2}
    for line in last_sheet(text):
        if line.startswith("layout-cell "):
            head, label = line.split("\t")[:2]
            head = head.split()
            if int(head[2]) == SET and int(head[3]) == CYAN and label in many:
                return "%d:%d" % tuple(int(v) + n for v, n in zip(head[6].split(","), (3, 1)))
    return None


def below(text):
    """BACK is the first key of a list under the root, and only there."""
    frame = text[text.rfind("layout-frame "):]
    if "layout-tray " not in frame:
        return []       # the key opened a page of its own
    cells = [line.split("\t") for line in last_sheet(frame) if line.startswith("layout-cell ")]
    back = [int(head.split()[1]) for head, *_ in cells if head.split()[2] == "-1"]
    first = cells[0][1] if cells else "empty"
    return [] if back == [0] else [f"the list with {first} has BACK in {back or 'no slot'}"]


def words():
    table = {}
    text = (ROOT / "components/apps/tui/ls_picker_words.inc").read_text(encoding="utf-8")
    for long, short in re.findall(r'\{"((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\}', text):
        table.setdefault(long, set()).add(short)
    return table


class Every(dict):
    """The track rows of GPS carry their unit in the short form of the name."""
    def get(self, label, default=()):
        if label.startswith("A point every"):
            return {"TIME STEP", "DIST STEP"}
        return dict.get(self, label, default)


SHORT = Every(words())


def page_keys(exe, app, args, env, before, folder, flags):
    """The names on the keys the page draws before OPTIONS opens."""
    clean = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}
    clean.update(LSSIM_LAYOUT="1", **env)
    out = subprocess.run([exe, app, *args, *flags, "--no-tabs", "-f", "6", "-x", before, "-o", folder / "p.bmp", "-d"],
                         cwd=folder, env=clean, capture_output=True, timeout=180).stdout.decode("utf-8", "replace")
    frame = out[out.rfind("layout-frame "):]
    if not frame:
        return set()
    ox, oy, cw, ch = map(int, frame.splitlines()[0].split()[1].split(",")[:4])
    rows = {int(m[1]): m[2] for m in re.finditer(r"(?m)^([ \d]{3}) (.*)$", frame) if m[1].strip()}
    names = set()
    for line in frame.splitlines():
        if line.startswith("layout-key "):
            for x, y, w, _ in json.loads(line[11:])["labels"][:1]:
                names.add(rows.get((y - oy) // ch, "")[(x - ox) // cw:(x - ox + w + cw - 1) // cw].strip().upper())
    return names - {""}


def page_text(exe, app, flags, folder):
    out = subprocess.run([exe, app, *flags, "--no-tabs", "-f", "6", "-x", "~3", "-o", folder / "a.bmp", "-d"],
                         cwd=folder, capture_output=True, timeout=180).stdout.decode("utf-8", "replace")
    return [(int(m[1]), m[2]) for m in re.finditer(r"(?m)^([ \d]{3}) (.*)$", out) if m[1].strip()]


def one(job):
    name, glass, exe, flags = job
    with tempfile.TemporaryDirectory(prefix="options-") as folder:
        folder = Path(folder)
        if name in SDK:
            env = {"LAPSIM": name, "LAPSIM_HW": "wifi,ble,sd", "LAPSIM_CONSENT": "grant", "LAPSIM_SCRIPT": "30:key=o"}
            code, text = simulate(exe, "lap", [], env, "", folder, flags)
        else:
            app, args, env, script = APPS[name]
            if script is None:      # its text line takes the letters
                rows = page_text(exe, app, flags, folder)
                at = next(((row, line.index("OPTIONS") + 3) for row, line in rows if "OPTIONS" in line), None)
                if name.startswith("experiments"):
                    cards = [(row, m.start() + 2) for row, line in rows for m in re.finditer("TRIAL", line)]
                    n = int(name.split()[1])
                    if n >= len(cards):
                        return name, glass, None
                    script = f"~3,{cards[n][1]}:{cards[n][0]},~5,+o,~6"
                elif at:
                    script = f"~3,{at[1]}:{at[0]},~4"
                else:
                    return name, glass, None if (name, glass) in NO_SHEET else ["no OPTIONS key"]
            code, text = simulate(exe, app, args, env, script, folder, flags)
        if code:
            return name, glass, [f"exit {code}: {text[-300:]}"]
        if "layout-tray " not in text:
            return name, glass, None if (name, glass) in NO_SHEET else ["OPTIONS did not open"]
        page = set() if name in SDK else page_keys(exe, app, args, env, script.split(",+o")[0] if "+o" in script else "~3", folder, flags)
        bad = check(name, glass, text, page) + paint(folder, text, glass)
        choice = many_choices(text) if name not in SDK else None
        door = next((line.split("\t")[0].split() for line in last_sheet(text)
                     if line.startswith("layout-cell ") and line.split()[2:4] == [str(OPEN), str(MAGENTA)]), None)
        if door and name not in SDK:
            x, y = map(int, door[6].split(","))
            code, text = simulate(exe, app, args, env, f"{script},{x + 3}:{y + 1},~4", folder, flags)
            bad += [f"exit {code} under the first list"] if code else below(text)
            if not code and "layout-tray " in text[text.rfind("layout-frame "):]:
                bad += paint(folder, text, glass)
        if choice:
            code, text = simulate(exe, app, args, env, f"{script},{choice},~4", folder, flags)
            bad += [f"exit {code} in a list of choices"] if code else below(text) + paint(folder, text, glass)
            if not code and lit_keys(text) != 1:
                bad.append(f"{lit_keys(text)} choices are lit")
        return name, glass, bad


def main():
    args = sys.argv[1:]
    only = None
    if "--app" in args:
        i = args.index("--app")
        only = args[i + 1].split(",")
        del args[i:i + 2]
    glasses = [("square", args[0], ["--corep4x"])] if args[0] != "-" else []
    if len(args) > 1:
        glasses += [("tall", args[1], []), ("wide", args[1], ["-l"])]
    here = [s for s in SDK if (ROOT / "app-sdk/apps" / s).is_dir()]
    jobs = [(name, glass, str(Path(exe).resolve()), flags) for name in [*APPS, *here] if not only or name in only
            for glass, exe, flags in glasses]
    failed = sheets = 0
    with concurrent.futures.ThreadPoolExecutor(6) as pool:
        for name, glass, bad in pool.map(one, jobs):
            if bad is None:
                continue
            sheets += 1
            for line in bad:
                failed += 1
                print(f"{name} {glass}: {line}")
    print(f"{sheets} sheets, {failed} faults")
    return 1 if failed or not sheets else 0


if __name__ == "__main__":
    sys.exit(main())
