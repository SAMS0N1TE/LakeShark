"""MESH: the landscape HEARD rail keeps node names whole."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/mesh-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "mesh", "-d", "-f", "6", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


# Landscape CHAT: the rail beside the feed names NORTHFIELD and TILTON ROOM
# whole, on a rail row (the feed also names them, so look right of it).
g = grid("chat-land", "-l")
rail = [ln[ln.rfind("||"):] for ln in g.splitlines() if ln.count("||") and "HEARD" not in ln]
text = "\n".join(rail)
for name in ("NORTHFIELD", "TILTON ROOM", "WEIR TEMP"):
    assert name in text, g
print("PASS the landscape HEARD rail shows whole names")

# The chat feed's spare last row says what the gutter marks mean, whole,
# in both orientations.
LEGEND = "< in  > sent  * relayed  + acked  ! failed  @ DM"
for land in ([], ["-l"]):
    g = grid("legend" + ("-land" if land else ""), *land)
    assert LEGEND in g, g
print("PASS the chat feed explains its marks")

# Landscape NODES: the count at the end of a row says it is adverts, as the
# node's own page does, not a bare 'x61'.
g = grid("nodes-land", "-l", "-K", "right")
row = next(ln for ln in g.splitlines() if "NORTHFIELD" in ln)
assert "61 adverts" in row and " x61" not in row, row
print("PASS landscape node rows say adverts")
