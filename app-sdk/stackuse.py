"""How much of the stack an app takes, counted when it is built.

    stack: draw 2.9 KB of 6.3 KB

An app has no stack of its own. draw(), key(), touch(), enter() and leave() run on the board's screen task, which
has 8 KB and is some calls deep already; every lap_ call and every printf runs on it too. Past its end the board
restarts, and nothing on a PC shows it. So the build adds up the deepest way down from each of these: the app's own
frames from the compiler (-fcallgraph-info=su), the board's calls from stack.json (tools/fwstack.py, measured on the
machine code of a release).

Not in the sum, and named when the app has one: a function called through a pointer, one that calls itself, an array
whose size is only known when it runs.
"""
import functools
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent
# Less than this left: a warning. The count itself is within 32 bytes of what a board said; this is for what it cannot
# follow (the board's own calls through pointers too) and for firmware that goes a little deeper than the one measured.
NEAR = 1024
KINDS = ("draw", "key", "touch", "enter", "leave", "tick", "stopped")     # the last two: a service's
DECIMAL = re.compile(r"%[-+ #0']*(?:\d+|\*)?(?:\.(?:\d+|\*)?)?l?[aAeEfFgG]")
STRING = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


@functools.lru_cache(1)
def board():
    return json.loads((ROOT / "stack.json").read_text(encoding="utf-8"))


def room(kind):
    """What is left of the stack when the board calls this function of an app."""
    b = board()
    return b["stack"] - b["system"] - b["entry"].get(kind, b["entry"]["tick"])


def kb(n):
    return "%d B" % n if n < 1000 else "%.1f KB" % (n / 1024)


class Use:
    """One entry: kind, name of the function, bytes, chain [(function, bytes, file, line)]."""

    def __init__(self, kind, name, n, chain):
        self.kind, self.name, self.bytes, self.chain, self.room = kind, name, n, chain, room(kind)

    @property
    def left(self):
        return self.room - self.bytes

    @property
    def heaviest(self):
        own = [c for c in self.chain if c[2]]
        return max(own, key=lambda c: c[1]) if own else self.chain[0]

    def words(self):
        return "%s %s of %s" % (self.kind, kb(self.bytes), kb(self.room))


