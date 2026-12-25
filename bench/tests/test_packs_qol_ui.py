"""PACKS: quality-of-life checks (lssim). No Wi-Fi is a key to LINK that
fits both orientations; the other states are not keys. Runs lssim in a
scratch directory holding a small catalog (lssim reads
build/lssim_sdcard/lakeshark/packs from its working directory)."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/packs-qol"))
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
base["LSSIM_HERE"] = "28.54,-81.38"     # the packs below lie round Florida

work = Path(tempfile.mkdtemp(prefix="packs-qol-"))
cat = work / "build" / "lssim_sdcard" / "lakeshark" / "packs"
cat.mkdir(parents=True)
Z = "0" * 64
lines = ["board=LS-data"]
for rid, kinds, box, n, inst in (("lm-ar", "FM,AIR", "-73.6,-55.1,-53.6,-21.8", 88000, False),
                                  ("lm-us-fl", "P25,FM,AIR", "-87.6,24.5,-80,31", 187000, True),
                                  ("lm-us-ga", "P25,FM", "-85.6,30.4,-80.8,35", 121000, False)):
    lines.append(f"pack {rid} {kinds} {box} {n} {Z} packs/{rid}.txt 20261101")
    if inst:
        (cat / (rid + ".txt")).write_bytes(b"x" * n)
(cat / "catalog.txt").write_text("\n".join(lines) + "\n")


def grid(name, *args, **env):
    return subprocess.check_output([exe, "packs", "-d", "-f", "8", *args, "-o", str(out / (name + ".bmp"))],
                                   env={**base, **env}, text=True, cwd=work)


def row_of(g, text):
    for line in g.splitlines()[2:]:
        if line[:4].strip().isdigit() and text in line:
            return int(line[:4]), line[4:]
    raise AssertionError(text + "\n" + g)


KEY = " NO WI-FI: JOIN ONE IN LINK  w "
NOW = {"LSSIM_PACKS_STATE": "nowifi"}
for name, args in (("nowifi", ()), ("nowifi-land", ("-l",))):
    g = grid(name, *args, **NOW)
    y, line = row_of(g, KEY.strip())
    assert KEY.rstrip() in line, line
    assert "Settings" not in g, g
print("PASS no Wi-Fi is a whole key in both orientations")

g = grid("nowifi", **NOW)
y, _ = row_of(g, KEY.strip())
for name, script in (("w", "+w,~3"), ("tap-key", f"10:{y},~3"), ("tap-above", f"10:{y - 1},~3")):
    g = grid("nowifi-" + name, "-x", script, **NOW)
    assert "LAKESHARK LINK" in " ".join(g.split()), (name, g)
print("PASS w and a tap on the status rows open LINK")

g = grid("ready")
y, line = row_of(g, "ON CARD")
g = grid("ready-tap", "-x", f"10:{y + 1},~3")
assert "LAKESHARK PACKS" in " ".join(g.split()) and "JOIN ONE IN LINK" not in g, g
g = grid("failed", LSSIM_PACKS_STATE="failed")
assert "A download failed; it tries again in 10 min" in g, g
print("PASS other states are not a key")

for p in sorted(work.rglob("*"), reverse=True):
    p.unlink() if p.is_file() else p.rmdir()
work.rmdir()
