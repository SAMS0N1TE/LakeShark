"""Tests of an app: what a person did, played again on every screen shape.

A test is one file, APP/tests/NAME.test, made by Studio's RECORD or by hand:

    # three hellos
    12  tap "HELLO"          the word on the glass, wherever this shape puts it
                             ("HELLO" 2 is the second one up from the bottom)
    30  key o                a letter, or enter esc tab up down left right ...
    44  drag 10,30 10,12     from one cell to another
    50  step tilt=0.3,0      a simulator step (lsdk sim --script's words)
    60  see "last one"       these words must be on the screen
    80  look                 the app's whole screen must be the one kept below

    [tall 80]
    |...                     what `look` saw when the test was accepted

The first number is the frame, 40 ms each on a clock that stands still between
frames, so a test plays the same every time. Every shape gets a clean card.
`shapes tall` keeps a test to some shapes. A crash, a hang or a broken rule of
the API fails a test on its own.
"""
import queue
import re
import shutil
import threading
import time
from pathlib import Path

import lsdk
import simhot

KEYS = {"enter": "0d", "esc": "1b", "tab": "09", "backspace": "7f", "space": "20", "up": "1b5b41", "down": "1b5b42",
        "right": "1b5b43", "left": "1b5b44", "home": "1b5b48", "end": "1b5b46", "pgup": "1b5b357e", "pgdn": "1b5b367e",
        "insert": "1b5b327e", "delete": "1b5b337e", "f1": "1b4f50", "f2": "1b4f51", "f3": "1b4f52", "f4": "1b4f53",
        "f5": "1b5b31357e", "f6": "1b5b31377e", "f7": "1b5b31387e", "f8": "1b5b31397e", "f9": "1b5b32307e",
        "f10": "1b5b32317e"}
NAMES = {v: k for k, v in KEYS.items()}
SHAPES = list(lsdk.SHAPES)


class TestError(ValueError):
    pass


