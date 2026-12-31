"""LOCKER: quality-of-life checks (lssim). The host build reads its card from
./locker_card (LOCKER_CARD in bench/CMakeLists.txt)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/locker-qol"))
shutil.rmtree(out / "locker_card", ignore_errors=True)
(out / "locker_card/many").mkdir(parents=True)
for i in range(45):
    (out / "locker_card/many" / ("f%02d.txt" % i)).write_text("x")
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, script):
    return subprocess.check_output([exe, "locker", "-d", "-f", "6", "-x", script + ",~2",
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True, cwd=out)


# X asks before it deletes, in the list DELETE opens, resting on CANCEL.
g = grid("x", "+x")
assert "DELETE FROM THE LOCKER?" in g and "DELETE again" not in g, g
assert "deleted" not in grid("x-cancel", "+x,@enter")
assert "deleted" in grid("x-yes", "+x,@down,@enter")
print("PASS X asks first and names a control that is on the screen")

# UNLINK COMPUTERS ends every session, so it asks too.
UNLINK = "+m,@enter,@down,@down,@down,@down,@enter"
assert "UNLINK COMPUTERS?" in grid("unlink", UNLINK)
assert "sessions ended" not in grid("unlink-cancel", UNLINK + ",@enter")
assert "sessions ended" in grid("unlink-yes", UNLINK + ",@down,@enter")
print("PASS UNLINK COMPUTERS asks first")

# A folder with more files than the list holds says how many it left out.
g = grid("many-open", "+u,@enter")
assert "UPLOAD FROM /many" in g and "f00.txt" in g and "Nothing in this folder" not in g, g
g = grid("many", "+u,@enter,+more")
assert "/more" in g and "+6 more" in g and "not listed" in g, g
(out / "locker_card/empty").mkdir()
g = grid("empty", "+u,+empty,@enter")
assert "Nothing in this folder" in g and ".. UP" in g, g
print("PASS the upload list counts what it could not show")

# The legacy ID opens RECEIVE. SEND and RECEIVE show the correct file direction.
g = grid("receive", "~2")
assert "lake_map_z14.pmtiles" in g and "rec_2026-11-18_1402.wav" not in g, g
g = grid("send", "+i")
assert "rec_2026-11-18_1402.wav" in g and "lake_map_z14.pmtiles" not in g, g
g = grid("browse", "+b")
assert "ENTRIES" in g and "ACTIONS" in g, g
print("PASS legacy locker opens FILES / RECEIVE and both directions are reachable")

# The list has the top of the page in both tall shapes; SEND and RECEIVE are
# with the other keys under it, by touch and by letter.
for shape in ([], ["-l"]):
    g = subprocess.check_output([exe, "files", "-d", "-f", "4", *shape, "-o", str(out / "list.bmp")], env=base, text=True, cwd=str(out)).splitlines()
    top = next(i for i, ln in enumerate(g) if "ENTRIES" in ln)
    keys = next(i for i, ln in enumerate(g) if "RECEIVE" in ln)
    assert top < keys and top < 14, "\n".join(g)
    if shape:
        assert g[top].startswith("  1 "), "\n".join(g)
    y, x = int(g[keys][:4]), g[keys].index("RECEIVE") - 2
    got = subprocess.check_output([exe, "files", "-d", "-f", "4", *shape, "-x", "%d:%d,~3" % (x, y), "-o", str(out / "tap.bmp")], env=base, text=True, cwd=str(out))
    assert "lake_map_z14.pmtiles" in got, got
print("PASS FILES: the list first, every key under it")
