"""SET: quality-of-life checks (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/set-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "set", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env=base, text=True, cwd=bench)


def has(g, *words):
    """Each phrase on one row of the grid, spaces inside it squeezed."""
    rows = [" ".join(r.split()) for r in g.splitlines()]
    for w in words:
        assert any(w in r for r in rows), (w, g)


# A narrow card names the setting a bare value belongs to.
has(grid("root"), "Voice off", "Boot sound chirp", "LoRa radio onboard", "Theme Terminal Bay")
has(grid("root-land", "-l"), "Voice off", "Dim after 60 s",
    "theme, dim, lock")
print("PASS the cards name their values; DISPLAY's line is whole")

# Panel lines wrap rather than being cut at the panel's edge.
for land, disp, power, radio in (([], "10:30", "10:45", "38:45"), (["-l"], "60:6", "60:14", "95:14")):
    has(grid("display", *land, "-x", disp), "default")
    g = grid("power", *land, "-x", power)
    has(g, "rate", "from the gauge")
    has(grid("watch", *land, "-x", power + ",@left"), "job", "dark keeps EVERYTHING")
    has(grid("radio", *land, "-x", radio), "Front ends and the radios:", "RADIOS > OPTIONS")
print("PASS DISPLAY, POWER and RADIO panels read whole")

# The large font's list: lines stop before the arrow, words values are whole.
g = grid("big", "-F", "2")
assert "di>" not in g and "theme, d >" in g, g
has(grid("big-display", "-F", "2", "-x", "10:14"), "Theme Terminal Bay")
has(grid("big-power", "-F", "2", "-x", "10:16"), "Keyboard dim with screen")
print("PASS the large-font list keeps its words whole")
