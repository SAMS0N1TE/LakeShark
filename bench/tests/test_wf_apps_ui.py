"""Every app that shows the shared waterfall, on every shape and with every
radio: a carrier goes through that radio's own transform and has to stand in
its own pixel column, in the trace and in the picture, at once, looked at
closer and after the radio has moved. Nothing blank, nothing old, dark noise."""
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

exe = Path(sys.argv[1]).resolve()
only = sys.argv[2:]
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get("LSSIM_TEST_OUT", exe.parent / "wf-apps"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
SHAPES = {"up": [], "side": ["-l"], "m5": ["--corep4x"], "tft": ["--tft"], "window": []}

FM = dict(LSSIM_NO_LORA="1", LSSIM_WF_FM="162550000")
FM_LR = dict(LSSIM_LRIQ="1", LSSIM_LORA="lr2021", LSSIM_FM_LR="1", LSSIM_LR_IQ="1")
LR = dict(LSSIM_AIR="1", LSSIM_LRIQ="1", LSSIM_LR_CHIP="1", LSSIM_LORA="lr2021")
C6 = dict(LSSIM_C6_WIDE="1", LSSIM_LORA="lr2021")
P25 = dict(LSSIM_NO_LORA="1")
# name, app, radio, keys to the page, carrier, where the radio goes next
CASES = [
    ("fm", "fm", FM, "3", 162570000, 162600000),
    ("fm-strip", "fm", FM, "", 162570000, 162600000),
    ("fm-lr", "fm", FM_LR, "3", 162560000, 162575000),
    ("fm-strip-lr", "fm", FM_LR, "", 162560000, 162575000),
    ("radio", "radio", FM, "", 162570000, 162600000),
    ("p25", "p25", P25, "2", 851030000, 851062500),
    ("subghz-lr", "subghz", dict(LR, LSSIM_SUBGHZ_STYLE="4", LSSIM_RTL="absent"), "2n", 433940000, None),
    ("falls", "falls", FM, "", 162570000, 162600000),
    ("falls-p25", "falls", dict(P25, LSSIM_P25="1"), "", 851030000, None),
    ("falls-lr", "falls", LR, "", 433940000, 433980000),
    ("falls-c6", "falls", C6, "", 2440000000, None),
    ("falls-sweep", "falls", dict(LR, LSSIM_LR_FALLS="sweep:430000000:440000000"), "", 433940000, None),
    ("fm-sx", "fm", dict(FM_LR, LSSIM_LORA="sx1262"), "3", 162556000, None),
    ("fm-lr-wide", "fm", dict(FM_LR, LSSIM_LR_SPAN="1"), "3", 162650000, None),
    ("fm-hf", "fm", dict(LSSIM_NO_LORA="1", LSSIM_HF="usb"), "3", 14205000, None),
    ("radio-lr", "radio", FM_LR, "", 162560000, None),
    ("p25-lr", "p25", dict(LSSIM_P25_LR="1", LSSIM_LRIQ="1", LSSIM_LORA="lr2021", LSSIM_RTL="absent"), "2", 851030000, None),
    ("dmr", "p25", P25, "6", 851030000, None),
    # The SDK's own radio plays its own carriers; the first comes and goes.
    ("spectre", "lap", dict(LSSIM_NO_LORA="1", LAPSIM="spectre"), "", 433941000, None),
    ("dissect", "lap", dict(LSSIM_NO_LORA="1", LAPSIM="dissect"), "s", 433920000, None),
]
DESK = dict(LSSIM_GRID="148x50", LSSIM_DESK_MAX="1")
WINDOWS = [
    ("desk-falls", "desk", dict(FM, LSSIM_DESK_OPEN="falls", **DESK), "", 162570000, None),
    ("desk-fm", "desk", dict(FM, LSSIM_DESK_OPEN="fm", **DESK), "3", 162570000, None),
    ("desk-p25", "desk", dict(P25, LSSIM_DESK_OPEN="p25", **DESK), "2", 851030000, None),
]
ZOOMS = {"fm", "fm-strip", "fm-lr", "fm-strip-lr", "p25", "falls", "falls-p25", "falls-lr", "falls-c6", "falls-sweep", "fm-sx", "p25-lr"}
TAPS = ZOOMS - {"fm-strip-lr"}
NUM = r"(-?\d+(?:\.\d+)?)"
LINE = re.compile(rf"^probe (\S+) box {NUM} {NUM} {NUM} {NUM} px {NUM} band {NUM} {NUM} bins {NUM} trace {NUM} fall {NUM} "
                  rf"dial {NUM} dialhz {NUM} mark {NUM} {NUM} noise {NUM} {NUM} gaps {NUM} lines {NUM} stray {NUM} peak {NUM} dB want {NUM}", re.M)
KEYS = "x y w h px left width bins trace fall dial dial_hz mark mark_hz noise level gaps lines stray peak want".split()


def look(name, shape, app, env, keys, *more, frames=60, **extra):
    r = subprocess.run([str(exe), app, "-A", "77", "-f", str(frames), *SHAPES[shape], *(["-k", keys] if keys else []), *more,
                        "-o", str(out / f"{name}-{shape}.bmp")],
                       env=dict(base, LSSIM_WF_PROBE="1", **env, **extra), cwd=bench, text=True, capture_output=True,
                       errors="replace", timeout=170)
    assert r.returncode == 0, (name, shape, r.returncode, r.stdout[-500:], r.stderr[-500:])
    got = [dict(zip(KEYS, map(float, m.groups()[1:])), at=m[1]) for m in LINE.finditer(r.stdout)]
    assert got, (name, shape, r.stdout[-800:])
    (out / f"{name}-{shape}.bmp").unlink(missing_ok=True)
    return got


def true(name, shape, p, tone, moved=False):
    say = (name, shape, p)
    # A column is as narrow as the panel; a bin may be wider than one.
    near = 1.6 + p["px"] / p["bins"] / 2
    assert abs(p["trace"] - p["want"]) <= near, ("trace",) + say
    if name != "dissect":       # its carrier is too weak to be one in the picture
        assert abs(p["fall"] - p["want"]) <= near, ("picture",) + say
    assert abs(p["want"] - (tone - p["left"]) / p["width"] * p["px"]) < 0.2, say
    assert p["gaps"] == 0, ("blank columns",) + say
    assert name == "spectre" or p["stray"] <= (2 if moved else 0), ("old lines",) + say
    assert p["noise"] <= 30, ("noise not dark",) + say
    line = p["dial"] if p["dial"] >= 0 else p["mark"]
    if line >= 0 and p["dial_hz"]:
        assert abs(line - (p["dial_hz"] - p["left"]) / p["width"] * p["px"]) <= 1.01, ("dial line",) + say
    # A point for every pixel, or all the radio's transform has.
    assert p["bins"] >= min(p["px"], 450), ("blocks",) + say


def one(case):
    (name, app, env, keys, tone, to), shape = case
    env = dict(env, LSSIM_WF_TONE=str(tone))
    first = look(name, shape, app, env, keys)[-1]
    true(name, shape, first, tone)
    if name in ZOOMS:
        strip = "strip" in name and "bins 512" and shape != "m5"
        near = look(name + "-zoom", shape, app, env, keys + ("z" if strip else "zz"), frames=90)[-1]
        assert near["width"] <= first["width"] / 1.9, (name, shape, "no closer", first, near)
        true(name + "-zoom", shape, near, tone)
    if name in TAPS:
        # A tap two thirds along marks the frequency under the finger.
        c, r = int(first["x"] + first["w"] * 2 / 3), int(first["y"] + first["h"] / 2)
        tap = look(name + "-tap", shape, app, env, keys, "-x", f"~20,{c}:{r},~20")[-1]
        px = (c - tap["x"] + 0.5) * tap["px"] / tap["w"]
        assert tap["mark"] >= 0 and tap["mark_hz"], (name, shape, "no mark", tap)
        assert abs(tap["mark"] - (tap["mark_hz"] - tap["left"]) / tap["width"] * tap["px"]) <= 1.01, (name, shape, "mark", tap)
        # Not further from it than the tuning step snaps, half of 25 kHz at most.
        assert abs(tap["mark"] - px) <= 11 + 12500 / tap["width"] * tap["px"], (name, shape, "tap", px, tap)
        true(name + "-tap", shape, tap, tone)
    if to:
        went = look(name + "-retune", shape, app, env, keys, frames=70, LSSIM_WF_RETUNE=f"{100 if keys else 40}:{to}")[-1]
        middle = went["left"] + went["width"] / 2
        assert abs(middle - to) < 2000, (name, shape, "not there", middle, to)
        true(name + "-retune", shape, went, tone, moved=True)


jobs = [(c, s) for c in CASES for s in SHAPES if s != "window"] + [(c, "window") for c in WINDOWS]
jobs = [j for j in jobs if not only or any(o in j[0][0] for o in only)]
bad = 0
with ThreadPoolExecutor(int(os.environ.get("LSSIM_JOBS", "4"))) as pool:
    for job, f in [(j, pool.submit(one, j)) for j in jobs]:
        try:
            f.result()
        except Exception as e:
            bad += 1
            print("FAIL", job[0][0], job[1], str(e)[:700])
if not only or "rtltcp" in only:
    # The simulator's client is sent carriers at -0.21 and four more places of 1.024 MHz.
    r = subprocess.run([str(exe), "rtltcp", "-d", "-A", "77", "-f", "90", "-o", str(out / "rtltcp.bmp")], cwd=bench, text=True,
                       env=dict(base, LSSIM_RTLTCP="1"), capture_output=True, errors="replace", timeout=60)
    peak = re.search(r"PEAK (\d+\.\d+)", r.stdout)
    if not peak or abs(float(peak[1]) - (433.920 - 0.21 * 1.024)) > 0.0015:
        bad += 1
        print("FAIL rtltcp", peak and peak[0])
print(f"{len(jobs)} looks at the shared waterfall, {bad} wrong")
sys.exit(bool(bad))
