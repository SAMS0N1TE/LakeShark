"""Two levels are never under one fingertip. Every page with levels, on every
glass, upright and sideways, with a keyboard and without: what a touch can hit
of one level is 3.5 mm or more from what it can hit of the next, and levels one
over the other are 9 mm apart from middle to middle. Measured on the glass,
from the panel's own size (lssim, LSSIM_LEVELS=1)."""
import os
from pathlib import Path
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get("LSSIM_TEST_OUT", bench / "build-blocks/level-gap"))
out.mkdir(parents=True, exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith("LSSIM_")}
APART, PITCH = 3500, 9000                     # ls_level.h, in micrometres

GLASS = {
    "upright": ([], {}), "upright TFT": (["--tft"], {}),
    "sideways": (["-l"], {}), "sideways TFT": (["-l", "--tft"], {}),
    "sideways, keyboard": (["-l"], {"LSSIM_KEYPAD": "1"}), "upright, keyboard": ([], {"LSSIM_KEYPAD": "1"}),
    "square": (["--corep4x"], {}),
    "large font, upright": (["-F", "2"], {}), "large font, upright TFT": (["-F", "2", "--tft"], {}),
    "large font, sideways": (["-l", "-F", "2"], {}), "large font, sideways TFT": (["-l", "-F", "2", "--tft"], {}),
    "large font, sideways, keyboard": (["-l", "-F", "2"], {"LSSIM_KEYPAD": "1"}),
}
# page: how to get there, and the levels it has to show at least
PAGES = {
    "SETTINGS": (["set"], {}, 2), "SETTINGS FIND": (["set", "-k", "vol"], {}, 1),
    "RECEIVER": (["fm"], {}, 1), "RECEIVER AM": (["fm", "-k", "a"], {}, 1),
    "SCANNER": (["fm", "-k", "0"], {}, 1), "P25": (["p25"], {}, 1), "P25 SCANNER": (["p25", "-k", "0"], {}, 1),
    "DMR": (["p25", "-k", "6"], {"LSSIM_DMR": "1"}, 0), "CALLS": (["calls"], {}, 0), "MUSIC": (["music"], {}, 1),
    "drop-down": (["home", "-x", "`t,~2"], {}, 2),
}


def levels(args, env, name):
    r = subprocess.run([exe, *args, "-f", "4", "-A", "50", "-d", "-o", str(out / f"{name}.bmp")], cwd=bench, text=True,
                       encoding="utf-8", errors="replace", stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       env={**clean, **env, "LSSIM_LEVELS": "1"})
    assert r.returncode == 0, (args, r.stdout[-2000:])
    got = {}
    for line in r.stdout.splitlines():
        if line.startswith("LEVEL "):
            level, part, *box = line[6:].split(";")
            got.setdefault(level, {})[part] = tuple(map(int, box))
    return got


def middle(parts):
    return (min(y for _, y, _, _ in parts.values()) + max(y + h for _, y, _, h in parts.values())) / 2


def check(job):
    page, glass = job
    (args, env, least), (extra, more) = PAGES[page], GLASS[glass]
    got = levels(args[:1] + extra + args[1:], {**env, **more}, f"{page}-{glass}".replace(" ", "_").replace(",", ""))
    bad = []
    if glass == "square" and page not in ("SETTINGS FIND", "drop-down"):
        least = 0                             # the drop-down has them
    if page == "SETTINGS" and "sideways" in glass:
        least = 1                             # two names over one large slider where two do not fit
    if len(got) < least:
        bad.append(f"{page}, {glass}: only {sorted(got)}")
    names = sorted(got)
    for i, a in enumerate(names):
        for b in names[i + 1:]:
            mid = abs(middle(got[a]) - middle(got[b]))
            for pa, (ax, ay, aw, ah) in got[a].items():
                for pb, (bx, by, bw, bh) in got[b].items():
                    dx, dy = max(ax - bx - bw, bx - ax - aw), max(ay - by - bh, by - ay - ah)
                    if max(dx, dy) < APART - 60:
                        bad.append(f"{page}, {glass}: {a} {pa} and {b} {pb} are {max(dx, dy) / 1000:.1f} mm apart")
                    elif dx < APART and mid < PITCH - 60:
                        bad.append(f"{page}, {glass}: {a} {pa} and {b} {pb} are {mid / 1000:.1f} mm from middle to middle")
    return job, names, bad


# The largest font is the front pages' own; an app keeps the normal one.
jobs = [(p, g) for p in PAGES for g in GLASS
        if (g == "square" if p == "drop-down" else p.startswith("SETTINGS") or not g.startswith("large"))]
with ThreadPoolExecutor(3) as pool:
    done = list(pool.map(check, jobs))
bad = [line for _, _, lines in done for line in lines]
for (page, glass), names, lines in done:
    if "-v" in sys.argv or lines:
        print("FAIL" if lines else "ok  ", page, "/", glass, names)
print("\n".join(bad))
assert not bad, f"{len(bad)} too close"
pairs = sum(len(n) * (len(n) - 1) // 2 for _, n, _ in done)
assert pairs >= 20, ("too few levels were seen to say anything", pairs)
print(f"PASS {len(jobs)} pages, {pairs} pairs of levels a fingertip apart")
