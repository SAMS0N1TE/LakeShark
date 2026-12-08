"""TERMINAL: quality-of-life checks (lssim)."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/terminal-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "terminal", "-d", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


def row_of(g, text):
    return next(i for i, ln in enumerate(g.splitlines()) if text in ln)


# No command runner: the footer names the way out and reads whole.
for land in ([], ["-l"]):
    g = grid("nomem" + ("-land" if land else ""), *land, LSSIM_TERM_NOMEM="1")
    assert "low memory: stop a radio in RADIOS" in g, g
print("PASS the low-memory footer points at RADIOS")

# Landscape keeps the QUICK keys with the sample session in the scrollback.
g = grid("land", "-l")
assert "QUICK" in g and "> version" in g and "> help" in g, g
g = grid("land-empty", "-l", LSSIM_TERM_EMPTY="1")
assert "QUICK" in g and "lakeshark> _" in g, g        # room for the art too
print("PASS landscape keeps the QUICK keys")

# After a command, "again" offers it; a tap puts it in the keyboard.
g = grid("fresh", LSSIM_TERM_EMPTY="1")
assert "> again" not in g, g
lines = grid("heap-at", LSSIM_TERM_EMPTY="1").splitlines()
r = row_of("\n".join(lines), "> heap")
c = lines[r].find("> heap") - 4                       # grid rows carry a 4-cell gutter
g = grid("again", "-x", f"{c + 2}:{r - 2}", LSSIM_TERM_EMPTY="1")
assert "> again" in g, g
r2 = row_of(g, "> again")
c2 = g.splitlines()[r2].find("> again") - 4
g = grid("again-tap", "-x", f"{c + 2}:{r - 2},{c2 + 2}:{r2 - 2}", LSSIM_TERM_EMPTY="1")
assert "COMMAND" in g and "| heap" in g, g
print("PASS again puts the last command back in the keyboard")
