"""MIX-RF: what its four pages say, upright and on its side (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/mixrf-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
WAYS = ([], ["-l"])


def grid(*args, radio=None):
    env = dict(base, LSSIM_MIXRF=radio) if radio else base
    return subprocess.check_output([exe, "mixrf", "-d", *args, "-o", str(out / "grid.bmp")], env=env, text=True)


def has(g, *words):
    for w in words:
        assert w in g, f"no {w!r} in\n{g}"


def hasnt(g, *words):
    for w in words:
        assert w not in g, f"{w!r} in\n{g}"


# The deck shows all three radios at once, each on a scale with its loudest place.
for way in WAYS:
    has(grid(*way, "-k", "1"), "CC1101", "NRF24", "ST25R", "431.9", "435.9", "-52 dBm", "2400", "2483", "busiest", "NFC 13.56 MHZ")
print("PASS the deck shows three radios on their scales")

# 1 to 4 open the pages, and each page carries its own keys.
PAGES = {"1": ("BAND", "MARK"), "2": ("CC1101", "HOLD"), "3": ("PACKETS", "CHANNEL"), "4": ("ST25R3916", "WRITE")}
for way in WAYS:
    for key, words in PAGES.items():
        has(grid(*way, "-k", key), *words, "RECEIVE", "OPTIONS")
print("PASS 1 to 4 open the pages")

# A catch is told in numbers; the band's scale is under its picture.
for way in WAYS:
    has(grid(*way, "-k", "2"), "LAST CATCH", "433.920 OOK", "edges", "shortest", "bit/s", "431.9", "435.9")
print("PASS a catch is told in numbers")

# The NFC page says what the loop has met, never that it watches when it does not.
for way in WAYS:
    g = grid(*way, "-k", "4", radio="card")
    has(g, "NFC CARD", "Card here")
    g = grid(*way, "-k", "4", radio="reader")
    has(g, "READER NEARBY", "Reader field here")
    g = grid(*way, "-k", "4")
    has(g, "looks for a card", "cards met", "looks for a reader", "readers met")
    hasnt(g, "Lay a card", "READER NEARBY", "NFC CARD")
print("PASS the NFC page says what the loop has met")
