"""Replays raw paths through the lssim router while frames are stopped."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

SIM = Path(sys.argv[1]).resolve()
RESULT = re.compile(r"back replay \d+x\d+ (.+?) -> (.+?) handled=(\d) dispatch_us=(\d+)")


def run(app, shape, block, keys="", script="", second=False):
    with tempfile.TemporaryDirectory() as folder:
        start = 24 if block == 100 else 30
        points = []
        for _ in range(2 if second else 1):
            points += [(10000, start, 230, 1), (10000, start + 12, 234, 1),
                       (10000, start + 36, 245, 1), (10000, start + 36, 245, 0),
                       (block * 1000, start + 36, 245, 0)]
        path = Path(folder, "finger.csv")
        path.write_text("".join("%d %d %d %d\n" % p for p in points))
        env = dict(os.environ, LSSIM_FINGERS=str(path),
                   LSSIM_BACK_BLOCK_MS=str(block), LSSIM_RECEIVER="1")
        if app == "lap":
            env.update(LAPSIM="towerlight", LAPSIM_HW="wifi,ble,sd",
                       LAPSIM_CONSENT="grant", LAPSIM_SCRIPT=script)
        args = [str(SIM), app, *shape, "-f", "12", "-A", "45", "-o", str(Path(folder, "out.bmp"))]
        if keys:
            args += ["-k", keys]
        r = subprocess.run(args, cwd=folder, env=env, timeout=60,
                           text=True, encoding="utf-8", errors="replace", capture_output=True)
        assert r.returncode == 0, r.stdout[-1500:] + r.stderr[-1500:]
        hits = RESULT.findall(r.stdout)
        assert len(hits) == (2 if second else 1), (app, script, shape, hits, r.stdout[-1200:])
        assert all(int(hit[2]) == 1 and int(hit[3]) >= block * 1000 - 30000 for hit in hits), hits
        assert hits[-1][1] == "HOME", hits
        if second:
            assert hits[0][0] == hits[0][1] != "HOME", hits
        print(app, " ".join(shape), block, script or keys, hits)


def cell_recorded():
    # active19.py and the private console trace use the same eight samples.
    def stroke(x, dx, dy):
        moves = [(11000, x + dx * i // 8, 230 + dy * i // 8, 1) for i in range(9)]
        return moves + [(11000, x + dx, 230 + dy, 0), (300000, x + dx, 230 + dy, 0)]

    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder, "finger.path")
        env = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "CELL_"))}
        env.update(LSSIM_FINGERS=str(path), LSSIM_BACK_BLOCK_MS="300",
                   LSSIM_BACK_REPEAT="1", CELL_STATE="run")
        args = [str(SIM), "cell", "-k", "s", "-f", "8", "-A", "45", "-o", str(Path(folder, "out.bmp"))]
        cases = [([(30, 71, 12)] * 100, 100), ([(32 + i % 10, 71, 12) for i in range(50)] +
                                                [(30, 8, 72)] * 50, 0)]
        for strokes, expected in cases:
            path.write_text("".join("%d %d %d %d\n" % p for x, dx, dy in strokes for p in stroke(x, dx, dy)))
            result = subprocess.run(args, cwd=folder, env=env, capture_output=True, text=True,
                                    encoding="utf-8", errors="replace", timeout=100, check=True)
            hits = RESULT.findall(result.stdout)
            assert len(hits) == expected, (len(hits), expected)
            assert all(before == "CELL WATCH" and after == "HOME" and handled == "1"
                       for before, after, handled, _ in hits), hits[:3]
    print("CELL WATCH 100/100 Back swipes with frames blocked, 0/100 pan backs")


if __name__ == "__main__":
    if sys.argv[2:] == ["--cell-recorded"]:
        cell_recorded()
        sys.exit(0)
    for block, shape in [(100, ["--corep4x"]), (300, ["--tft"]), (1000, ["--tft", "-l"])]:
        for app, keys in [("map", ""), ("fm", "3"), ("files", "")]:
            run(app, shape, block, keys=keys)
        for tab in "wpta":
            run("lap", shape, block, script=f"2:key={tab}")
        run("lap", shape, block, script="2:key=p;4:key=o", second=True)
