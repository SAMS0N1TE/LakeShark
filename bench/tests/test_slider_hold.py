"""A finger that starts on one slider and slides off over the other moves only
the one it started on: SETTINGS in every shape, and the drop-down (lssim)."""
import os
from pathlib import Path
import re
import subprocess
import sys

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/slider-hold"))
out.mkdir(parents=True, exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}


def run(*args, **env):
    r = subprocess.run([exe, "set", "-d", "-A", "50", *args, "-o", str(out / "hold.bmp")], env={**clean, **env},
                       text=True, encoding="utf-8", errors="replace", cwd=bench, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert r.returncode == 0, r.stdout
    return [line[4:] for line in r.stdout.splitlines() if re.match(r" *\d+ ", line)]


def level(rows, name):
    """(percent, row, first column, last column) of the slider called `name`."""
    for y, line in enumerate(rows):
        m = re.search(name + r"\b[^%|]*?(\d+)%", line)
        if m:
            return int(m[1]), y, m.start(), m.end()
    raise AssertionError((name, "\n".join(rows)))


for shape, args, env in (("upright", [], {}), ("sideways", ["-l"], {}), ("sideways, keyboard", ["-l"], {"LSSIM_KEYPAD": "1"})):
    before = run(*args, **env)
    at = {n: level(before, n) for n in ("Volume", "Brightness")}
    for mine, other in (("Volume", "Brightness"), ("Brightness", "Volume")):
        _, y, x0, x1 = at[mine]
        _, oy, ox0, ox1 = at[other]
        w = x1 - x0
        # along the travel first, then off it: ends well inside the other one
        for frm, to in ((x0 + w // 4, ox0 + w * 9 // 10), (x0 + w * 9 // 10, ox0 + w // 4)):
            now = run(*args, "-x", f"~2,S{frm}:{y + 1}>{to}:{oy + 1},~2", **env)
            assert level(now, other)[0] == at[other][0], (shape, mine, "moved", other, level(now, other)[0])
            want = 100 * (to - x0) / w
            assert abs(level(now, mine)[0] - want) < 8, (shape, mine, level(now, mine)[0], want)
    print("PASS", shape, "SETTINGS: each slider keeps its own finger")

# The drop-down's two stand side by side, light on the left and volume on the
# right. Up by a third of the glass, and across to the other one.
was = run("--corep4x")
got = lambda rows: (int(re.search(r"light (\d+)%", "\n".join(rows))[1]), int(re.search(r"vol (\d+)%", "\n".join(rows))[1]))
light, vol = got(was)
LEFT, RIGHT = 60, 420
for name, x0, x1 in (("light", LEFT, RIGHT), ("volume", RIGHT, LEFT)):
    a, b = got(run("--corep4x", "-x", f"`t,`p{x0}:200>{x1}:240,`-,~2"))
    mine, other, m0, o0 = (a, b, light, vol) if name == "light" else (b, a, vol, light)
    assert other == o0, (name, "moved the other", o0, other)
    assert mine < m0 - 5, (name, "did not follow the finger", m0, mine)
print("PASS the drop-down: light and volume each keep their own finger")

# FIND has the same two, one over the other, on the square as well.
for shape, args in (("square", ["--corep4x"]), ("upright", [])):
    rows = run(*args, "-k", "vol")
    pct, y, x0, x1 = level(rows, "Volume")
    now = run(*args, "-k", "vol", "-x", f"S{x0 + 2}:{y + 1}>{x1 - 2}:{y + 1},~2")
    assert level(now, "Volume")[0] > 85, (shape, level(now, "Volume")[0], pct)
print("PASS FIND's volume follows a finger")