class Graph:
    def __init__(self):
        self.nodes, self.calls, self.mine, self.weak, self.texts, self.app_decimals = {}, {}, set(), {}, {}, False

    def _decimals(self, where):
        """Does the printf at file:line:col print a decimal? Unknown is yes, if the app has such a format at all."""
        m = re.match(r"(.*):(\d+):(\d+)$", where or "")
        if m:
            f = m[1]
            if f not in self.texts:
                try:
                    self.texts[f] = Path(f).read_text(encoding="utf-8", errors="replace").split("\n")
                except OSError:
                    self.texts[f] = []
            lines = self.texts[f][int(m[2]) - 1:int(m[2]) + 40]
            if lines:
                text, depth, i, end = "\n".join([lines[0][int(m[3]) - 1:], *lines[1:]]), 0, 0, None
                for t in re.finditer(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|[()]', text):
                    depth += (t[0] == "(") - (t[0] == ")")
                    if t[0] == ")" and depth <= 0:
                        end = t.end()
                        break
                said = STRING.findall(text[:end]) if end and re.match(r"\w*printf\b", text) else []
                if said:
                    return any(DECIMAL.search(s.replace("%%", "")) for s in said)
        return self.app_decimals

    def read(self, text, unit, own):
        """One .ci file. Statics carry their file: one name, one function."""
        def key(title):
            title = title.removesuffix(".localalias")
            return unit + ":" + title.rsplit(":", 1)[-1] if ":" in title else title
        # The label is name, place and size with \n between, and a Windows path can have one too (apps\notices).
        for m in re.finditer(r'node: \{ title: "([^"]+)" label: "[^"]*?\\n([^"]*):(\d+):\d+\\n(\d+) bytes \(([^)"]*)\)', text):
            self.nodes[key(m[1])] = (int(m[4]), m[2], int(m[3]), m[5] == "dynamic")
            if own:
                self.mine.add(key(m[1]))
            elif ":" in m[1]:                 # weak ones (lib/lap_c.c) carry their file like statics
                self.weak.setdefault(m[1].rsplit(":", 1)[-1], key(m[1]))
        for m in re.finditer(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"(?: label: "([^"]*)")?', text):
            self.calls.setdefault(key(m[1]), []).append((key(m[2]), m[3]))

    def under(self, f, memo, on, notes):
        if f in memo:
            notes |= memo[f][2]
            return memo[f][:2]
        if f in on:
            notes.add(("recursion", f))
            return 0, []
        size, path, line, sized = self.nodes[f]
        best, chain, mine = 0, [], set()
        if sized:
            mine.add(("sized", f))
        b = board()
        for to, where in self.calls.get(f, ()):
            if to == "__indirect_call":
                mine.add(("pointer", f))
                continue
            if to not in self.nodes and to not in b["calls"]:
                to = self.weak.get(to, to)
            if to in self.nodes:
                n, c = self.under(to, memo, on | {f}, mine)
            else:
                name = next((x for x in (to, "__wrap_" + to) if x in b["calls"]), None)
                if not name:
                    if not to.startswith("__"):        # the compiler's own helpers are a few bytes
                        mine.add(("new", to))
                    continue
                n = b["calls"][name]
                if name in b["without_decimals"] and not self._decimals(where):
                    n = b["without_decimals"][name]
                c = [(to, n, None, 0)]
            if n > best:
                best, chain = n, c
        out = size + best, [(f.split(":", 1)[-1], size, path, line)] + chain
        if not any(k == "recursion" and x in on for k, x in mine):
            memo[f] = (*out, mine)
        notes |= mine
        return out


def loops(text, unit):
    """The functions of one .ci file that call themselves, directly or through another of the same file."""
    g = Graph()
    g.read(text, unit, False)
    to = {f: {g.weak.get(t, t) for t, _ in g.calls.get(f, ())} for f in g.nodes}

    def reaches(f):
        seen, left = set(), list(to[f])
        while left:
            t = left.pop()
            if t == f:
                return True
            if t in to and t not in seen:
                seen.add(t)
                left += to[t]
        return False
    return sorted(f.split(":", 1)[-1] for f in to if reaches(f))


def _entries(sources):
    """{kind: {function names}} from .draw = draw and the like."""
    out, text = {}, ""
    for s in sources:
        t = re.sub(r'/\*.*?\*/|//[^\n]*', " ", Path(s).read_text(encoding="utf-8", errors="replace"), flags=re.S)
        text += t + "\n"
        for m in re.finditer(r"\.(%s)\s*=\s*&?\s*([A-Za-z_]\w*)" % "|".join(KINDS), t):
            out.setdefault(m[1], set()).add(m[2])
        for m in re.finditer(r"\blap_service_t\b[^;{]*\{\s*&?(\w+)\s*,\s*&?(\w+)", t):       # without field names
            out.setdefault("tick", set()).add(m[1])
            out.setdefault("stopped", set()).add(m[2])
    return out, text


def measure(sources, own, library):
    """([Use, deepest against its room first], [words for what is not counted]).

    own and library: (unit name, text of its .ci file) of the app's sources and the SDK library's.
    """
    g = Graph()
    for unit, text in library:
        g.read(text, "lib/" + unit, False)
    for unit, text in own:
        g.read(text, unit, True)
    named, text = _entries(sources)
    g.app_decimals = any(DECIMAL.search(s.replace("%%", "")) for s in STRING.findall(text))
    uses, notes, memo = [], set(), {}
    for kind, names in named.items():
        for f in g.mine:
            if f.split(":", 1)[-1] in names:
                uses.append(Use(kind, f.split(":", 1)[-1], *g.under(f, memo, frozenset(), notes)))
    if not uses:                                            # no LAP_APP this can read: any of them may be draw
        uses = [Use("draw", f.split(":", 1)[-1], *g.under(f, memo, frozenset(), notes)) for f in g.mine]
    uses.sort(key=lambda u: u.left)
    reached = set(memo)
    short = lambda f: f.split(":", 1)[-1].split(".")[0]
    said = []
    for what, words in (("recursion", "%s calls itself"), ("pointer", "%s calls through a pointer"), ("sized", "%s has an array sized as it runs"),
                        ("new", "%s, newer than the count")):
        names = sorted({short(f) for k, f in notes if k == what})
        if names:
            said.append(words % ", ".join(names[:4]) + (" and %d more" % (len(names) - 4) if len(names) > 4 else ""))
    # Handed to the board or to another function as a pointer: how deep it starts is not known. Named when it is large.
    for f in sorted(g.mine - reached):
        name = short(f)
        if "." in f.split(":", 1)[-1] or not re.search(r"\b%s\b(?!\s*\()" % re.escape(name), text):
            continue
        n = g.under(f, memo, frozenset(), set())[0]
        if n * 2 >= room("draw"):
            said.append("%s, called back, takes %s" % (name, kb(n)))
    return uses, said


def report(uses, said):
    """(level, words, file, line): one line, "draw 2.9 KB of 6.3 KB"; ok, warn or bad."""
    if not uses:
        return "warn", "stack: not counted, no function of this app was found", None, 1
    u = uses[0]
    words = "stack: " + u.words()
    level = "bad" if u.left < 0 else "warn" if u.left < NEAR else "ok"
    if level != "ok":
        words += " (%s)" % " > ".join("%s %d" % c[:2] for c in u.chain if c[1])
        if u.heaviest[2] and u.heaviest[1] >= 128:
            words += ". %s() alone takes %s: big buffers are statics or malloc" % (u.heaviest[0], kb(u.heaviest[1]))
    if level == "bad":
        words = words.replace("stack: ", "stack overflow by %d B, the board would restart: " % -u.left, 1)
    if said:
        words += ". Not counted: " + "; ".join(said)
    return level, words, u.heaviest[2], u.heaviest[3]
