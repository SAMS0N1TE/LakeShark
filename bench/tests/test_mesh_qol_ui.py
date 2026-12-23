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

# A sent message says what became of it at the end of its own row.
for land in ([], ["-l"]):
    g = grid("marks" + ("-land" if land else ""), *land)
    for text, word in (("copy, hearing you", "relayed"), ("bringing the handheld", "delivered"), ("heading that way", "sent")):
        assert word in next(ln for ln in g.splitlines() if text in ln), g
print("PASS sent messages say what became of them")

# Upright CHAT: everyone heard stands on the signal ruler.
g = grid("around")
at = g.index("WHO IS AROUND")
assert all(n in g[at:g.index("PUBLIC CHANNEL")] for n in ("NORTHFIELD", "TILTON ROOM", "KB1QWE", "-100")), g
print("PASS the people around stand on a signal ruler")

# Landscape NODES: the count at the end of a row says it is adverts, as the
# node's own page does, not a bare 'x61'.
g = grid("nodes-land", "-l", "-K", "right")
row = next(ln for ln in g.splitlines() if "NORTHFIELD" in ln)
assert "61 adverts" in row and " x61" not in row, row
print("PASS landscape node rows say adverts")

# The top bar: an armed MeshCore and unread lines share the wordmark's
# cells, so the red warning never hides the count.
def top(*env):
    e = dict(base, **{k: "1" for k in env})
    g = subprocess.check_output([exe, "home", "-d", "-f", "6", "-o", str(out / "top.bmp")],
                                env=e, text=True)
    return next(ln for ln in g.splitlines() if ln.lstrip().startswith("0 "))
assert "MESH ARM" in top("LSSIM_MESH_TX") and "MSG" not in top("LSSIM_MESH_TX")
row = top("LSSIM_MESH_TX", "LSSIM_INBOX")
assert "ARM 3 MSG" in row, row
assert "3 MSG" in top("LSSIM_INBOX") and "ARM" not in top("LSSIM_INBOX")
print("PASS the unread count shows beside MESH ARM")
