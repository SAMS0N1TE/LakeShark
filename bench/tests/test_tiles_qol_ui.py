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

def at(g, text):
    """COL:ROW inside `text` where the page shows it."""
    ln = next(ln for ln in g.splitlines() if text in ln and ln[:3].strip().isdigit())
    return "%d:%d" % (ln.index(text) - 4 + 2, int(ln[:3]))


# Sideways: the maps panel and the globe beside the card list, MANAGE for the chosen region.
g = grid("land", "-l")
assert "MAPS READY" in g and "Vermont" in g and "MANAGE" in g and "1-4 of 5" in g, g
row = next(ln for ln in g.splitlines() if "MAPS READY" in ln)
assert "ON THIS CARD" in row, row
assert "MAPS " in g and "FREE " in g and "[#" in g, g
print("PASS sideways the card list stands beside the maps panel")

# A longer list pages with PREV and NEXT taps.
g = grid("many-land", "-l", **many)
assert "< PREV" in g and "1-4 of 17" in g and "NEXT >" in g, g
g = grid("many-next-land", "-l", "-x", at(g, "NEXT >"), **many)
assert "5-8 of 17" in g and "Place 02" in g, g
g = grid("many", **many)
assert "of 17" in g, g
first = next(ln for ln in g.splitlines() if "of 17" in ln)
g = grid("many-next", "-x", at(g, "NEXT >"), **many)
assert "8-14 of 17" in g and first not in g, g
print("PASS ON THIS CARD pages by touch")

# A file older than the server's is said in the panel too upright.
for name, args in (("old-port", ()),):
    g = grid(name, *args)
    assert "older than the server" in g, (name, g)
    assert "all match the server" not in g and "Every region matches" not in g, (name, g)
print("PASS an older file is not called up to date")

# The square has its own list: how much of each region is here, and which file is an older one.
g = grid("square", "--corep4x")
for word in ("GB free", "5 regions", "Vermont", "3 of 7", "all of it", ", on the card", ", an older one"):
    assert word in g, (word, g)
g = grid("square-keys", "--corep4x", "-x", "`k")
for word in ("OPEN", "SEARCH", "GET MAPS", "OPTIONS"):
    assert "sheet: " + word in g, (word, g)
print("PASS the square holds the list, the card's room")

# A question names the region and how much of it is there; the keys say what each does.
g = grid("confirm-land", "-l", "-x", "+b", LSSIM_TILES="download35")
assert "KEEP GOING" in g and "6.3 MB here" in g and "M states" not in g, g
g = grid("transfer-land", "-l", LSSIM_TILES="download35")
assert "6.30 / 18.00 MB" in g and "BACK to cancel" not in g, g
g = grid("info-land", "-l", LSSIM_TILES="info")
assert "SHA256 verified" in g, g
print("PASS the transfer, its question and the region page")

# BACK on a place's delete question returns to INSTALLED.
g = grid("delete-land", "-l", "-x", "+s,@f2,@f2", **many)
assert "TILES / INSTALLED" in g and "KEEP IT" in g and "Delete this downloaded place?" in g, g
g = grid("delete-esc-land", "-l", "-x", "+s,@f2,@f2,@esc", **many)
assert "TILES / INSTALLED" in g and "Place 00" in g and "Delete this" not in g, g
print("PASS the delete question keeps the place")
