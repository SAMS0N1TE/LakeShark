"""The tall panel's slides (lssim built with -DLSSIM_SWIPE=ON): QUICK and the
buttons stay where they are while HOME's pages move, and what SETTINGS > SCROLL
hides is gone from the glass and on a sheet. Usage: swipe_check.py LSSIM"""
import concurrent.futures as cf
import os
import re
import subprocess
import sys
import tempfile

W, H = 568, 1232
KEYS, TABS, NO_DROP, NO_BACK = 0x04, 0x100, 0x02, 0x200     # ls_slide_ui.c pack()


def shot(sim, app, *args, opts=0, limit=60, **env):
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, "x.bmp")
        r = subprocess.run([sim, app, "-d", *args, "-o", out], cwd=d, capture_output=True, text=True,
                           errors="replace", timeout=limit, env=dict(os.environ, LSSIM_SWIPE_OPTS=str(opts), **env))
        with open(out, "rb") as f:
            b = f.read()
    at = int.from_bytes(b[10:14], "little")
    bits, tall = int.from_bytes(b[28:30], "little"), int.from_bytes(b[22:26], "little", signed=True)
    row = (W * bits // 8 + 3) & ~3
    rows = [b[at + y * row:at + y * row + W * bits // 8] for y in range(H)]
    return r.stdout, rows if tall < 0 else rows[::-1], bits // 8


def across(rows, px, land):
    """The picture as its reader sees it, a list of rows of pixels."""
    grid = [[r[x * px:x * px + px] for x in range(W)] for r in rows]
    return [[grid[H - 1 - x][y] for x in range(H)] for y in range(W)] if land else grid


def moving(sim, land):
    a = ["-l"] if land else []
    said, still, px = shot(sim, "home", *a)
    _, half, _ = shot(sim, "home", *a, "-x", "`r300")      # in landscape that starts on the receiver
    s, h = across(still, px, land), across(half, px, land)
    changed = [y for y in range(len(s)) if s[y] != h[y]]
    text = said.splitlines()
    # the grid's row that names QUICK, or holds its keys, and the last one with a button
    quick = [i for i, r in enumerate(text) if "QUICK" in r or "SOUND ON" in r]
    cells = [i for i, r in enumerate(text) if r[:3].strip().isdigit()]
    assert changed and quick and cells, (land, len(changed), quick)
    first, ch = cells[0], (W if land else H) / len(cells)
    top = (min(quick) - first - (1 if land else 0)) * ch
    assert max(changed) < top + ch, ("QUICK moved", land, max(changed), top)
    assert len(changed) > 100, len(changed)
    return "QUICK and the buttons hold still, " + ("landscape" if land else "portrait")


def hidden(sim, land):
    a = ["-l"] if land else []
    shown, gone = shot(sim, "home", *a, opts=TABS)[0], shot(sim, "home", *a, opts=KEYS)[0]
    assert "ALL APPS" in shown and (land or "RADIOS" in shown) and "ALL APPS" not in gone and "RADIOS" not in gone, gone
    # as shipped: the tabs are on the drop-down, the buttons where they were
    plain = shot(sim, "home", *a)[0]
    assert "ALL APPS" in plain and "RADIOS" not in plain, plain
    # an app: the sheet from below covers its rows, and shuts to the same picture
    _, was, _ = shot(sim, "set", *a, "-x", "~4", opts=KEYS)
    _, out, _ = shot(sim, "set", *a, "-x", "`b", opts=KEYS)
    _, back, _ = shot(sim, "set", *a, "-x", "`b,`-", opts=KEYS)
    assert out != was and back == was, "the sheet left something behind"
    # with no drop-down to hold them the tabs stay upright, and sideways the bar goes HOME
    if land:
        assert "< HOME" in shot(sim, "set", *a, opts=NO_DROP)[0] and "< HOME" not in shot(sim, "set", *a)[0]
        assert "ALL APPS" in shot(sim, "set", *a, "-x", "16:0,~3", opts=NO_DROP)[0]
    else:
        assert "RADIOS" in shot(sim, "home", *a, opts=NO_DROP)[0]
    return "hidden buttons are on the sheets, " + ("landscape" if land else "portrait")


def back(sim, land):
    """The left edge goes back: from an app to HOME, and leaves nothing of
    itself on the glass. Switched off, the app keeps the finger."""
    a = ["-l"] if land else []
    title = lambda said: said.splitlines()[2]
    home, still, _ = shot(sim, "home", *a)
    said, rows, _ = shot(sim, "set", *a, "-x", "`l,~3")
    assert "SET" in title(shot(sim, "set", *a)[0]) and "HOME" in title(said), said[:300]
    left = [y for y in range(H) if rows[y] != still[y]]
    assert not left, ("the tab left something behind", land, len(left), left[:3])
    # while it is pulled: a solid hill at the edge, the same over any app, and the rest of the app where it was
    seen = []
    for app in ("p25", "adsb"):
        at = {n: across(*shot(sim, app, *a, *x)[1:], land) for n, x in (("still", []), ("near", ["-x", "`l30"]), ("far", ["-x", "`l130"]))}
        for n in ("near", "far"):
            cells = [(x, y) for y, r in enumerate(at[n]) for x, c in enumerate(r) if c != at["still"][y][x]]
            assert cells and max(x for x, _ in cells) < 72, ("past the swell", app, land, n, max(cells, default=0))
            seen.append(max(x for x, _ in cells))
        mid = len(at["far"]) // 2
        seen.append([tuple(at["far"][y][:40]) for y in range(mid - 40, mid + 40)])
        assert at["near"][mid][2] != at["far"][mid][2], ("it does not light", app, land)
    assert seen[1] > seen[0] + 10, ("it does not grow", land, seen[:2])
    assert seen[2] == seen[5], ("the app shows through", land)
    # a finger that hardly moved stays in the app, however short the pull is set
    for opts, near in ((0, "`l60^"), (0x10, "`l30^"), (0x20, "`l100^")):
        assert "SET" in title(shot(sim, "set", *a, "-x", near + ",~3", opts=opts)[0]), ("a twitch goes back", land, opts)
    assert "HOME" in title(shot(sim, "set", *a, "-x", "`l45^,~3", opts=0x10)[0]), ("a short pull does not go back", land)
    out = subprocess.run([sim, "set", "-d", *a, "-x", "`l"], capture_output=True, text=True, errors="replace", timeout=60,
                         env=dict(os.environ, LSSIM_SWIPE_OPTS=str(NO_BACK))).stdout
    assert "did not take" in out, ("off, and it still goes back", land)
    return "the left edge goes back, " + ("landscape" if land else "portrait")


def curtain(sim, land):
    """The status bar stays where it is and the menu hangs from it: the menu
    stands still, bars run ahead of it and light where letting go opens it, and
    past them the app is untouched. In every size of letters, dark and light."""
    a = ["-l"] if land else []
    for more in ([], ["-D"], ["-F", "1"], ["-F", "4"]):
        env = dict(LSSIM_BATT="82", LSSIM_CLOCK="10:42 PM")
        at = {n: across(*shot(sim, "p25", *a, *more, *x, **env)[1:], land) for n, x in
              (("still", []), ("near", ["-x", "`t70"]), ("far", ["-x", "`t200"]), ("open", ["-x", "`t"]))}
        # A finger on the bar holds the app still. Open, the app goes on under it and a
        # receiver's graphs may be a step further than they were before the menu came.
        if at["open"][420:] != at["still"][420:]:
            later = across(*shot(sim, "p25", *a, *more, "-x", "~1", **env)[1:], land)
            assert at["open"][420:] == later[420:], ("the app is neither where it was nor a frame on", land, more)
            at["open"] = [o if y < 420 else at["still"][y] for y, o in enumerate(at["open"])]
        wide = len(at["still"][0])
        in_ = slice(100, wide - 100)                         # past the round corners
        ground = at["still"][2][100]                         # the first line of another colour ends the bar
        line = next(y for y in range(10, 70) if len(set(at["still"][y][in_])) == 1 and at["still"][y][100] != ground)
        for n in ("near", "far", "open"):
            assert all(at[n][y][in_] == at["still"][y][in_] for y in range(line)), ("the status bar moved", land, more, n)
        ends = {n: max(y for y in range(len(at[n])) if at[n][y] != at["still"][y]) for n in ("near", "far", "open")}
        assert ends["near"] < 130 and ends["near"] + 60 < ends["far"] < ends["open"] < 420, ("how far it hangs", land, more, ends)
        mid, tip = wide // 2, {}
        for n in ("near", "far"):                            # the end of the longest bar near the middle
            y = ends[n]
            tip[n] = next(at[n][y][x] for x in range(mid - 40, mid + 40) if at[n][y][x] != at["still"][y][x])
        assert tip["near"] != tip["far"], ("the bars do not light", land, more)
        # what is uncovered is where it is when all of it is
        y = line + 14
        same = sum(at["far"][y + k][x] == at["open"][y + k][x] for k in range(60) for x in range(mid - 60, mid + 60))
        assert same > 60 * 120 * 0.98, ("the menu moved", land, more, same)
    return "the menu hangs still from the status bar, " + ("landscape" if land else "portrait")


def settings(sim, land):
    a = ["-l"] if land else []
    front = [r for r in shot(sim, "set", *a)[0].splitlines() if r[:3].strip().isdigit()]
    y = next(i for i, r in enumerate(front) if " SCROLL " in r)
    card = "%d:%d" % (front[y].index("SCROLL") - 2, y)
    said = shot(sim, "set", *a, "-x", card + ",~3")[0]
    for word in ("Page scroll", "Swipe back", "Drop-down", "Bottom buttons", "Top tabs", "Pull", "Glide", "ANSWERS IN"):
        assert word in said, (word, said)
    rows = [r for r in said.splitlines() if r[:3].strip().isdigit()]
    y = next(i for i, r in enumerate(rows) if "Bottom buttons" in r)
    after = shot(sim, "set", *a, "-x", "%s,~3,%d:%d,~3" % (card, rows[y].index("Bottom buttons") - 2, y + 1))[0]
    assert after.count("hidden") == said.count("hidden") + 1, after
    return "SETTINGS > SCROLL changes what is on the glass, " + ("landscape" if land else "portrait")


def rests(sim, land):
    """Every slide comes to rest, in every size of letters: one that stops a
    pixel short of its end leaves the finger with nobody."""
    a, late = ["-l"] if land else [], []
    for font in range(5):
        for app, slide, opts in (("home", "`t", 0), ("home", "`t,`-", 0), ("home", "`r", 0), ("set", "`b", KEYS), ("set", "`l", 0)):
            try:
                shot(sim, app, *a, "-F", str(font), "-x", slide, opts=opts, limit=8)
            except subprocess.TimeoutExpired:
                late.append((font, slide))
            except FileNotFoundError:                   # the largest letters upright: no slides on so few columns
                assert font == 2 and not land, (font, slide)
    assert not late, ("never at rest", late)
    return "every slide comes to rest, " + ("landscape" if land else "portrait")


def steady(sim, land):
    """HOME pressed on the menu over another screen: from the first move of the
    menu's way out, HOME is what stands behind it. Two frames take turns on the
    glass, and one of them used to hold the screen that was left."""
    a, key = (["-l"], "`p240:270") if land else ([], "`p150:270")
    said, home, px = shot(sim, "set", *a, "-x", "`t," + key)
    home = across(home, px, land)
    stray = re.search(r"stray (\d+) of (\d+)", said)      # the count the board keeps of itself
    assert stray and int(stray.group(1)) == 0 and int(stray.group(2)) > 300, ("the board's own count", land, stray and stray.group(0))
    for n in range(1, 5):
        said, rows, px = shot(sim, "set", *a, "-x", "`t,`=%d,%s" % (n, key))
        assert "HOME" in said.splitlines()[2], said[:300]
        rows = across(rows, px, land)
        # from the menu's first key on: the status bar above it is HOME's already
        edge = next(y for y in range(48, len(rows)) if rows[y:y + 40] == home[y:y + 40])
        late = [y for y in range(edge, len(rows)) if rows[y] != home[y]]
        assert (edge > 48 or n > 1) and not late, ("the screen that was left is back", land, n, edge, late[:3], len(late))
    return "HOME stands still behind the menu that opened it, " + ("landscape" if land else "portrait")


def unlit(sim, land):
    """The pages HOME draws ahead of a finger light none of its keys, and nor
    does coming from another screen."""
    a = ["-l"] if land else []
    _, alone, px = shot(sim, "home", *a, LSSIM_NO_SLIDES="1")
    alone = across(alone, px, land)
    for how in (("home", *a), ("set", *a, "-x", "`t,%s" % ("`p240:270" if land else "`p150:270"))):
        rows = across(shot(sim, *how, opts=TABS)[1], px, land)
        # the status bar has the menu's look only where there is a menu
        off = [y for y in range(40, len(rows) - 24) if rows[y] != alone[y]]
        assert not off, ("a key is lit", land, how[0], len(off), off[:2], off[-2:])
    return "nothing on HOME lights by itself, " + ("landscape" if land else "portrait")


def main():
    sim, bad = os.path.abspath(sys.argv[1]), 0
    jobs = [(f, land) for f in (moving, hidden, back, curtain, settings, rests, steady, unlit) for land in (False, True)]
    with cf.ThreadPoolExecutor(4) as ex:
        for (f, land), j in [((f, land), ex.submit(f, sim, land)) for f, land in jobs]:
            try:
                print("PASS " + j.result())
            except Exception as e:                      # noqa: BLE001 - each is reported, all are run
                bad += 1
                print("FAIL %s %s: %s" % (f.__name__, "landscape" if land else "portrait", str(e)[:1500]))
    print("%d of %d" % (len(jobs) - bad, len(jobs)))
    return bad != 0


if __name__ == "__main__":
    sys.exit(main())
