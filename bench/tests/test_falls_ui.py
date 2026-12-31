"""FALLS as a user meets it, through the simulator: no key twice, a typed
frequency on every radio, a range from any FROM to any TO, LIVE and SWEEP,
and a mark that opens in the app chosen for it."""
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

exe = Path(sys.argv[1]).resolve()
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get("LSSIM_TEST_OUT", exe.parent / "falls-ui"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
LR = dict(LSSIM_AIR="1", LSSIM_LRIQ="1", LSSIM_LR_CHIP="1", LSSIM_LORA="lr2021")
C6 = dict(LSSIM_C6_WIDE="1", LSSIM_LORA="lr2021")
FM = dict(LSSIM_WF_FM="162550000", LSSIM_BAND="1", LSSIM_NO_LORA="1")
P25 = dict(LSSIM_NO_LORA="1")
SHAPES = {"up": [], "side": ["-l"], "m5": ["--corep4x"], "tft": ["--tft"]}


def sim(name, env, *args):
    r = subprocess.run([str(exe), "falls", "-d", "-A", "77", "-f", "12", *args, "-o", str(out / (name + ".bmp"))],
                       env=dict(base, LSSIM_FALLS_LIST="1", **env), cwd=bench, text=True, capture_output=True,
                       errors="replace", timeout=120)
    assert r.returncode == 0, (name, r.returncode, r.stdout[-800:], r.stderr[-800:])
    (out / (name + ".bmp")).unlink(missing_ok=True)
    return r.stdout


def cell(text, word, last=True):
    rows = [m.groups() for m in (re.match(r"^\s*(\d+) (.*)", l) for l in text.splitlines()) if m]
    for n, rest in reversed(rows) if last else rows:
        if word in rest:
            return f"{rest.index(word) + 1}:{n}"
    raise AssertionError((word, text[-3000:]))


def view(text):
    m = re.search(r"^view (.+) (LIVE|SWEEP) (\d+) (\d+) on (.*)$", text, re.M)
    return m[1], m[2], int(m[3]), int(m[4]), m[5].strip()


def around(v, hz):
    assert v[1] == "LIVE" and abs((v[2] + v[3]) // 2 - hz) <= 2000, (v, hz)


def controls(shape, name, env, keys):
    text = sim(f"list-{name}-{shape}", env, *SHAPES[shape], *(["-k", keys] if keys else []))
    got = re.findall(r"^control (\d) (.) (.*)$", text, re.M)
    page = [c[2] for c in got if c[0] == "0"]
    assert page == ["RADIO", "FREQ", "VIEW", "RANGE"], (name, shape, page)
    labels = [c[2].upper().strip() for c in got]
    twice = {l for l in labels if labels.count(l) > 1}
    assert not twice, (name, shape, twice, got)
    ids = [c[1] for c in got if c[0] == "1"]
    assert len(ids) == len(set(ids)), (name, shape, ids)
    for gone in ("DISPLAY", "KEYPAD", "BACK", "OPTIONS"):
        assert gone not in labels, (name, shape, gone)
    tray = [c[2] for c in got if c[0] == "1"]
    for must in ("HOLD", "ZOOM", "COLOURS", "CONTRAST", "PEAKS", "SPEED", "DETAIL", "SPLIT", "SAVE FREQ",
                 "REF LEVEL", "DYN RANGE", "AVERAGE", "CAPTURE"):
        assert must in tray, (name, shape, must, tray)
    assert ("FRONT END" in tray) == (not name.startswith("c6")), (name, shape, tray)
    assert ("STEP" in tray) == (view(text)[1] == "LIVE"), (name, shape, tray)
    assert ("CHANNELS" in tray) == (name.startswith("c6")), (name, shape, tray)


def no_key_twice():
    cases = [("lr-live", LR, ""), ("lr-sweep", LR, "v"), ("fm-live", FM, ""), ("fm-sweep", FM, "v"),
             ("p25", P25, ""), ("c6-sweep", C6, ""), ("c6-live", C6, "v")]
    with ThreadPoolExecutor(4) as pool:
        list(pool.map(lambda j: controls(*j), [(s, *c) for s in SHAPES for c in cases]))


def typed():
    around(view(sim("typed-lr", LR, "-k", "t446.1", "-K", "", "-x", "@enter,~3")), 446100000)
    around(view(sim("typed-lr-sweep", LR, "-k", "vt446.1", "-x", "@enter,~3")), 446100000)
    around(view(sim("typed-fm", FM, "-k", "t446.1", "-x", "@enter,~3")), 446100000)
    around(view(sim("typed-c6", C6, "-k", "t2437", "-x", "@enter,~3")), 2437000000)
    v = view(sim("typed-p25", P25, "-k", "t853.2", "-x", "@enter,~3"))
    assert v[0] == "P25"; around(v, 853200000)
    # Out of reach: what it takes is said, and the entry stays.
    text = sim("typed-far", C6, "-k", "t446.1", "-x", "@enter,~2")
    assert view(text)[1] == "SWEEP" and "446.1_" in text and "C6 takes 1950-2700 MHz; RADIO: RTL-SDR can" in text, text[-3000:]
    text = sim("typed-high", LR, "-k", "t5800", "-x", "@enter,~2")
    assert "LR2021 takes" in text and "5800" in text, text[-3000:]


def ranges():
    for name, env, a, b, lo, hi in (("lr", LR, "410", "470", 410000000, 470000000),
                                    ("lr-swapped", LR, "470", "410", 410000000, 470000000),
                                    ("c6", C6, "2420", "2450", 2420000000, 2450000000)):
        first = "vn" if env is LR else "n"
        at = cell(sim("range-" + name, env, "-k", first), "CUSTOM")
        v = view(sim("range-" + name, env, "-k", first, "-x", f"{at},+{a},@enter,+{b},@enter,~3"))
        assert v[1:4] == ("SWEEP", lo, hi), (name, v)
        # LIVE and back again keeps the range.
        v = view(sim("range-" + name, env, "-k", first, "-x", f"{at},+{a},@enter,+{b},@enter,~3,+v,~3,+v,~3"))
        assert v[1:4] == ("SWEEP", lo, hi), (name, "after LIVE", v)
    # Kept under a name, chosen again, thrown away again.
    step = f"{cell(sim('keep', LR, '-k', 'vn'), 'CUSTOM')},+410,@enter,+470,@enter,~3,+n,~3"
    listed = sim("keep", LR, "-k", "vn", "-x", step)
    step += f",{cell(listed, 'KEEP THIS')},~3,+PMR,@enter,~3,+n,~3"
    listed = sim("keep", LR, "-k", "vn", "-x", step)
    assert "410-470PMR" in listed and "KEEP THIS" not in listed, listed[-3000:]
    other = f"{step},{cell(listed, 'US915 ISM')},~3,+n,~3"
    listed = sim("keep", LR, "-k", "vn", "-x", other)
    assert view(listed)[2:4] == (902000000, 928000000), view(listed)
    v = view(sim("keep", LR, "-k", "vn", "-x", f"{other},{cell(listed, '410-470PMR')},~3"))
    assert v[1:4] == ("SWEEP", 410000000, 470000000), v
    # A listed band over 2147 MHz: a signed 32 bit number made 0 of it.
    page = "~20"
    high = sim("high", LR, "-k", "vn", "-x", page)
    if "2400-2483.5" not in high:
        page = "~20,S45:62>8:62,~20"
        high = sim("high", LR, "-k", "vn", "-x", page)
    assert "2400-2483.5" in high and "1500-2740" in high + sim("high", LR, "-k", "vn", "-x", "~20,S45:62>8:62,~20"), high[-3000:]
    v = view(sim("high", LR, "-k", "vn", "-x", f"{page},{cell(high, '2.4G ISM')},~3"))
    assert v[1:4] == ("SWEEP", 2400000000, 2483500000), v
    # A row still being heard leaves the scale alone: the floor of a quiet band is no -200 dBm.
    text = sim("floor", LR, "-k", "v", "-x", "~200")
    axis = [int(a) for a in re.findall(r"(?m)^ *\d+ +(-\d{2,3})(?: dBm)?\b", text)]
    assert axis and min(axis) > -150, axis
    spans = sim("spans", C6, "-k", "vn")
    for s in ("16 MHz", "40 MHz", "80 MHz"):
        assert s in spans, s


def opens():
    """Tap TUNE, choose the app: it stands on the frequency typed here."""
    cases = [
        ("here", LR, "446.1", "HERE", "FALLS", None),
        ("nfm", LR, "446.1", "NFM", "RECEIVER", "fm"),
        ("nfm-rtl", FM, "446.1", "NFM", "RECEIVER", "fm"),
        ("am-rtl", FM, "121.5", "AM RTL", "RECEIVER", "fm"),
        ("wfm-rtl", FM, "98.1", "WFM", "RECEIVER", "fm"),
        ("p25", FM, "851.5", "P25", "P25", "p25"),
        ("pagers", FM, "929.6", "PAGERS", "RECEIVER", "fm"),
        ("subghz", LR, "433.92", "SUB-GHZ", "SUB-GHZ", "433.92"),
        ("labs", LR, "915", "LORA LABS", "", "915.0"),
    ]
    for name, env, mhz, choice, screen, where in cases:
        hz = round(float(mhz) * 1e6)
        lead = ["-k", "t" + mhz]
        listed = sim("open-" + name, env, *lead, "-x", "@enter,~3,+y,~2")
        assert "HERE" in listed, (name, listed[-3000:])
        row = {"PAGERS": "PAGERS", "P25": "P25"}.get(choice, choice)
        text = sim("open-" + name, env, *lead, "-x", f"@enter,~3,+y,~2,{cell(listed, row)},~4")
        v = view(text)
        assert screen in v[4].upper(), (name, v)
        if where in ("fm", "p25"):
            got = int(re.search(rf"^heard .*{where} (\d+)", text, re.M)[1])
            assert got == hz, (name, got, hz)
        elif where:
            assert where in text, (name, where, text[-3500:])
        # BACK is FALLS again, as it was.
        if screen != "FALLS":
            v = view(sim("open-" + name, env, *lead, "-x", f"@enter,~3,+y,~2,{cell(listed, row)},~4,@esc,~4"))
            assert v[4] == "FALLS", (name, "back", v)
            if env is LR:
                around(v, hz)
    far = sim("open-far", LR, "-k", "t446.1", "-x", "@enter,~3,+y,~2")
    for no in ("ADS-B", "AIS", "ZIGBEE", "PAGERS LR"):
        assert no not in far, no


def tray_keeps_dial():
    """Turning the tray's page leaves the picture behind it where it is."""
    shot = sim("tray-page", FM, "-x", "28:69,~20,S45:59>8:59,~30")
    assert "2/2" in shot and re.search(r"162\.422 +162\.550000 RTL-SDR .* 162\.678", shot.rsplit("LAKESHARK", 1)[-1]), shot[-4500:]


def c6_whole():
    """The C6 has the gain, the marks and one question like any other radio."""
    text = sim("c6-gain", C6, "-k", ";")
    assert re.search(r"GAIN \d+/79", text), text[-3000:]
    auto = sim("c6-gain", C6, "-k", ";", "-x", f"{cell(text, 'AUTO')},~3")
    assert "GAIN AUTO" in auto, auto[-3000:]
    back = sim("c6-gain", C6, "-k", ";", "-x", f"{cell(text, 'AUTO')},~3,{cell(text, 'AUTO')},~3")
    assert re.search(r"GAIN 42/79", back), back[-3000:]
    assert "11 12 13" in sim("c6-marks", C6, "-k", "ll")
    env = dict(LR, LSSIM_C6_WIDE="ask")
    asked = sim("c6-ask", env, "-k", "r", "-x", f"{cell(sim('c6-ask', env, '-k', 'r'), 'C6')},~3")
    assert "PAUSE WI-FI AND BLUETOOTH?" in asked and view(asked)[0] != "C6", asked[-3000:]
    route = f"{cell(sim('c6-ask', env, '-k', 'r'), 'C6')},~3,{cell(asked, '  PAUSE  ')},~3"
    on = sim("c6-on", env, "-k", "r", "-x", route)
    assert view(on)[0] == "C6" and "WI-FI PAUSED" in on, on[-3000:]


for part in (no_key_twice, typed, ranges, tray_keeps_dial, c6_whole, opens):
    if len(sys.argv) > 2 and part.__name__ != sys.argv[2]:
        continue
    part()
    print("PASS:", part.__name__)
