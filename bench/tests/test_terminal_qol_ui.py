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


def at(g, text):
    """COL:ROW inside `text` where the page shows it."""
    ln = next(ln for ln in g.splitlines() if text in ln and ln[:3].strip().isdigit())
    return "%d:%d" % (ln.index(text) - 4 + 2, int(ln[:3]))


# No command runner: the footer names the way out and reads whole.
for land in ([], ["-l"]):
    g = grid("nomem" + ("-land" if land else ""), *land, LSSIM_TERM_NOMEM="1")
    assert "low memory: stop a radio in RADIOS" in g, g
print("PASS the low-memory footer points at RADIOS")

# Sideways the QUICK commands have a column of their own beside the output.
for env in ({}, {"LSSIM_TERM_EMPTY": "1"}):
    g = grid("land", "-l", **env)
    for word in ("QUICK", "version", "help", "RAM ", "PSRAM ", "RUN"):
        assert word in g, (word, g)
print("PASS sideways keeps the QUICK keys and the memory lines")

# What is typed narrows the commands; COMMANDS shows them all.
g = grid("commands", "-x", at(grid("plain"), "COMMANDS") + ",~2")
assert "| version" in g and "| heap" in g, g
print("PASS COMMANDS lists the console's own names")

# After a command, "again" offers it; a tap puts it in the keyboard.
E = {"LSSIM_TERM_EMPTY": "1"}
g = grid("fresh", **E)
assert "again" not in g, g
tap = at(g, "heap")
g = grid("again", "-x", tap, **E)
assert "again" in g, g
g = grid("again-tap", "-x", tap + "," + at(g, "again"), **E)
assert "COMMAND" in g and "| heap" in g, g
print("PASS again puts the last command back in the keyboard")

# The title and the tabs stay above the keyboard and keep working: HOME leaves,
# and another app opens without TERMINAL's keyboard on top of it.
key = at(grid("fresh2", **E), "heap")
again = at(grid("again2", "-x", key, **E), "again")
kb = grid("kb", "-x", f"{key},{again},~1", **E)
assert "CANCEL" in kb and "SPACE" in kb, kb
for tab in ("HOME", "RADIOS"):
    g = grid("leave-" + tab, "-x", f"{key},{again},~1," + at(kb, tab) + ",~2", **E)
    assert "CANCEL" not in g and "SPACE" not in g, (tab, g)
print("PASS HOME and the tabs leave an open keyboard")
