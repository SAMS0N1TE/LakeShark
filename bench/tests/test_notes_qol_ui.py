"""NOTES: quality-of-life checks on the handheld face (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/notes-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    # lssim copies fixtures/notes from its working directory: run in bench/.
    return subprocess.check_output([exe, "notes", "-d", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True, cwd=bench)


def key_row(g):
    return [ln for ln in g.splitlines() if "F10 help" in ln][0]


# The landscape key row names the keys of the view on screen: the list's
# N / F are letters in the editor, and F1 goes HOME from the list.
row = key_row(grid("list-land", "-l"))
assert "N new" in row and "F1 insert" not in row, row
row = key_row(grid("read-land", "-l", "-K", "enter"))
assert "E edit" in row and "T trash" in row and "N new" not in row, row
row = key_row(grid("edit-land", "-l", "-K", "enter", "-k", "e"))
assert "F1 insert" in row and "ESC done" in row and "N new" not in row, row
print("PASS each NOTES view names its own keys")

# Landscape reader: the map picture only draws whole, so its slot says so
# under > MAP; scrolled until it fits, the picture replaces the line.
SLOT = "[ map picture: scroll to show it whole ]"
g = grid("read-land", "-l", "-K", "enter")
assert SLOT in g, g
g = grid("read-land-down", "-l", "-K", "enter,down,down,down,down,down,down")
assert SLOT not in g and "To do" in g, g
assert SLOT not in grid("read", "-K", "enter")
print("PASS the reader says where the map picture is")

# The editor's size count says what it counts.
for land in ([], ["-l"]):
    g = grid("edit" + ("-land" if land else ""), *land, "-K", "enter", "-k", "e")
    assert "/16383 bytes" in g, g
print("PASS the editor's size count says bytes")

# The old ID and the new page key should select the same kept observations.
for land in ([], ["-l"]):
    env = dict(base, LSSIM_JOURNAL="3")
    for app, keys in (("notes", ["-k", "j"]), ("journal", [])):
        g = subprocess.check_output([exe, app, "-d", *land, *keys,
                                     "-o", str(out / "kept.bmp")],
                                    env=env, text=True, cwd=bench)
        assert "Ridge trail" in g and "CSV STOPPED" in g, g
print("PASS NOTES and the journal alias both open KEPT")
