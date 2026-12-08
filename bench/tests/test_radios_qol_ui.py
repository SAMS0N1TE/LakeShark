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


# The key row says what the keys do, O options included, and O opens them.
g = grid("land", "-l")
row = [ln for ln in g.splitlines() if "F10 help" in ln][0]
assert "ENTER acts" in row and "UP/DOWN pick" in row and "O options" in row, row
assert "RADIOS OPTIONS" in grid("land-o", "-l", "-k", "o")
print("PASS the RADIOS key row names O options")

# A key that cannot act says why instead of repeating the state above it.
for land in ([], ["-l"]):
    g = grid("dead" + ("-land" if land else ""), *land)
    assert g.count("NOT PLUGGED IN") == 2 and "NOTHING TO STOP" in g, g
    # The key's own row: a dotted field with only the state word on it.
    assert not re.search(r"\|\.+ (unavailable|none) \.+\|", g), g
print("PASS absent SDRs and an idle service say why their key is dim")

# Large font, paged: < PREV, OPTIONS and NEXT > are three-row keys that
# page and open, not a line of text.
g = grid("f2", "-F", "2")
row = next(i for i, ln in enumerate(g.splitlines()) if "< PREV" in ln)
lines = g.splitlines()
assert "OPTIONS" in lines[row] and "NEXT >" in lines[row], lines[row]
assert "+---" in lines[row - 1] and "+---" in lines[row + 1], g
assert "+ CC1101" in grid("f2-next", "-F", "2", "-x", "26:43")
assert "+ RTL-SDR" in grid("f2-prev", "-F", "2", "-x", "26:43,5:43")
assert "RADIOS OPTIONS" in grid("f2-opt", "-F", "2", "-x", "16:43")
g = grid("f2-land", "-F", "2", "-l")
assert any("< PREV" in ln and "OPTIONS" in ln and "NEXT >" in ln for ln in g.splitlines()), g
print("PASS paged RADIOS has PREV and NEXT keys beside OPTIONS")
