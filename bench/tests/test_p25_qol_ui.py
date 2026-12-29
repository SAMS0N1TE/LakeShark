"""P25: quality-of-life checks on the handheld face (lssim). Chrome only."""
import os
from pathlib import Path
import re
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

def card_value(g, label):
    lines = g.splitlines()
    for i, line in enumerate(lines[:-1]):
        match = re.search(r"\| *" + re.escape(label) + r" *\|", line)
        if match and line[:4].strip().isdigit():
            return lines[i + 1][match.start() + 1:match.end() - 1].strip(" |")
    raise AssertionError((label, g))


# OPTIONS keeps the profile and talkgroup states on their own keys.
swipe = "S45:66>8:66"
policy = "32:63"
g = grid("opt-profile", "-k", "o", "-x", ",".join([swipe] * 3))
assert "4/5" in g and card_value(g, "PROFILE") == "none" and "ENTER chooses" not in g, g
g = grid("opt-policy", "-k", "o", "-x", policy)
assert "P25 > Talkgroups" in g and card_value(g, "THIS SYSTEM") == "not named", g
assert card_value(g, "ALLOW LIST") == "all", g
g = grid("opt-clear", "-k", "o", "-x", f"{policy},{swipe}")
assert "2/2" in g and card_value(g, "CLEAR TGS") == "clears it" and "ENTER clears" not in g, g
print("PASS P25 OPTIONS values fit their rows")

# HOLD shows the held talkgroup and releases it on a second tap.
g = grid("opt-hold-off", "-k", "o", "-x", policy)
assert card_value(g, "HOLD") == "off", g
g = grid("opt-hold-on", "-k", "o", "-x", f"{policy},44:63")
assert card_value(g, "HOLD") == "TG 1041", g
g = grid("opt-hold-release", "-k", "o", "-x", f"{policy},44:63,44:63")
assert card_value(g, "HOLD") == "off", g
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


def centre(g, word):
    """The middle of the labeled key, using the grid's row numbers."""
    for line in g.splitlines():
        if line[:4].strip().isdigit() and re.search(r"\| *" + re.escape(word) + r" *\|", line[4:]):
            return f"{line[4:].index(word) + len(word) // 2}:{int(line[:4])}"
    raise AssertionError((word, g))


# DMR stands on P25's own frame: the same rows, the same keys in the same
# places, and P25 where P25 has DMR.
base["LSSIM_DMR"] = "1"
p25, dmr = grid("p25"), grid("dmr", "-k", "6")
del base["LSSIM_DMR"]
assert key_height(dmr, "OPTIONS") >= 5 and key_height(dmr, "VOICE") >= 5, dmr
for same in ("CALLS", "OPTIONS", "FALLS", "TALK", "KEYPAD"):
    assert same in dmr and centre(p25, same) == centre(dmr, same), (same, dmr)
for same, row_offset in (("VOLUME", 0), ("STEP 12.5k", -1)):
    p_row = next(line for line in p25.splitlines() if same in line)
    d_row = next(line for line in dmr.splitlines() if same in line)
    assert p_row[4:].index(same) == d_row[4:].index(same) and int(d_row[:4]) - int(p_row[:4]) == row_offset, (p_row, d_row)
assert centre(p25, "DMR") == centre(dmr, "P25")
assert "DMR / RECEIVER" in dmr and "SLOT 1" in dmr and "SLOT 2" in dmr, dmr
g = grid("dmr-back", "-k", "6", "-x", centre(dmr, "P25"))
assert "RECEIVER" in g and "DMR / RECEIVER" not in g, g
print("PASS DMR has P25's frame and keys")

# With nothing decoded DMR says how much it heard, here that the receiver has
# given it nothing at all, and names no count of bursts.
for land in ([], ["-l"]):
    if land:
        compact = grid("dmr-count-compact", *land, "-k", "6")
        assert "DMR / RECEIVER" in compact and "NO SYNC" in compact and "BURSTS" not in compact, compact
        base["LSSIM_KEYPAD"] = "1"  # The shorter keyboard layout opens the decode pane beside the dial.
    g = grid("dmr-count" + ("-land" if land else ""), *land, "-k", "6")
    base.pop("LSSIM_KEYPAD", None)
    assert "SYMBOLS 0k" in g and "NOTHING FROM THE RECEIVER" in g and "BURSTS" not in g, g
print("PASS DMR with nothing decoded says how much it heard")

# P25 waiting on a LoRa chip another task holds says where the STOP is.
env = dict(base, LSSIM_P25_LR="wait")
for land in ([], ["-l"]):
    g = subprocess.check_output([exe, "p25", "-d", *land, "-o", str(out / "lr-wait.bmp")],
                                env=env, text=True, cwd=bench)
    assert "LR2021 IN USE: STOP IT IN RADIOS" in g and "ELSEWHERE" not in g, g
print("PASS a busy LoRa chip points at RADIOS")
