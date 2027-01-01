"""FALLS: waiting for a source, a chip that needs a RETRY, the settings in the
tray on every shape, and the picture alone."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/falls-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
chip = dict(LSSIM_LORA="lr2021", LSSIM_LRIQ="1", LSSIM_LR_CHIP="1")
WANT = {"HOLD": "HELD", "ZOOM": "2x", "COLOURS": "ICE", "CONTRAST": "norm", "PEAKS": "ON", "SPEED": "1/2",
        "DETAIL": "ascii", "SPLIT": "1/2"}


def grid(name, *args, **env):
    e = dict(base, **env)
    return subprocess.check_output([exe, "falls", "-d", "-A", "100", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=e, text=True, timeout=25)


def rows(text):
    return [(int(m[1]), m[2]) for m in (re.match(r"^ *(\d+) (.*)", l) for l in text.splitlines()) if m]


def button(text, label):
    """The key with that name: its cell, and what stands under the name."""
    lines = rows(text)
    for i in range(len(lines) - 2, 0, -1):
        n, line = lines[i]
        m = re.search(r"(?<![\w-])" + label + r"(?![\w-])", line)
        if not m:
            continue
        mid = m.start() + len(label) / 2
        for v in re.finditer(r"[^\s|]+(?: [^\s|]+)*", lines[i + 1][1]):
            if abs((v.start() + v.end()) / 2 - mid) <= 2:
                return int(mid), n, v[0]
    return None


def chip_retry(flags, name):
    """A failed start says so, and RETRY is quicker than the source's own next try."""
    env = dict(chip, LSSIM_LR_CHIP_CRC="2")     # the simulator starts it once before the page does
    text = grid(name, *flags, "-x", "~2", **env)
    assert "LoRa scan failed" in text, text
    n, line = next((n, l) for n, l in rows(text) if "RETRY" in l)
    waited = grid(name + "-waited", *flags, "-x", "~6", **env)
    assert "LoRa scan failed" in waited, waited
    live = grid(name + "-live", *flags, "-x", f"~2,{line.index('RETRY') + 2}:{n},~3", **env)
    assert re.search(r"(?m)^ *\d+ +433\.795 +433\.920000 LR2021 .* +434\.045 *$", live) and "RETRY" not in live, live
    assert live.count("lssim: LR chip center") == 3, live


def tray(name, flags, swipe):
    route = "~50,+;,~4"
    left = dict(WANT)
    for page in range(3):
        text = grid(f"{name}-tray{page}", *flags, "-x", route)
        for label in list(left):
            at = button(text, label)
            if not at:
                continue
            changed = grid(f"{name}-{label}", *flags, "-x", f"{route},{at[0]}:{at[1]},~2")
            got = button(changed, label)
            assert got and got[2].upper() == left[label].upper(), (name, label, left[label], got, changed)
            del left[label]
        if not left:
            break
        head = next(n for n, l in rows(text) if re.search(r"FALLS +\d/\d", l))
        route += "," + swipe.format(row=head + 2) + ",~4"
    assert not left, (name, "not in the tray", left)


square = sys.argv[2:] == ["square"]
SHAPES = (("square", ["--corep4x"], "S40:{row}>8:{row}"),) if square else \
         (("upright", [], "S45:{row}>8:{row}"), ("sideways", ["-l"], "S90:{row}>30:{row}"))
for name, flags, swipe in SHAPES:
    chip_retry(flags, name + "-retry")
    tray(name, flags, swipe)
    print(f"PASS {name} settings and RETRY")
    waiting = grid(name + "-wait", *flags, "-e")
    assert "Waiting for first row" in waiting, waiting
    at = button(waiting, "RADIO")
    radios = grid(name + "-radio", *flags, "-e", "-x", f"{at[0]}:{at[1]},~4")
    assert "RTL-SDR" in radios and "selected" in radios, radios
    # B leaves the picture alone, a tap brings the keys back.
    assert not button(grid(name + "-whole", *flags, "-x", "~50,+b,~2"), "RADIO")
    assert button(grid(name + "-keys", *flags, "-x", "~50,+b,~2,20:12,~2"), "RADIO")
    print(f"PASS {name} RADIO while waiting, and the picture alone")
