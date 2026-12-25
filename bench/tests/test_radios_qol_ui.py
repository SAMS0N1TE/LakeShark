"""RADIOS: quality-of-life checks on the handheld face (lssim)."""
import os
import re
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/radios-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "radios", "-d", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True, cwd=bench)


# F10 says what the keys do, O options included, and O opens them.
assert "F10 help" not in grid("land", "-l")
base["LSSIM_KEYPAD"] = "1"
row = " ".join(" ".join(ln[4:].strip(" |") for ln in grid("keys", "-l", "-x", "@f10").splitlines()).split())
del base["LSSIM_KEYPAD"]
assert "ENTER acts" in row and "UP/DOWN pick" in row and " O " in row and " options " in row, row
assert "RADIOS OPTIONS" in grid("land-o", "-l", "-k", "o")
print("PASS the RADIOS key list names O options")

# A key that cannot act says why instead of repeating the state above it.
for land in ([], ["-l"]):
    g = grid("dead" + ("-land" if land else ""), *land)
    assert g.count("NOT PLUGGED IN") == 2 and "NOTHING TO STOP" in g, g
    # The key's own row: a dotted field with only the state word on it.
    assert not re.search(r"\|\.+ (unavailable|none) \.+\|", g), g
print("PASS absent SDRs and an idle service say why their key is dim")

# Large font: everything still on one page, with ALL OFF and OPTIONS as
# three-row keys under it.
for land, tap in (([], "30:43"), (["-l"], "60:18")):
    tag = "-land" if land else ""
    g = grid("f2" + tag, "-F", "2", *land)
    lines = g.splitlines()
    row = next(i for i, ln in enumerate(lines) if "ALL OFF" in ln)
    assert "OPTIONS" in lines[row] and "+---" in lines[row - 1] and "+---" in lines[row + 2], g
    assert all(n in g for n in ("LORA", "GPS", "ANTENNA", "WI-FI", "NRF24", "NFC")) and "NEXT >" not in g, g
    assert "RADIOS OPTIONS" in grid("f2-opt" + tag, "-F", "2", *land, "-x", tap), tap
print("PASS a large font keeps every radio on one page, both ways up")

# Upright there is room for the map: a bar for each radio, fitted or not.
g = grid("map")
at = g.index("10 MHz TO 6 GHz")
assert all(n in g[at:] for n in ("LORA", "RTL-SDR", "HackRF", "NFC", "PLANES", "1G")), g
print("PASS the spectrum map shows every radio")

# ALL OFF turns off what runs and offers it back.
g = grid("quiet", "-k", "a")
assert "BACK ON" in g and "0 of" in g, g
assert "ALL OFF" in grid("quiet-back", "-k", "aa")
print("PASS ALL OFF and BACK ON")
