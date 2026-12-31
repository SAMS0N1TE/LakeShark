"""METERS with REGION on EUROPE (lssim): Wireless M-Bus frames through the real
receiver and decoder to the page, on every screen shape; the region and mode
kept; whole addresses never drawn and the list gone with the visit; and the
American side as it was."""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import subprocess
import sys
import traceback

from PIL import Image

exe = str(Path(sys.argv[1]).resolve())
out = Path(sys.argv[2]).resolve()
out.mkdir(parents=True, exist_ok=True)
bench = Path(__file__).resolve().parents[1]
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}

# Mode: its number, MHz, the whole size, and a frame after sync.
GOLDEN = {
    "S": (0, "868.300", 38, "55a965655a99695955555555555555555556556aaa66a5996a995555555555555966956a5a66"),
    "T": (1, "868.950", 29, "5b271c2e668e59659659659658d593a59d264e6596596596399b132d90"),
    "C A": (2, "868.950", 19, "0e443a62000000000107f5ca7a000000258735"),
    "C B": (3, "868.950", 17, "10443a620000000001077a00000025073d"),
}
LAYOUTS = {
    "td-portrait": [], "td-landscape": ["-l"], "td-landscape-left": ["--ccw"],
    "tft-portrait": ["--tft"], "tft-landscape": ["--tft", "-l"],
    "tab5-portrait": ["--tab5", "-p"], "tab5-landscape": ["--tab5"], "corep4x": ["--corep4x"],
}
METERS, VISITS = 34, 4
EU = "mtr_eu=1,mtr_wm=2"


def crc_block(data):
    crc = 0
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ (0x3D65 if crc & 0x8000 else 0)) & 0xFFFF
    return data + (crc ^ 0xFFFF).to_bytes(2, "big")


def meter_frame(serial, maker="XQZ", device=7, secure=True):
    code = sum((ord(ch) - 64) << shift for ch, shift in zip(maker, (10, 5, 0)))
    address = bytes.fromhex(f"{serial:08d}")[::-1]
    link = bytes([14, 0x44]) + code.to_bytes(2, "little") + address + bytes([1, device])
    return (crc_block(link) + crc_block(bytes([0x7A, 0, 0, 0, 5 if secure else 0]))).hex()


def survey():
    # The two latest share a maker, a type and the digits shown.
    meters = [meter_frame(81345101 + i, ("XQZ", "ZQX", "QZX")[i % 3], (7, 2, 3, 6, 0x16, 5)[i % 6], i % 3 != 1)
              for i in range(METERS - 2)]
    meters += [meter_frame(81432007), meter_frame(82543007, secure=False)]
    air = [f"-700:{meters[0]}"]                 # read for its size alone
    for visit in range(VISITS):
        air += [f"{-650 - (i * 29 + visit * 74) % 400}:{m}" for i, m in enumerate(meters)]
    return ";".join(air)


AIR = survey()


def grid(name, *args, x="~6", rec=EU, app="meters", **env):
    if rec:
        env["LSSIM_REC"] = rec
    run = subprocess.run([exe, app, "-d", "-A", "40", "-f", "6", *args, "-x", x, "-o", str(out / (name + ".bmp"))],
                         env={**base, "LSSIM_LAYOUT": "1", **env}, capture_output=True, text=True, errors="replace",
                         cwd=bench, timeout=60)
    assert run.returncode == 0, (name, run.stdout[-500:], run.stderr[-500:])
    (out / (name + ".txt")).write_text(run.stdout, encoding="utf-8")
    return run.stdout


def last(g):
    """The final picture, without the layout trace of the frames before it."""
    return g[g.rindex("\n  0 "):]


def heard(g):
    return [line[4:] for line in g.splitlines() if re.match(r"^ *\d+ \W*(XQZ|ZQX|QZX) +(\d{3}|---) ", line)]