class Stage:
    """The app on one shape, a frame at a time."""

    def __init__(self, app, shape="tall", no_radio=False, air=None):
        self.app, self.shape = Path(app), shape
        self.work = self.app / "build" / "test" / shape
        shutil.rmtree(self.work, ignore_errors=True)
        self.work.mkdir(parents=True, exist_ok=True)
        self.p = lsdk.sim_feed_process(app, shape, no_radio, stepped=str(self.work), air=air or False)
        self.lines, self.complaints, self.fault, self.frame, self.size, self.area = queue.Queue(), [], None, 0, None, None
        self.threads = [threading.Thread(target=self._read, args=a, daemon=True)
                        for a in ((self.p.stdout, self.lines.put), (self.p.stderr, self._grumble))]
        for t in self.threads:
            t.start()

    def _read(self, pipe, put):
        for raw in pipe:
            put(raw.decode("utf-8", "replace").rstrip("\r\n"))
        put(None)

    def _grumble(self, line):
        if line and line.startswith("simulator contract:") and line not in self.complaints:
            self.complaints.append(line)

    def say(self, line):
        try:
            self.p.stdin.write(line.encode() + b"\n")
            self.p.stdin.flush()
        except OSError:
            pass

    def until(self, mark, wait=20):
        """The lines up to the one that starts with mark; [] when it stopped before that (see .fault)."""
        got, end = [], time.time() + wait
        while time.time() < end:
            try:
                line = self.lines.get(timeout=max(0.01, end - time.time()))
            except queue.Empty:
                break
            if line is None:
                self.fault = self.fault or {"kind": "end", "message": "the app closed", "stack": []}
                return []
            m = re.search(r"(crash|hang): (.*)", line)
            if m and not self.fault:
                f = m[2].split("|")
                stack = [int(a, 16) for a in f[-1].split(",") if a]
                at = simhot.places(simhot.Image(lsdk.simapp_dll(self.app)), stack, self.app)
                self.fault = {"kind": m[1], "message": f[0] if m[1] == "crash" else "never came back from a frame",
                              "stack": [p for p in at if p["path"]]}
                if m[1] == "hang":
                    return []
            got.append(line)
            if mark in line:                             # the first picture may stand before it on the line
                return got
        self.fault = self.fault or {"kind": "hang", "message": "never came back from a frame", "stack": []}
        return []

    def run(self, frames):
        if frames > 0 and not self.fault:
            self.say("run %d" % frames)
            self.until("ran:", 20 + frames / 10)
            self.frame += frames

    def to(self, frame):
        self.run(frame - self.frame)

    def text(self):
        self.say("text")
        got = self.until("celled:")
        if not got:
            return []
        self.size = [int(v) for v in got[-1].split()[1:]]
        return [g[7:] for g in got if g.startswith("cells: ")]

    def trace(self):
        """What the next frame draws: ([(call, addresses, rects)], [x, y, w, h, columns, rows] of the app's area)."""
        self.say("trace")
        self.say("run 1")
        got = self.until("ran:")
        self.frame += 1
        calls, area = [], None
        for line in got:
            if line.startswith("traced: "):
                self.area = area = [int(v) for v in line.split()[1:]]
            elif line.startswith("drew: "):
                name, at, rects = line[6:].split("|")
                calls.append((name, [int(a, 16) for a in at.split(",") if a], [[int(v) for v in r.split(",")] for r in rects.split(";")]))
        return calls, area

    def cut_off(self):
        """[(path, line, cells past the edge, what)] of the words this frame runs off the side."""
        calls, area = self.trace()
        img, out = simhot.Image(lsdk.simapp_dll(self.app)), []
        for name, at, rects in calls:
            over = max((x + w - area[2] for x, y, w, h in rects if 0 <= y < area[3]), default=0)
            if over > 0 and re.search("put_str|put_glass|ui_chip", name):
                mine = [p for p in simhot.places(img, at, self.app) if p["path"]]
                if mine:
                    out.append((mine[0]["path"], mine[0]["line"], over, name))
        return out

    def mine(self, rows):
        """The glass with everything but the app's own area blank: the bars round it differ from shape to shape."""
        if not self.area:
            self.trace()
        if not self.area:
            return rows
        x, y, w, h = self.area[:4]
        return [" " * x + r[x:x + w] if y <= i < y + h else "" for i, r in enumerate(rows)]

    def screen(self):
        """The app's own part of the glass: the bars above and below it are the firmware's."""
        _, area = self.trace()
        rows = self.text()
        if area:
            x, y, w, h = area[:4]
            rows = [r[x:x + w] for r in rows[y:y + h]]
        return [r.rstrip() for r in rows]

    def touch(self, phase, col, row):
        _, _, cw, ch = self.size or (self.text() and self.size)
        self.say("touch %s %d %d" % (phase, col * cw + cw // 2, row * ch + ch // 2))

    def tap(self, col, row):
        self.touch("down", col, row)
        self.run(2)
        self.touch("up", col, row)

    def close(self):
        self.say("quit")
        try:
            self.p.wait(3)
        except Exception:
            self.p.kill()
            self.p.wait(3)
        for t in self.threads:
            t.join(1)
        for f in (self.p.stdin, self.p.stdout, self.p.stderr):
            try:
                f.close()
            except OSError:
                pass

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


# ------------------------------------------------------------------ the file

def folder(app):
    return Path(app) / "tests"


def names(app):
    return sorted(p.stem for p in folder(app).glob("*.test"))


def _quoted(s):
    m = re.match(r'"((?:[^"\\]|\\.)*)"\s*(\d+)?\s*$', s)
    if not m:
        return None, None
    return re.sub(r"\\(.)", r"\1", m[1]), int(m[2] or 1)


def parse(text):
    """{shapes, about, steps: [(frame, word, rest, line)], looks: {(shape, frame): rows}}"""
    t = {"shapes": SHAPES, "about": "", "steps": [], "looks": {}, "radio": True, "air": None}
    rows = None
    for n, raw in enumerate(text.splitlines(), 1):
        if rows is not None and raw.startswith("|"):
            rows.append(raw[1:].rstrip())
            continue
        line = raw.strip()
        if not line:
            continue
        if line.startswith("#"):
            t["about"] = t["about"] or line.lstrip("# ")
            continue
        m = re.match(r"\[(\w+) (\d+)\]$", line)
        if m:
            if m[1] not in SHAPES:
                raise TestError("line %d: a shape is %s" % (n, ", ".join(SHAPES)))
            rows = t["looks"][m[1], int(m[2])] = []
            continue
        m = re.match(r"shapes\s+(.+)", line)
        if m:
            t["shapes"] = [s for s in re.split(r"[ ,]+", m[1])]
            if set(t["shapes"]) - set(SHAPES):
                raise TestError("line %d: a shape is %s" % (n, ", ".join(SHAPES)))
            continue
        if line == "no radio":
            t["radio"] = False
            continue
        m = re.match(r"air\s+(\S.*)$", line)
        if m:
            t["air"] = m[1]
            continue
        m = re.match(r"(\d+)\s+(tap|key|drag|step|see|look|in)\b\s*(.*)$", line)
        if not m:
            raise TestError('line %d: FRAME then tap, key, drag, step, see or look; got "%s"' % (n, line[:60]))
        word, rest = m[2], m[3].strip()
        ok = {"tap": _quoted(rest)[0] is not None or re.match(r"\d+,\d+$", rest), "key": len(rest) == 1 or rest in KEYS,
              "drag": re.match(r"\d+,\d+ \d+,\d+$", rest), "see": _quoted(rest)[0] is not None, "look": not rest,
              "in": re.match(r"([0-9a-f]{2})+$", rest), "step": bool(rest)}[word]
        if not ok:
            raise TestError("line %d: %s does not read as a %s" % (n, rest or "nothing", word))
        t["steps"].append((int(m[1]), word, rest, n))
    t["steps"].sort(key=lambda s: s[0])
    return t


def write(t):
    out = ["# " + t["about"]] if t["about"] else []
    if t["shapes"] != SHAPES:
        out.append("shapes " + " ".join(t["shapes"]))
    if not t["radio"]:
        out.append("no radio")
    if t["air"]:
        out.append("air " + t["air"])
    out += ["%-5d %s" % (s[0], (s[1] + " " + s[2]).strip()) for s in t["steps"]]
    for (shape, frame), rows in sorted(t["looks"].items(), key=lambda k: (k[0][1], SHAPES.index(k[0][0]))):
        out += ["", "[%s %d]" % (shape, frame)] + ["|" + r for r in rows]
    return "\n".join(out) + "\n"


def load(app, name):
    if not re.fullmatch(r"[\w -]{1,40}", name):
        raise TestError("a test's name is letters, digits, _ and -")
    f = folder(app) / (name + ".test")
    try:
        return parse(f.read_text(encoding="utf-8"))
    except OSError:
        raise TestError("no test " + name)


def save(app, name, t):
    if not re.fullmatch(r"[\w -]{1,40}", name):
        raise TestError("a test's name is letters, digits, _ and -")
    folder(app).mkdir(exist_ok=True)
    (folder(app) / (name + ".test")).write_text(write(t), encoding="utf-8", newline="\n")


# ------------------------------------------------------------------ playing one

def find(rows, word, nth=1):
    """The cell in the middle of the nth place a word stands on the glass, counted from the bottom: keys sit
    there, and the titles and text that share their names stand above them."""
    for whole in (True, False):                          # HELLO by itself before the one in HELLOS
        k = 0
        for y in range(len(rows) - 1, -1, -1):
            r = rows[y]
            for m in re.finditer(re.escape(word), r):
                if whole and re.match(r"\w", r[m.end():m.end() + 1] or " ") or whole and re.search(r"\w$", r[:m.start()]):
                    continue
                k += 1
                if k == nth:
                    return (m.start() + m.end() - 1) // 2, y
    return None


def act(st, word, rest):
    """Do one step on the stage. Words when it cannot be done."""
    if word == "key":
        st.say("in " + (KEYS.get(rest) or rest.encode("latin1").hex()))
    elif word == "in":
        st.say("in " + rest)
    elif word == "step":
        st.say("step " + rest)
    elif word == "tap":
        what, nth = _quoted(rest)
        if what is None:
            at = tuple(int(v) for v in rest.split(","))
        else:
            rows = st.text()
            at = find(st.mine(rows), what, nth) or find(rows, what, nth)
        if not at:
            return 'there is no "%s" to tap' % what
        st.tap(*at)
    elif word == "drag":
        a, b = [tuple(int(v) for v in p.split(",")) for p in rest.split()]
        st.touch("down", *a)
        for i in range(1, 7):
            st.run(1)
            st.touch("move", a[0] + (b[0] - a[0]) * i // 6, a[1] + (b[1] - a[1]) * i // 6)
        st.run(1)
        st.touch("up", *b)
    return None


def play(app, t, shape, accept=False):
    """One shape: {shape, ok, why, frame, line, want, got, fault}. With accept, `look` keeps what it sees."""
    out = {"shape": shape, "ok": True, "why": "", "frame": 0, "line": 0}

    def fail(why, **more):
        out.update(ok=False, why=why, frame=st.frame, **more)
        return out
    t0 = time.time()
    with Stage(app, shape, not t["radio"], t["air"]) as st:
        st.run(2)
        for frame, word, rest, line in t["steps"]:
            out["line"] = line
            st.to(frame)
            if not st.fault:
                if word == "see":
                    rows = st.screen()
                    if not st.fault and not any(_quoted(rest)[0] in r for r in rows):
                        return fail("%s is not on the screen" % rest, got=rows)
                elif word == "look":
                    rows = st.screen()
                    want = t["looks"].get((shape, frame))
                    if not st.fault and accept:
                        t["looks"][shape, frame] = rows
                    elif not st.fault and want is None:
                        return fail("nothing kept yet for this shape", got=rows, want=None)
                    elif not st.fault and want != rows:
                        n = sum(1 for i in range(max(len(want), len(rows))) if (want[i:i + 1] or [""]) != (rows[i:i + 1] or [""]))
                        return fail("%d %s changed" % (n, "row" if n == 1 else "rows"), got=rows, want=want)
                else:
                    why = act(st, word, rest)
                    if why and not st.fault:
                        return fail(why, got=st.screen())
            if st.fault:
                f = st.fault
                at = f["stack"][0] if f["stack"] else None
                return fail("the app " + f["message"] + (" at %s:%d" % (at["path"], at["line"]) if at else ""), fault=f)
        if st.complaints:
            return fail(st.complaints[0].replace("simulator contract: ", ""))
    out["seconds"] = round(time.time() - t0, 2)
    return out


def run(app, name, accept=False):
    t = load(app, name)
    import concurrent.futures
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        got = list(pool.map(lambda s: play(app, t, s, accept), t["shapes"]))
    if accept:
        save(app, name, t)
    return {"name": name, "about": t["about"], "ok": all(g["ok"] for g in got), "shapes": got}


# ------------------------------------------------------------------ from a recording

def word_at(rows, col, row, mine):
    """The words under a finger, as `find` finds them again: ("SAVE AS", 1). A key is wider than its name,
    so the nearest words between the same two walls count. None when there are none."""
    best = None
    for y in range(max(0, row - 2), min(len(rows), row + 3)):
        for m in re.finditer(r"\w[\w.%/'-]*(?: \w[\w.%/'-]*)*", rows[y]):
            a, b = m.start(), m.end()
            gap = 0 if a <= col < b else min(abs(a - col), abs(col - b + 1))
            between = rows[row][min(col, a):max(col, b)] if y == row else ""
            if gap > 8 or "|" in between or "\u2502" in between:
                continue
            d = (gap + 3 * abs(y - row), y, a)
            if best is None or d < best[0]:
                best = (d, m[0], ((a + b - 1) // 2, y))
    if not best:
        return None
    rows = mine if any(best[1] in r for r in mine[best[2][1]:best[2][1] + 1]) else rows
    for nth in range(1, 20):
        if find(rows, best[1], nth) == best[2]:
            return best[1], nth
    return None


def from_recording(app, raw, shape, no_radio=False, about="", air=None):
    """raw: [(milliseconds, feed line)] as the simulator was given them. A test in words, its screens not yet kept."""
    steps, down, end = [], None, 0
    for ms, line in raw:
        frame = max(3, int(ms / 40))
        end = max(end, frame)
        w, _, rest = line.partition(" ")
        if w == "touch":
            phase, x, y = rest.split()
            x, y = int(x), int(y)
            if phase == "down":
                down = (frame, x, y)
            elif phase == "up" and down:
                steps.append((down[0], "_touch", (down[1], down[2], x, y)))
                down = None
            elif phase == "cancel":
                down = None
        elif w == "in":
            steps.append((frame, "in", rest.lower()))
        elif line == "step release" and (not steps or steps[-1][1:] == ("step", "release")):
            pass                                       # the page lets go of everything when it opens
        elif w in ("step", "look", "see"):
            steps.append((frame, w, rest))
    out = {"shapes": SHAPES, "about": about, "steps": [], "looks": {}, "radio": not no_radio, "air": air}
    with Stage(app, shape, no_radio, air) as st:
        st.run(2)
        for frame, word, rest in steps:
            st.to(frame)
            if st.fault:
                break
            if word == "_touch":
                rows = st.text()
                _, _, cw, ch = st.size
                x0, y0, x1, y1 = rest[0] // cw, rest[1] // ch, rest[2] // cw, rest[3] // ch
                if abs(rest[0] - rest[2]) <= 32 and abs(rest[1] - rest[3]) <= 32:
                    word, at = "tap", word_at(rows, x0, y0, st.mine(rows))
                    rest = '"%s"%s' % (at[0], " %d" % at[1] if at[1] > 1 else "") if at else "%d,%d" % (x0, y0)
                    if not at:
                        out["shapes"] = [shape]          # a bare place on the glass is this shape's only
                else:
                    word, rest = "drag", "%d,%d %d,%d" % (x0, y0, x1, y1)
                    out["shapes"] = [shape]
            elif word == "in" and rest in NAMES:
                word, rest = "key", NAMES[rest]
            elif word == "in" and len(rest) == 2 and 33 <= int(rest, 16) < 127:
                word, rest = "key", chr(int(rest, 16))
            out["steps"].append((frame, word, rest, 0))
            act(st, word, rest) if word not in ("see", "look") else None
    if not out["steps"] or out["steps"][-1][1] != "look":
        out["steps"].append((end + 10, "look", "", 0))
    return out
