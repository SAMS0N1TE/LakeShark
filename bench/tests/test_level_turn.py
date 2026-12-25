"""CARRIER LEVEL's TURN page without a compass (lssim): a made-up carrier heard
through a made-up beam while the board turns once round, by a gyro that has an
offset, drifts and is noisy. The strongest way must come out where the beam is,
and after a full turn the board must know that it is back at the start."""
import os
from pathlib import Path
import re
import subprocess
import sys
import numpy as np

exe = str(Path(sys.argv[1]).resolve())
bench = Path(__file__).resolve().parents[1]
out = Path(os.environ.get('LSSIM_TEST_OUT', bench / "build-blocks/level-turn")).resolve()
out.mkdir(parents=True, exist_ok=True)
base = {k: v for k, v in os.environ.items() if not k.startswith(("LSSIM_", "LAPSIM"))}
STILL, TURN, AFTER, N = 75, 375, 60, 10000        # frames of 40 ms; I/Q pairs in one
TO, WIDTH, BACK = 110, 62, 19


def turned(name, offset, drift, turns=1.0):
    rng = np.random.default_rng(7)
    iq = out / (name + ".s8")
    script, n, before = ["3:key=v"], np.arange(N), 0.0
    with iq.open("wb") as f:
        for k in range(STILL + TURN + AFTER):
            # a hand: starts and stops softly, never quite even
            u = min(max((k - STILL) / TURN, 0), 1)
            deg = 360 * turns * (u - np.sin(2 * np.pi * u) / (2 * np.pi) + 0.004 * np.sin(2 * np.pi * u * 9) * np.sin(np.pi * u))
            rate, before = (deg - before) / 0.04, deg
            shown = rate + offset + drift * k * 0.04 / 60 + rng.normal(0, 0.08)
            script.append("%d:gyro=0,0,%.3f" % (k + 1, -shown))
            x = (deg - TO + 540) % 360 - 180
            a = 60 * 10 ** (-min(3 * (2 * x / WIDTH) ** 2, BACK) / 20)
            z = a * np.exp(2j * np.pi * (n + k * N) * 300 / 250000) + rng.normal(0, 1.2, N) + 1j * rng.normal(0, 1.2, N)
            b = np.empty(2 * N, np.int8)
            b[0::2], b[1::2] = np.clip(np.round(z.real), -127, 127), np.clip(np.round(z.imag), -127, 127)
            f.write(b.tobytes())
    g = subprocess.check_output([exe, "lap", "-A", "40", "-f", str(STILL + TURN + AFTER - 5), "-d", "-o", str(out / (name + ".bmp"))],
                                env={**base, "LAPSIM": "level", "LAPSIM_SCRIPT": ";".join(script), "LAPSIM_CONSENT": "grant",
                                     "LAPSIM_RADIO": "sim", "LAPSIM_AIR": "s8,250000,915000000,0,0,%s" % iq},
                                text=True, cwd=out, stderr=subprocess.DEVNULL)
    iq.unlink()
    assert "counted from start" in g, g

    def way(word):
        m = re.search(word + r" +(?:(\d+) (right|left)|start)", g)
        assert m, (word, g)
        return 0 if not m[1] else int(m[1]) * (1 if m[2] == "right" else -1)
    assert re.search(r"WIDTH +\d+ deg", g), g
    top, now, width = way("STRONGEST"), way(" at"), int(re.search(r"WIDTH +(\d+) deg", g)[1])
    print("%s: strongest %d (is %d), back at %d (is %d), width %d (is %d)" % (name, top, TO, now, 360 * turns % 360, width, WIDTH))
    assert abs(top - TO) <= 8 and abs(now) <= 10 and abs(width - WIDTH) <= 12, g
    return g


turned("steady", 0, 0)
turned("offset", 1.8, 0)
turned("offset-other-way", -1.8, 0)
turned("drifting", 1.2, 1.5)
print("PASS a turn counted by the gyro")
