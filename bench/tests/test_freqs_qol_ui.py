"""FREQS: quality-of-life checks (lssim). Rows without a fix, the SORT list."""
import os
from pathlib import Path
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/freqs-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def grid(name, *args, **env):
    return subprocess.check_output([exe, "freqs", "-d", "-f", "20", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=bench)


def rows(g):
    """The list panel's rows: from its title to the key bar."""
    lines = g.splitlines()
    top = next(i for i, l in enumerate(lines) if "-AS LISTED" in l)
    col = lines[top].index("-AS LISTED") - 1          # landscape: the header panel sits to its left
    return "\n".join(l[col:] for l in lines[top + 1:top + 30])


# No fix: the header says so once; the rows do not repeat it.
for land in ([], ["-l"]):
    g = grid("nofix" + ("-land" if land else ""), "-e", *land)
    assert "no fix" in g, g
    assert "no fix" not in rows(g), rows(g)
print("PASS rows without a fix carry no distance")

# With a fix the rows keep their distance.
g = grid("fix")
assert " km " in rows(g), rows(g)
print("PASS rows with a fix keep their distance")

# OPTIONS > SORT lists the four orders, and picking one sorts in one trip.
g = grid("sort", "-x", "+o,~2,@enter,~3")
for name in ("AS LISTED", "FREQUENCY", "NAME", "NEAREST"):
    assert name in g, (name, g)
assert "needs a GPS fix" in g, g
g = grid("sort-name", "-x", "+o,~2,@enter,~3,@down,@down,@enter,~3")
assert "-NAME  " in g, g
print("PASS SORT lists the orders and picks one")
