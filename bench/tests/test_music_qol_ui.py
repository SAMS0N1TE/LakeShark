"""MUSIC: quality-of-life checks on the handheld face (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
out = Path(os.environ.get('LSSIM_TEST_OUT', Path(__file__).resolve().parents[1] / "build-blocks/music-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args):
    return subprocess.check_output([exe, "music", "-d", *args,
                                    "-o", str(out / (name + ".bmp"))], env=base, text=True)


def meter_rows(g):
    """Rows of the LEVEL meters: between the view selector and PEAK HOLD."""
    lines = g.splitlines()
    a = next(i for i, ln in enumerate(lines) if "VISUAL: LEVEL" in ln)
    b = next(i for i, ln in enumerate(lines) if "PEAK HOLD" in ln)
    return lines[a + 2:b]


# Idle, the LEVEL meters are dotted rails on black: no block glyphs (the
# grid prints those as '?') where nothing is lit.
rows = meter_rows(grid("idle"))
body = "\n".join(r[4:] for r in rows)
assert "?" not in body and "...." in body, body
# Playing, the lit part is still drawn in blocks, the rest stays dotted.
rows = meter_rows(grid("play", "-k", " ", "-f", "40", "-A", "50"))
lrow = next(r for r in rows if " L " in r and "OVER" in r)
assert "?" in lrow and "...." in lrow, lrow
print("PASS idle meter segments are dots, not grey blocks")


def band_rows(g):
    lines = g.splitlines()
    a = next(i for i, ln in enumerate(lines) if "VISUAL: BANDS" in ln)
    b = next(i for i, ln in enumerate(lines) if " 160 " in ln and i > a)
    return "\n".join(ln[4:] for ln in lines[a + 2:b])


# BANDS idle: a dotted scale on black, no grey block grid; playing, bars.
body = band_rows(grid("bands", "-k", "2"))
assert "?" not in body and ".. .." in body, body
body = band_rows(grid("bands-play", "-k", " 2", "-f", "40", "-A", "50"))
assert "??" in body, body
print("PASS idle BANDS has no grey block grid")

# Portrait TRACKS: the page keys and TONE / SOURCE / RESCAN are five rows
# tall (label with a row above and below), not three.
lines = grid("tracks", "-k", "l").splitlines()
for word in ("NEXT PAGE", "RESCAN"):
    i = next(n for n, ln in enumerate(lines) if word in ln)
    edge = lines[i].rfind("|", 0, lines[i].index(word))
    got = "".join(lines[k][edge] for k in range(i - 2, i + 3))
    assert got == "+|||+", "\n".join(lines[i - 3:i + 4])
print("PASS portrait TRACKS keys are five rows tall")
