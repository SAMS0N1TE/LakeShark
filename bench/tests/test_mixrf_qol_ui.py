"""MIX-RF: quality-of-life checks on the handheld face (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/mixrf-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "mixrf", "-d", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


def right_pane(g):
    """The landscape chart pane: everything right of the second box edge."""
    rows = []
    for ln in g.splitlines():
        cut = ln.find("|", ln.find("|") + 1)
        rows.append(ln[cut:] if cut > 0 else "")
    return "\n".join(rows)


# Landscape's chart pane says how to start each radio when it is off, and
# draws the CC1101 trace on a dBm grid, as portrait does under the deck.
g = right_pane(grid("land", "-l"))
assert "MONITOR is off: M starts the CC1101" in g and "-120" in g and "dBm" in g, g
g = right_pane(grid("land-24", "-l", "-k", "v"))
assert "2.4 SCAN is off: S starts the nRF24" in g and "BLE advert" in g, g
g = right_pane(grid("land-mon", "-l", "-k", "m", "-f", "30", "-A", "100"))
assert "-70" in g and "*" in g and "MONITOR is off" not in g, g
print("PASS landscape MIX-RF charts carry their scale and off line")

# The NFC view, off, names the key that starts it, in both orientations.
for land in ([], ["-l"]):
    g = grid("nfc" + ("-land" if land else ""), *land, "-k", "vv")
    assert "[ NFC OFF: N starts SCAN or FIELD ]" in g and "DETECTOR OFF" not in g, g
print("PASS the NFC view says how to start it")

# Landscape CARDS: PREV / NEXT / BACK are keys at the foot, as in portrait,
# not a one-row [BACK] tag; a tap on BACK returns to the radios.
g = grid("cards-land", "-l", "-k", "c")
assert "[BACK]" not in g and "BACK" in g and "PREV" in g and "NEXT" in g, g
row = next(ln for ln in g.splitlines() if "BACK" in ln and "PREV" in ln)
col = row.index("BACK") - 4      # the grid text has a 4-column row label
r = int(row.split()[0])
g = grid("cards-back-land", "-l", "-k", "c", "-x", f"{col}:{r}")
assert "KEYBOARD RADIOS" in g and "CARD WORKBENCH" not in g, g
print("PASS landscape CARDS has a BACK key")
