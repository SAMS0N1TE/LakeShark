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


def centre(g, word):
    """The middle of `word` as lssim counts cells, from the last line it is on."""
    at = [(ln.find(word), y) for y, ln in enumerate(g.splitlines()[-70:]) if word in ln]
    return f"{at[-1][0] + len(word) // 2}:{at[-1][1]}"


# DMR stands on P25's own frame: the same rows, the same keys in the same
# places, and P25 where P25 has DMR.
base["LSSIM_DMR"] = "1"
p25, dmr = grid("p25"), grid("dmr", "-k", "6")
del base["LSSIM_DMR"]
assert key_height(dmr, "OPTIONS") >= 5 and key_height(dmr, "VOICE") >= 5, dmr
for same in ("CALLS", "OPTIONS", "WATERFALL", "TALK", "KEYBOARD", "VOLUME", "STEP"):
    assert same in dmr and centre(p25, same) == centre(dmr, same), (same, dmr)
assert centre(p25, "DMR") == centre(dmr, "P25").replace(centre(dmr, "P25").split(":")[1], centre(p25, "DMR").split(":")[1])
assert "DMR / RECEIVER" in dmr and "SLOT 1" in dmr and "SLOT 2" in dmr, dmr
g = grid("dmr-back", "-k", "6", "-x", centre(p25, "DMR"))
assert "RECEIVER" in g and "DMR / RECEIVER" not in g, g
print("PASS DMR has P25's frame and keys")

# With nothing decoded DMR says how much it heard, here that the receiver has
# given it nothing at all, and names no count of bursts.
for land in ([], ["-l"]):
    g = grid("dmr-count" + ("-land" if land else ""), *land, "-k", "6")
    assert "SYMBOLS 0k" in g and "NOTHING FROM THE RECEIVER" in g and "BURSTS" not in g, g
print("PASS DMR with nothing decoded says how much it heard")

# P25 waiting on a LoRa chip another task holds says where the STOP is.
env = dict(base, LSSIM_P25_LR="wait")
for land in ([], ["-l"]):
    g = subprocess.check_output([exe, "p25", "-d", *land, "-o", str(out / "lr-wait.bmp")],
                                env=env, text=True, cwd=bench)
    assert "LR2021 IN USE: STOP IT IN RADIOS" in g and "ELSEWHERE" not in g, g
print("PASS a busy LoRa chip points at RADIOS")
