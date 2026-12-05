"""TILES: quality-of-life checks (lssim)."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import zlib

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/tiles-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}

# Twelve installed places, as CartoCore stores them, for a list longer than a page.
sd = out / "sd"
(sd / "installed").mkdir(parents=True, exist_ok=True)
for i in range(12):
    bits = bytes(8192)
    head = b'CCPLACE2' + struct.pack('<II', 0, zlib.crc32(bits)) + f'Place {i:02d}'.encode().ljust(64, b'\0')
    (sd / "installed" / f"{i + 1:08x}.ccpi").write_bytes(head + bits)


def grid(name, *args, **env):
    return subprocess.check_output([exe, "tiles", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


many = {"LSSIM_CARTO_DIR": str(sd)}

# Landscape: the download panel sits beside the list, which shows every region.
g = grid("land", "-l")
assert "DOWNLOADING" in g and "Coastal Maine" in g and " of 5" not in g, g
row = next(ln for ln in g.splitlines() if "DOWNLOADING" in ln)
assert "ON THIS CARD" in row, row
print("PASS landscape lists every region beside the download panel")

# A longer list pages with PREV and NEXT taps.
g = grid("many-land", "-l", **many)
assert "< PREV" in g and "1-7 of 17" in g and "NEXT >" in g, g
g = grid("many-next-land", "-l", "-x", "110:20", **many)
assert "8-14 of 17" in g and "Place 04" in g, g
g = grid("many-next", "-x", "45:57", **many)
assert "of 17" in g and "Coastal Maine" in g, g
print("PASS ON THIS CARD pages by touch")

# Each page's key row names its own keys; BACK on a question says what it keeps.
g = grid("confirm-land", "-l", "-x", "+b", LSSIM_TILES="download35")
assert "Y confirm  BACK keep" in g and "KEEP GOING" in g and "M states" not in g, g
g = grid("transfer-land", "-l", LSSIM_TILES="download35")
assert "BACK cancel (asks first)" in g, g
g = grid("info-land", "-l", LSSIM_TILES="info")
assert "UP/DOWN scroll" in g, g
assert "O options" in grid("card-land", "-l")
print("PASS key rows and KEEP GOING")

# BACK on a place's delete question returns to INSTALLED.
g = grid("delete-land", "-l", "-x", "+s,@f2,@f2", **many)
assert "TILES / INSTALLED" in g and "KEEP IT" in g and "Delete this downloaded place?" in g, g
g = grid("delete-esc-land", "-l", "-x", "+s,@f2,@f2,@esc", **many)
assert "TILES / INSTALLED" in g and "Place 00" in g and "Delete this" not in g, g
print("PASS the delete question keeps the place")