def layout_ok(name, args):
    with Image.open(out / (name + ".bmp")) as opened:
        screen = opened.convert("RGB")
        if "--ccw" in args:
            screen = screen.transpose(Image.Transpose.ROTATE_90)
        elif "-l" in args or ("--tab5" in args and "-p" not in args):
            screen = screen.transpose(Image.Transpose.ROTATE_270)
        screen.save(out / (name + ".png"))
    r = subprocess.run([sys.executable, str(bench / "tools" / "check_layout.py"), str(out / (name + ".png")),
                        "--trace", str(out / (name + ".txt"))], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, (name, r.stdout, r.stderr)


def mode_reads(mode):
    number, mhz, size, frame = GOLDEN[mode]
    damaged = frame[:-2] + f"{int(frame[-2:], 16) ^ 0x40:02x}"
    g = grid(f"mode-{mode.replace(' ', '')}", x="~20", rec=f"mtr_eu=1,mtr_wm={number}",
             LSSIM_FSK=f"-700:{frame};-763:{frame};-700:{damaged}")
    assert f"{mhz} MHz SX1262 WM-BUS {mode}" in g and "1 meter  1 valid" in g, g
    assert f"{size}-byte frames  1 rejected" in g, g
    assert any(re.search(r"XQZ 000 Water ENCRYPTED \d+s +1 +-76\.3", row) for row in heard(g)), g


def layout_reads(item):
    name, args = item
    g = grid(f"heard-{name}", *args, x="~150", LSSIM_FSK=AIR)
    rows = heard(g)
    assert len(rows) >= 6 and "136 valid" in g and "0 rejected" in g, (name, g)
    same = [r for r in rows if re.search(r"XQZ +007 +Water ", r)]
    assert len(same) == 2 and "OPEN" in same[0] and "ENCRYPTED" in same[1], (name, same)
    assert "82543007" not in g and "81432007" not in g and "81345" not in g, name
    layout_ok(f"heard-{name}", args)
    g = grid(f"idle-{name}", *args, x="~800")
    assert "NO METERS HEARD" in g and "FINDING FRAME SIZE" in g and "868.950 MHz" in g, (name, g)
    assert re.search(r"NOISE -\d+\.\d dBm", g) and re.search(r"LISTENED 00:00:3\d", g) and "30 s ago" in g, (name, g)
    layout_ok(f"idle-{name}", args)
    return len(rows)


def the_choice():
    # First time: American, and E crosses over and back; each is saved.
    g = grid("us", rec="x=0")
    assert "HOUSE" in g and "READINGS" in g and re.search(r"OPTIONS[ |]*\n.*\bUS\b", g) and "EUROPE" not in g, g
    g = grid("to-eu", x="+e,~6", rec="x=0")
    assert "saved mtr_eu=1" in g and "EUROPE" in g and "868.950 MHz SX1262 WM-BUS T" in g and "HOUSE" not in g, g
    g = grid("and-back", x="+e,~6,+e,~6", rec="x=0")
    assert "saved mtr_eu=0" in g and "HOUSE" in g and "912.600 MHz RTL-SDR" in g and "WM-BUS" not in g, g
    # OPTIONS: REGION is the first after the level.
    g = grid("options", x="+o,~4", rec="x=0")
    assert "REGION" in g and re.search(r"us ert", g, re.I) and "CENTRE" in g and "SHOW" in g, g
    g = grid("options-set", x="+o,~4,@down,@enter,~6", rec="x=0")
    assert "saved mtr_eu=1" in g and "REGION" in g and re.search(r"eu wm-bus", g, re.I) and "MODE" in g, g
    assert "CENTRE" not in last(g) and "CH TIME" not in last(g) and "WM-BUS T" in g, g
    # A saved value nobody could have saved falls back.
    g = grid("bad-mode", rec="mtr_eu=1,mtr_wm=9")
    assert "WM-BUS T" in g, g


def the_keys():
    air = {"LSSIM_FSK": AIR}
    g = grid("mode", x="~150,+m,~6", **air)
    assert "saved mtr_wm=3" in g and "WM-BUS C B" in g and "0 meters  0 valid" in g and not heard(g), g
    g = grid("size", x="~150,+s,~6", **air)
    assert "34 meters  136 valid" in g and "FINDING FRAME SIZE" in g and "AUTO" in g and heard(g), g
    g = grid("paused", x="~20,+l,~6")
    assert "STOPPED" in g and "PAUSED. LISTEN starts it" in g and "NOISE" not in g and "(o)" not in g, g
    g = grid("again", x="~20,+l,~6,+l,~20")
    assert "LISTENING" in g and re.search(r"NOISE -\d", g), g
    g = grid("scrolled", "--corep4x", x="~150,@down,@down,~2", **air)
    m = re.search(r"METERS 3-(\d+)/34", g)
    assert m and "82543" not in g and not any("OPEN" in r and " 007 " in r for r in heard(g)), g
    g = grid("cleared", x="~150,+o,~4,@down,@down,@enter,~4,@esc,~4", **air)
    assert "0 meters  0 valid" in g and "NO METERS HEARD" in g and "WM-BUS C A" in g, g
    g = grid("radio", x="+r,~4")
    assert "protocol radio" in g and "SX1262" in g, g


def the_visit():
    # HOME and back: the addresses were let go, the region was not.
    g = grid("left", x="~150,@esc,~6", LSSIM_FSK=AIR)
    assert "LAKESHARK  HOME" in last(g), g
    g = last(grid("back", x="~150,@esc,~6,!meters,~6", LSSIM_FSK=AIR))
    assert "WM-BUS C A" in g and "LISTENING  0 meters  0 valid" in g and "AUTO" in g and not heard(g), g


def the_radio():
    g = grid("lr2021", x="~150", LSSIM_LORA="lr2021", LSSIM_FSK=AIR)
    assert "868.950 MHz LR2021 WM-BUS C A" in g and "34 meters" in g, g
    g = grid("sq-none", "--corep4x", LSSIM_NO_LORA="1")
    assert "NO LORA RADIO" in g and "PICK RADIO" in g and "REGION" in g and "NOISE" not in g, g


def the_square():
    g = grid("sq-us", "--corep4x", rec="x=0")
    assert "HOUSE" in g and all(k in g for k in ("LISTEN", "RADIO", "UNPIN", "NAME", "REGION")), g
    layout_ok("sq-us", ["--corep4x"])
    row, col = next((int(l[:4]), l[4:].index("REGION") + 2) for l in g.splitlines()
                    if re.match(r"^ *\d+ ", l) and "REGION" in l)
    g = grid("sq-tap", "--corep4x", x=f"{col}:{row},~6", rec="x=0")
    assert "saved mtr_eu=1" in g and "868.950 MHz" in g and "Europe" in g and "MODE" in g and "SIZE" in g, g


def the_desk():
    g = last(grid("desk", "-l", app="desk", x="!meters,~160", LSSIM_FSK=AIR))
    assert "34 meters  136 valid" in g and "MODE C A" in g and "FIND SIZE" in g and "NAME..." not in g, g
    assert len(heard(g)) >= 6, g
    g = last(grid("desk-us", "-l", app="desk", x="!meters,~10", rec="x=0"))
    assert "HOUSE" in g and "NAME..." in g and "FIND SIZE" not in g, g


with ThreadPoolExecutor(4) as pool:
    modes = [pool.submit(mode_reads, m) for m in GOLDEN]
    shown = dict(zip(LAYOUTS, pool.map(layout_reads, LAYOUTS.items())))
    rest = {f.__name__: pool.submit(f) for f in (the_choice, the_keys, the_visit, the_radio, the_square, the_desk)}
    for m, job in zip(GOLDEN, modes):
        job.result()
        print(f"PASS mode {m}: size found, one frame read, one refused")
    for name, n in shown.items():
        print(f"PASS {name}: {n} of {METERS} meters, and the channel while there are none")
    assert shown["td-portrait"] > shown["td-landscape"] and shown["tab5-portrait"] > shown["tab5-landscape"], shown
    bad = 0
    for name, job in rest.items():
        why = job.exception()
        bad += why is not None
        print("FAIL" if why else "PASS", name.replace("_", " "))
        if why:
            traceback.print_exception(why)
    sys.exit(bad != 0)
