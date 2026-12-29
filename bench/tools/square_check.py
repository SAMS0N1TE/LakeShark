"""The square face (CoreP4X, 480x480): what a tap on the glass opens, and that
the first key on each app's bottom sheet answers. Usage: square_check.py LSSIM"""
import concurrent.futures as cf
import os
import subprocess
import sys
import tempfile

SHEET = ["fm", "p25", "falls", "radio", "adsb", "link", "diag", "sweep"]
# app, tap COL:ROW, must change the picture: the keys the square faces draw themselves
TAPS = [("p25", "39:25"), ("fm", "20:6"), ("radio", "5:25"), ("adsb", "6:25"), ("adsb", "20:5"),
        ("labs", "20:10"), ("link", "22:24"), ("gps", "18:3"), ("sweep", "4:25"), ("falls", "16:12"),
        ("mesh", "36:3"), ("fm", "+0,22:22"), ("subghz", "30:19,40:25"), ("subghz", "30:19,5:25"), ("subghz", "8:19"), ("subghz", "20:4"), ("tv", "20:12")]
# app, one way, another way: LAKE TV's full screen, and that it ends or holds
SAME = [("tv", "20:0,20:0", "20:12,20:20"), ("tv", "20:0,20:0", "20:12,`l"), ("tv", "20:0,20:0", "20:12,`d5"),
        ("home", "`r", "`d3"), ("tv", "20:12,`d1", "`d1,20:12"), ("tv", "20:12,`d4,`l", "20:12,`d4,`l,`t,`-")]


def shot(sim, app, script, here):
    out = os.path.join(here, "x.bmp")
    r = subprocess.run([sim, app, "--corep4x", "-d", "-x", script, "-o", out], cwd=here,
                       capture_output=True, text=True, errors="replace", timeout=60, check=True)
    with open(out, "rb") as f:
        return r.stdout, f.read()


def deck(sim, app):
    if app in ("fm", "falls", "p25", "radio", "adsb"):
        # The receiver tray owns the first control. Tap its minus sign
        # and verify the actual gain step as well as the changed picture.
        pull = "S21:26>21:16,~5,"
        minus = "2:24" if app == "adsb" else "2:20"
        old, new = ("49", "48") if app == "adsb" else ("28", "25")
        if app == "fm":
            old, new = "28.0 dB", "25.4 dB"
        with tempfile.TemporaryDirectory() as d:
            before, a = shot(sim, app, pull + "20:0,~4", d)
            after, b = shot(sim, app, pull + minus + ",~4", d)
            if a == b or "GAIN " + old not in " ".join(before.split()) or "GAIN " + new not in " ".join(after.split()):
                return f"{app}: gain did not step from {old} to {new}"
            # Keep the old actions covered through their current routes.
            routes = {"p25": (pull + "S38:24>4:24,~5,S38:24>4:24,~5,5:24,~5", "BUSIEST / 16 MIN"),
                      "radio": ("+r,~5", "selected"), "adsb": ("+m,~20", "LAKESHARK  MAP")}
            if app in routes:
                script, want = routes[app]
                if want not in shot(sim, app, script, d)[0]:
                    return f"{app}: missing {want}"
        return None
    with tempfile.TemporaryDirectory() as d:
        said, _ = shot(sim, app, "`d0", d)
    line = next((s for s in said.splitlines() if s.startswith("deck:")), "deck: nothing")
    return None if line.endswith("answered") else f"{app}: {line}"


def tap(sim, app, script):
    # The last tap against one on the title, which does nothing and takes as many frames.
    idle = ",".join(script.split(",")[:-1] + ["20:0"])
    with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as e:
        same = shot(sim, app, idle, d)[1] == shot(sim, app, script, e)[1]
    return f"{app}: a tap at {script} did nothing" if same else None


# The drop-down's four keys land on their page from an app, full-screen TV and MAP.
GO = {"home": 120, "mesh": 200, "radios": 280, "set": 360}
FROM = [("fm", ""), ("tv", "20:12,"), ("map", "")]


def go(sim, page, x, app, first):
    with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as e:
        said = shot(sim, app, f"{first}`t,`p{x}:210", d)[0]
        want = shot(sim, page, "20:0", e)[0]
    now = [s for s in said.splitlines() if s.startswith("on: ")]
    return None if now and now[-1:] == [s for s in want.splitlines() if s.startswith("on: ")][-1:] else f"{app}: the {page} key went to {now}"


def rows(bmp, y0, y1):
    """Pixel rows of a BMP, counted from the top."""
    at, w, h, bits = (int.from_bytes(bmp[a:a + n], "little", signed=True) for a, n in ((10, 4), (18, 4), (22, 4), (28, 2)))
    line = (w * bits + 31) // 32 * 4
    return [bmp[at + line * (y if h < 0 else h - 1 - y):][:line] for y in range(y0, y1)]


def still(sim, script, rest, head):
    """A page half in: what is above and below the tiles has not moved, the tiles have."""
    with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as e:
        a, b = shot(sim, "home", rest, d)[1], shot(sim, "home", script, e)[1]
    ok = rows(a, 0, head) == rows(b, 0, head) and rows(a, 452, 480) == rows(b, 452, 480) and rows(a, 60, 400) != rows(b, 60, 400)
    return None if ok else f"home: {script} moved the bar, the title or the marks, or not the tiles"


def same(sim, app, one, other):
    with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as e:
        alike = shot(sim, app, one, d)[1] == shot(sim, app, other, e)[1]
    return None if alike else f"{app}: {one} and {other} should look alike"


# The drop-down's faders: brightness at the left edge, volume at the right one.
LEFT, RIGHT = 57, 423


def level(sim, name, script, moves):
    """Only the fader under the finger moves, and only when it is dragged."""
    with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as e:
        a, b = shot(sim, "home", "`t", d)[1], shot(sim, "home", "`t," + script, e)[1]
    size = len(rows(a, 0, 1)[0]) // 480
    half = [[r[x * size:(x + 110) * size] for r in rows(p, 40, 284)] for p in (a, b) for x in (0, 370)]
    moved = (half[0] != half[2]) + 2 * (half[1] != half[3])
    return None if moved == moves else f"{name}: moved {('nothing', 'brightness', 'volume', 'both')[moved]}"


LEVELS = [("a tap on brightness", f"`p{LEFT}:90", 0), ("a tap on volume", f"`p{RIGHT}:220", 0),
          ("a brush of volume", f"`p{RIGHT}:200^5", 0), ("brightness dragged", f"`p{LEFT}:100^-90", 1),
          ("volume dragged", f"`p{RIGHT}:100^-90", 2), ("volume dragged past the top", f"`p{RIGHT}:200^190", 2)]


def main():
    sim = os.path.abspath(sys.argv[1])
    with cf.ThreadPoolExecutor(4) as pool:
        jobs = [pool.submit(deck, sim, a) for a in SHEET] + [pool.submit(tap, sim, a, t) for a, t in TAPS]
        jobs += [pool.submit(same, sim, *s) for s in SAME]
        jobs += [pool.submit(go, sim, p, x, a, f) for p, x in GO.items() for a, f in FROM]
        jobs += [pool.submit(level, sim, *s) for s in LEVELS]
        jobs += [pool.submit(still, sim, *s) for s in (("`r200", "20:0", 27), ("`d0,`r200", "`d0", 44))]
        bad = [j.result() for j in jobs if j.result()]
    print("\n".join(bad) if bad else f"{len(jobs)} square checks pass")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
