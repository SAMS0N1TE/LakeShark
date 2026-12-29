"""Start on HOME with an empty card and the normal tab layout."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from PIL import Image

exe = str(Path(sys.argv[1]).resolve())
env = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}
env.update(LSSIM_EMPTY="1", LSSIM_RTL="absent", LSSIM_SDR="none")
missing = dict(LSSIM_NO_LORA="1")
chip = dict(LSSIM_LORA="lr2021", LSSIM_LRIQ="1")
card = dict(LSSIM_STORE_FRESH="1", LAPSIM="dice")


def run(app, taps="", *flags, frames=8, **extra):
    args = [exe, app, "--no-tabs", "-d", "-A", "40", "-f", str(frames), *flags]
    if taps:
        args.extend(["-x", taps])
    return subprocess.check_output(args + ["-o", "screen.bmp"], text=True, cwd=folder,
                                   env={**env, **extra}, timeout=20)


def tap(taps, word, wait, **fixture):
    # The bottom bar wraps above the rounded corners. Tap the painted label.
    grid = run("home", taps, **fixture)
    for line in reversed(grid.splitlines()):
        if line[:4].strip().isdigit() and word in line[4:]:
            return f"{taps},{line.index(word,4)-4+len(word)//2}:{int(line[:4])},~{wait}"
    raise AssertionError((word, grid))


with tempfile.TemporaryDirectory() as folder:
    # A large-font tray has one row per page. Walk every page with a
    # finger and check both painted rules, including the last partial row.
    pages = {"home": (("FIND", "RADIO", "QUICK", "SLOTS"), ("SWIPE", "EDIT", "GROUP", "SAVE"), ("LOAD", "RESET")),
             "radios": (("ANT", "MMCX1", "BT", "WI-FI"), ("RTL RF", "HRF RF", "LR RF", "BACK"))}
    swipe = ",S25:15>5:15,~6"
    def options(app, page, action="", **fixture):
        return run(app, "+o,~4" + swipe * page + action, "--corep4x", "-F", "2",
                   LSSIM_LAYOUT="1", **fixture)

    for app, expected in pages.items():
        seen = []
        for page, names in enumerate(expected):
            text = options(app, page)
            frame = text.rsplit("layout-frame ", 1)[-1]
            grid = "\n".join(l[4:] for l in text.splitlines() if l[:4].strip() in ("13", "14", "15"))
            assert f"{page+1}/{len(expected)}" in grid and all(n in grid for n in names), grid
            keys = [json.loads(line[11:]) for line in frame.splitlines()
                    if line.startswith('layout-key {"kind":"sheet"')]
            assert len(keys) == len(names), frame
            hits = [int(line.split()[1]) for line in frame.splitlines() if line.startswith("layout-hit ")]
            assert hits == list(range(len(seen), len(seen) + len(names))), frame
            seen.extend(hits)
            with Image.open(Path(folder) / "screen.bmp") as im:
                row = [k["box"] for k in keys]
                if page == 0:
                    full = row
                assert row == full[:len(names)], row
                assert full[0][0] + full[-1][0] + full[-1][2] == im.width, full
                assert len({w for x, y, w, h in row}) == 1, row
                for key, name in zip(keys, names):
                    x, y, w, h = key["box"]
                    lines = 1 if name in ("ANT", "RTL RF", "HRF RF", "BACK") else 2
                    assert len(key["labels"]) == lines, key
                    for lx, ly, lw, lh in key["labels"]:
                        assert abs(2*lx + lw - 2*x - w) <= 1 and y < ly < ly+lh < y+h, key
                    for edge in (y, y+h-1):
                        rule = im.crop((x, edge, x+w, edge+1)).convert("RGB")
                        assert rule.getbbox() and len(rule.getcolors()) == 1, (app, x, edge)
        assert seen == list(range(10 if app == "home" else 8)), seen

    for app, index, result in (
        ("home", 0, "ALL APPS"), ("home", 1, "off||on"), ("home", 2, "on||off"),
        ("home", 3, "QUICK STRIP"), ("home", 4, "RIGHT EDGE"), ("home", 5, "EDITING HOME"),
        ("home", 6, "NEW GROUP"), ("home", 7, "no sd"), ("home", 8, "no sd"), ("home", 9, "RESET HOME?"),
        ("radios", 0, "RADIOS > ANTENNAS"), ("radios", 1, "rx+tx"), ("radios", 2, "off||on"),
        ("radios", 3, "on||off"), ("radios", 4, "BIAS-T"), ("radios", 5, "RF AMP"),
        ("radios", 6, "FRONT END / LR2021"), ("radios", 7, "not plugged in")):
        screen = options(app, index//4, f",{3+8*(index%4)}:15,~6", **chip).rsplit("layout-frame ", 1)[-1]
        grid = "\n".join(l[4:] for l in screen.splitlines() if l[:4].strip().isdigit())
        assert result.replace(" ", "") in grid.replace(" ", ""), (app, index, grid)

    signals = "23:6,~8,6:7,~10"
    absent = run("home", signals, **missing)
    assert "LAKESHARK  FALLS" in absent and "No receiver detected" in absent, absent
    assert "Plug in an SDR or tap RADIO" in absent
    radio = run("home", signals + ",6:2,~4", LSSIM_LAYOUT="1", **missing)
    assert "LoRa\tNo LoRa chip answered at boot" in radio, radio
    assert re.search(r"(?m)^ *\d+ +RADIO *$", radio) and re.search(r"\| +LoRa +\|.*\n.*\| +No chip +\|", radio), radio
    radios = "8:29,~8,23:9,~8"
    assert "No chip detected" in run("home", radios, **missing)
    assert "LR2021 parked" in run("home", radios, **chip)
    for shape in ([], ["-l"]):
        assert "No chip detected" in run("radios", "", *shape, **missing)
        assert "LR2021 parked" in run("radios", "", *shape, **chip)
        assert "No receiver detected" in run("falls", "", *shape, **missing)

    live = run("home", signals + ",~100", LSSIM_LR_CHIP="timed", **chip)
    assert "on-chip FFT" in live and "LR CHIP 250k" in live, live
    samples = []
    for mode in ("baseline", "timed"):
        grid = run("falls", frames=251, LSSIM_LR_CHIP=mode, **chip)
        line = next(s for s in grid.splitlines() if s.startswith("synthetic "))
        print(mode, line)
        samples.append(dict(part.split("=") for part in line.split()[1:]))
    before, after = samples
    for key in ("ms", "frames", "per_row", "bins", "levels"):
        assert before[key] == after[key], samples
    assert int(after["bins"]) == 256 and int(after["per_row"]) == 20
    assert int(after["accepted"]) >= 1.9 * int(before["accepted"]) > 0
    left, valley, right = map(float, after["levels"].split(","))
    assert left > right > valley + .35

    store = "8:29,~8,42:21,~10"
    offline = dict(card, LSSIM_STORE_OFFLINE="1")
    assert "IN LINK" in run("home", store, **offline)
    link = tap(store, "WI-FI", 8, **offline)
    assert "OFFLINE NO WI-FI" in run("home", link, **offline)
    joined = tap(tap(link, "NEXT", 4, **offline), "JOIN", 8, **offline)
    assert "ONLINE Nearby 3" in run("home", joined, **offline)
    assert "OFFLINE NO WI-FI" in run("home", tap(joined, "LEAVE", 8, **offline), **offline)
    again = joined + ",@esc,~8,42:21,~10,6:21,~2"
    again = tap(tap(again, "GET", 5, **offline), "OPEN", 10, **offline)
    assert "LAKESHARK  DICE" in run("home", again, **offline)
    pick = store + ",6:21,~2"
    assert re.search(r"DICE\s+2\.1\s+GET", run("home", pick, **card))
    install = tap(pick, "GET", 5, **card)
    installed = run("home", install, **card)
    assert "Installed DICE" in installed and "OPEN" in installed, installed
    assert "LAKESHARK  DICE" in run("home", tap(install, "OPEN", 10, **card), **card)
    confirm = tap(install, "REMOVE", 1, **card)
    removed = run("home", tap(confirm, "REMOVE", 4, **card), **card)
    assert "Removed DICE" in removed and "GET" in removed, removed
print("PASS empty HOME, missing hardware, timed spectrum and STORE card lifecycle")
