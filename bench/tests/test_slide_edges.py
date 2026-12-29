"""Raw edge contacts, overflow keys and shell state through the two map apps."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def run(exe, root, app, posture, script, font=0, **extra):
    flags = {"square": ["--corep4x"], "sideways": ["-l"], "reverse": ["--ccw"], "upright": []}
    # These cases exercise the classic shell deck. The default MAP grip
    # and the raw bottom edge are covered together in test_map_gestures.
    env = dict(os.environ, LSSIM_SWIPE_OPTS="0", LSSIM_MAP_CLASSIC="1")
    env.update(extra)
    cmd = [exe, app, *flags[posture], "-F", str(font), "-d", "-x", script, "-o", str(root / "test.bmp")]
    return subprocess.run(cmd, cwd=root, env=env, text=True, errors="replace",
                          capture_output=True, timeout=30, check=True).stdout


def grid(output):
    return [line[4:] for line in output.splitlines() if re.match(r"^\s*\d+ ", line)]


def states(output):
    return list(map(int, re.findall(r"^slide side: (-?\d+)$", output, re.M)))


def controls(output):
    return re.findall(r"^control: (.+)$", output, re.M)


def follow_modes(output):
    return [mode[1] for line in grid(output) if "height" in line
            if (mode := re.search(r"\b(FIT ALL|SELECTED|PICKED|NEAREST|OFF)\b", line))]


def no_tabs(output):
    for i, line in enumerate(grid(output)):
        if "HOME" in line and "MESH" in line and "RADIOS" in line and "SET" in line:
            raise AssertionError((i, line))


def test_edges(exe, root, posture, width, height):
    env = dict(LAPSIM="pagers", LAPSIM_CONSENT="grant", LSSIM_TOUCH_TRACE="1")
    initial = run(exe, root, "lap", posture, "#layout,`j", **env)
    _, _, cw, _, ox, _ = map(int, re.search(r"layout: ([\d ]+)", initial)[1].split())
    search = next(line for line in grid(initial) if "SEARCH" in line)
    x = ox + cw * (search.index("SEARCH") + 2) + cw // 2
    assert not controls(initial), initial
    out = run(exe, root, "lap", posture, f"`p{x}:{height-2}^{height//3},#slide", **env)
    assert states(out) == [-1], (posture, states(out))
    # An upward twitch can end in a different row. SEARCH answers once from
    # the original press at every row, including the margin below the grid.
    for jitter in (0, 5):
        touches = [f"`p{x}:{y}^{jitter},#slide,#dump" for y in range(height - 36, height)]
        out = run(exe, root, "lap", posture, ",".join(touches), **env)
        assert states(out) == [-1] * 36, (posture, jitter, states(out))
        assert len(re.findall(r"^app tap:", out, re.M)) == 36, (posture, jitter, out[-2500:])
        modes = [re.search(r"\b(AUTO|HOLD)\b", line)[1] for line in grid(out)
                 if "|" in line and re.search(r"\b(AUTO|HOLD)\b", line)]
        assert len(modes) >= 36 and all(a != b for a, b in zip(modes[:35], modes[1:36])), (posture, jitter, modes)
    # Repeat with a shell sheet available and a real button in its app.
    app, label = ("adsb", "FOLLOW") if posture == "square" else ("map", "OPTIONS")
    initial = run(exe, root, app, posture, "#layout,`j")
    assert controls(initial), initial
    _, _, cw, ch, ox, oy = map(int, re.search(r"layout: ([\d ]+)", initial)[1].split())
    row, button = next((row, line) for row, line in reversed(list(enumerate(grid(initial))))
                       if label in line and "|" in line)
    x = ox + cw * (button.index(label) + 2) + cw // 2
    for jitter in (0, 5):
        close = ",@esc" if app == "map" else ""
        # Square FOLLOW is above the glass edge, in a three-row key. The
        # separate edge sweeps still test the margins below the grid.
        ys = range(height - 36, height) if app == "map" else (
            oy + (row + offset) * ch + ch // 2 for offset in (-1, 0, 1))
        taps = [f"`p{x}:{y}^{jitter},#slide,#dump{close}" for y in ys]
        out = run(exe, root, app, posture, ",".join(taps))
        assert states(out) == [-1] * len(taps), (posture, jitter, states(out))
        if app == "map":
            assert sum("MAP OPTIONS" in line for line in grid(out)) == 36, (posture, jitter)
        else:
            before = follow_modes(initial)
            modes = follow_modes(out)
            assert len(before) == 1, (posture, before)
            # lssim emits a final frame after the explicitly requested dumps.
            assert len(modes) == len(taps) + 1, (posture, jitter, modes)
            assert modes[-1] == modes[-2], (posture, jitter, modes)
            steps = before + modes[:-1]
            assert all(a != b for a, b in zip(steps, steps[1:])), (posture, jitter, modes)
    out = run(exe, root, "adsb", posture,
              f"`p{width//2}:1,#slide,`p2:{height//2},#slide,`p{width-2}:{height//2},#slide,"
              f"`p{width//2}:{height-2},#slide,`p{width//2}:{height-2}^{height//3},#slide")
    assert states(out) == [-1] * 5, (posture, states(out))
    assert any(re.search(r"\bGAIN\b", line) for line in grid(out)), posture


def lifecycle(exe, root, posture, width, height):
    drag = f"`p{width//2}:{height-2}^{height//3}"
    top = f"`p{width//2}:1^{-(height//3)}"
    sheet = f"{drag},#slide,`-"
    # The two map apps reserve the bottom edge for their own controls.
    out = run(exe, root, "adsb", posture,
              f"{sheet},+v,{sheet},+v,{sheet},+m,{sheet},+x,{sheet},+x,{drag},#slide,"
              f"!home,#slide,#dump,{top},#slide,`-,!adsb,{sheet},!home,#slide")
    assert states(out) == [-1, -1, -1, -1, -1, -1, -1, 0, -1, -1], (posture, states(out))
    no_tabs(out)
    # With FIND and OPTIONS already on tall glass the deck is empty.
    # A pull must still reach the existing HOME options. With hidden keys
    # it opens the real deck instead. Both are raw edge gestures.
    if posture == "upright":
        out = run(exe, root, "home", posture, f"{drag},#slide,#dump")
        assert "HOME OPTIONS" in out and "EDIT LAYOUT" in out, out
        out = run(exe, root, "home", posture, f"`j,{drag},#slide", LSSIM_SWIPE_OPTS="4")
        assert states(out) == [1] and "FIND" in controls(out), out
    # Switch out of HOME with a shell sheet open.
    shell, side = (drag, 1) if posture == "square" else (top, 0)
    for app in ("map", "adsb"):
        # Open the shell sheet on HOME, then switch into and out of each app.
        out = run(exe, root, "home", posture,
                  f"{shell},#slide,!{app},#slide,#dump,{drag},#slide,!home,{shell},#slide,!{app},#slide")
        assert states(out) == [side, -1, -1, side, -1], (posture, app, states(out))
        no_tabs(out)
        # A new process with the same setting stands in for a fresh boot.
        no_tabs(run(exe, root, "home", posture, "#dump"))
        if posture == "square":
            continue
        out = run(exe, root, app, posture,
                  f"#nomem,{top},#slide,#dump,`-,#mem,!home,{top},#slide,!{app},#slide,#dump")
        assert states(out) == [0, 0, -1], (posture, app, states(out))
        no_tabs(out)
    if posture == "upright":
        shown = run(exe, root, "home", posture, "#dump", LSSIM_SWIPE_OPTS="0x100")
        assert any(all(tab in line for tab in ("HOME", "MESH", "RADIOS", "SET")) for line in grid(shown)), shown


def test_contents(exe, root, posture):
    pages = {
        "map": ["~2", "+x", "+j", "+d", "+y", "+w"],
        "adsb": ["~2", "+v", "+g", "+l", "+w", "@enter"],
        "gps": ["~2"], "radio": ["~2"], "set": ["~2"], "home": ["~2"],
    }
    for app, actions in pages.items():
        for action in actions:
            out = run(exe, root, app, posture, action + ",`j")
            names = controls(out)
            assert len(names) == len(set(names)), (posture, app, action, names)
            # Filled keys are framed vertically in the cell dump. Split at
            # separators so a label inside a value does not count as a key.
            visible = {part.strip(" .") for row in grid(out) for part in row.split("|")}
            assert not visible.intersection(names), (posture, app, action, visible.intersection(names))
    if posture == "square":
        for app in ("radio", "fm", "p25"):
            out = run(exe, root, app, posture, "`j", LSSIM_RTL="absent")
            assert "PICK RADIO" in out and "RADIO" not in controls(out), (app, controls(out))


def test_low_memory(exe, root, posture, width, height):
    bottom = f"`p{width//2}:{height-2}^{height//3}"
    top = f"`p{width//2}:1^{-height//2}"
    # Allow a full-size shell buffer in the control run, then force fallbacks.
    full = 4 * width * height
    for largest in (full, 300000, 0):
        for app, action in (("map", "+x"), ("adsb", "+v"), ("adsb", "+m,+x")):
            out = run(exe, root, app, posture,
                      f"{action},~3,`j,#psram={largest},"
                      f"{bottom},#slide,`-,#slide,{top},#slide,`-,#slide,{bottom},#slide,`-,#slide,"
                      # a tap on the map opens its card, which hides no key
                      f"`p{width//2}:{height-2}^5,#slide,!home,#slide")
            assert controls(out), (posture, app, action)
            assert states(out) == [-1, -1, 0, -1, -1, -1, -1, -1], (posture, app, action, largest, states(out))
            refused = re.findall(r"^psram refused: (\d+) bytes", out, re.M)
            assert (not refused if largest == full else len(refused) >= 2), (posture, app, action, refused)
            no_tabs(out)
    out = run(exe, root, "map", posture, f"+x,#psram=0,{bottom},+o,#dump,#slide")
    assert states(out) == [-1] and any("MAP OPTIONS" in line for line in grid(out)), (posture, out)


def test_large_square(exe, root):
    # HOME retains the large font while MAP and ADS-B normally use the denser
    # face. On return to HOME the slides must start on the smaller cell grid.
    out = run(exe, root, "home", "square",
              "`t,#slide,`-,!map,`p240:478^160,#slide,`-,!adsb,`p240:478^160,#slide,`-,!home,`t,#slide",
              font=2)
    assert states(out) == [0, -1, -1, 0], states(out)
    no_tabs(out)


if __name__ == "__main__":
    sim = str(Path(sys.argv[1]).resolve())
    squares = sys.argv[2] == "square"
    cases = [("square", 480, 480)] if squares else [("upright", 568, 1232), ("sideways", 1232, 568)]
    with tempfile.TemporaryDirectory() as tmp:
        for posture, width, height in cases:
            root = Path(tmp)
            test_edges(sim, root, posture, width, height)
            lifecycle(sim, root, posture, width, height)
            test_contents(sim, root, posture)
            if posture == "square":
                test_large_square(sim, root)
            else:
                test_low_memory(sim, root, posture, width, height)
            print(f"PASS {posture}: edge pixel rows, small moves, MAP and ADS-B, overflow contents")
        if not squares:
            test_low_memory(sim, root, "reverse", 1232, 568)
            print("PASS reverse landscape: memory limits and both sheets")
