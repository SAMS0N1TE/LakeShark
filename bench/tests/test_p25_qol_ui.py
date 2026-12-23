"""P25: quality-of-life checks on the handheld face (lssim). Chrome only."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/p25-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "p25", "-d", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True, cwd=bench)


# The deck's gain card says its unit, as FM's does.
for land in ([], ["-l"]):
    g = grid("vfo" + ("-land" if land else ""), *land)
    assert "GAIN dB" in g and "VOLUME" in g, g
print("PASS the gain card says dB")

# OPTIONS values read whole in portrait: these three ran past the row.
g = grid("opt-page2", "-k", "o", "-x", "25:66")
assert "none ||" in g and "ENTER chooses" not in g, g
g = grid("opt-policy", "-k", "o", "-x", "20:17")
assert "not named yet / list off here ||" in g, g
assert "clears it ||" in g and "ENTER clears" not in g, g
print("PASS P25 OPTIONS values fit their rows")

# Hold with nothing held says OFF, not "TG 0 / OFF"; holding names the TG.
g = grid("opt-hold-off", "-k", "o", "-x", "20:17")
row = next(ln for ln in g.splitlines() if "Hold current talkgroup" in ln)
assert row.rstrip().endswith(" OFF ||") and "TG 0" not in row, row
g = grid("opt-hold-on", "-k", "o", "-x", "20:17,20:19")
row = next(ln for ln in g.splitlines() if "Hold current talkgroup" in ln)
assert "TG 1041 / HELD" in row, row
print("PASS talkgroup hold reads OFF or the held TG")


def key_height(g, word):
    """Rows of the button whose label row holds `word` (portrait key bar)."""
    lines = g.splitlines()
    at = next(i for i, ln in enumerate(lines) if word in ln and "|" in ln)
    col = lines[at].find(word)
    top = at
    while top > 0 and lines[top - 1][col:col + 1] not in ("=", "-"):
        top -= 1
    bot = at
    while bot + 1 < len(lines) and lines[bot + 1][col:col + 1] not in ("=", "-"):
        bot += 1
    return bot - top + 3


# DMR's portrait keys are thumb height, like the P25 tabs, and P25 still
# answers on them.
g = grid("dmr", "-k", "6")
assert key_height(g, "HOLD") >= 5 and key_height(g, "OPTIONS") >= 5, g
g = grid("dmr-back", "-k", "6", "-x", "10:62")
assert "RECEIVER" in g and "DMR TIER II" not in g, g
print("PASS DMR keys are five rows tall in portrait")

# The DMR count says what it counts: bursts whose slot was not known.
for land in ([], ["-l"]):
    g = grid("dmr-count" + ("-land" if land else ""), *land, "-k", "6")
    assert "0 bursts with no slot" in g and "slot unknown" not in g, g
print("PASS DMR's unknown-slot count says bursts")

# P25 waiting on a LoRa chip another task holds says where the STOP is.
env = dict(base, LSSIM_P25_LR="wait")
for land in ([], ["-l"]):
    g = subprocess.check_output([exe, "p25", "-d", *land, "-o", str(out / "lr-wait.bmp")],
                                env=env, text=True, cwd=bench)
    assert "LR2021 IN USE: STOP IT IN RADIOS" in g and "ELSEWHERE" not in g, g
print("PASS a busy LoRa chip points at RADIOS")
