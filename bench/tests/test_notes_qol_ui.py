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


def keys(name, *args):
    """The keys F10 lists over the page, with a keyboard fitted."""
    g = subprocess.check_output([exe, "notes", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                env=dict(base, LSSIM_KEYPAD="1"), text=True, cwd=bench)
    return " ".join(" ".join(ln[4:].strip(" |") for ln in g.splitlines() if ln[:3].strip().isdigit()).split())


# F10 names the keys of the view on screen: the list's N / F are letters in
# the editor, and F1 goes HOME from the list. The page itself names none.
assert "F10 help" not in grid("list-land", "-l")
row = keys("list-keys", "-l", "-x", "@f10")
assert "N new" in row and "F1 insert" not in row, row
row = keys("read-keys", "-l", "-K", "enter", "-x", "@f10")
assert "E edit" in row and "T trash" in row and "N new" not in row, row
row = keys("edit-keys", "-l", "-K", "enter", "-k", "e", "-x", "@f10")
assert "F1 insert" in row and "ESC" in row and "done" in row and "N new" not in row, row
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

# PLACES on a card without a map: the notes by themselves, numbered as written,
# with rings and a scale; the next one is a key away, and + goes nearer. The
# chart waits half a second for a piece of map.
for land in ([], ["-l"]):
    g = grid("places" + ("-land" if land else ""), *land, "-A", "50", "-x", "~4,+p,~40")
    assert "North ridge tower survey" in g and "Mesh repeater" in g and "|--" in g and "YOU" not in g, g
    near = grid("places-near", *land, "-A", "50", "-x", "~4,+p,~40,++,~4,++,~4")
    assert "North ridge tower survey" in near and near != g, near
    assert "Sep 23, 9:02a" in grid("places-next", *land, "-A", "50", "-x", "~4,+p,~40,+n,~4"), g
print("PASS PLACES without a map draws the notes by themselves")

# The old ID and the new page key should select the same kept observations.
for land in ([], ["-l"]):
    env = dict(base, LSSIM_JOURNAL="3")
    for app, keys in (("notes", ["-k", "j"]), ("journal", [])):
        g = subprocess.check_output([exe, app, "-d", *land, *keys,
                                     "-o", str(out / "kept.bmp")],
                                    env=env, text=True, cwd=bench)
        for word in ("SEP 2026", "PLACES", "BY HOUR", "SAT 12 SEP", "Ridge trail", "Entry 01", "RECORD"):
            assert word in g, (word, g)
print("PASS NOTES and the journal alias both open KEPT")

# A walk of six places: the plot, the days and what each entry carried.
env = dict(base, LSSIM_WALK="1")
for shape in ([], ["-l"], ["--corep4x"]):
    # the square opens on its list; a finger sideways turns to the month
    month = ["-x", "~1,S30:8>10:8,~1"] if "--corep4x" in shape else []
    g = subprocess.check_output([exe, "journal", "-d", *shape, *month, "-o", str(out / "walk.bmp")], env=env, text=True, cwd=bench)
    assert "PLACES" in g and "dBm" in g, g
    if month:
        g = subprocess.check_output([exe, "journal", "-d", *shape, "-o", str(out / "walk.bmp")], env=env, text=True, cwd=bench)
        assert "RIGHT NOW" in g and "KEEP THIS" in g, g
    opened = subprocess.check_output([exe, "journal", "-d", *shape, "-K", "enter", "-o", str(out / "walk-open.bmp")],
                                     env=env, text=True, cwd=bench)
    assert opened != g, opened
print("PASS a walk's entries draw and open in every shape")

# The month starts on Sunday where the board counts in miles, else on Monday:
# September 1, 2026 is a Tuesday.
for unit, heads, blanks in (("ft", "S  M  T  W  T  F  S", 2), ("m", "M  T  W  T  F  S  S", 1)):
    g = subprocess.check_output([exe, "journal", "-d", "-o", str(out / "week.bmp")],
                                env=dict(env, LSSIM_UNITS=unit), text=True, cwd=bench).splitlines()
    head = next(i for i, line in enumerate(g) if heads in line)
    x = g[head].index(heads)
    assert g[head + 1][x + 3 * blanks - 1:x + 3 * blanks + 1].strip() == "1", (unit, g[head + 1])
print("PASS the month starts where the units say")

# A board without a magnetometer, GPS or LoRa radio: no row reads zero for a
# part that is not there, and a note says nothing of it either.
bare = dict(base, LSSIM_BARE="1", LSSIM_WIFI="Harbor House", LSSIM_BATT="62")
for land in ([], ["-l"]):
    g = subprocess.check_output([exe, "journal", "-d", *land, "-o", str(out / "bare.bmp")], env=bare, text=True, cwd=bench)
    for word in (" uT", "FIELD", "nothing heard", "NO FIX", "no fix"):
        assert word not in g, (word, g)
print("PASS a missing sensor has no row")
