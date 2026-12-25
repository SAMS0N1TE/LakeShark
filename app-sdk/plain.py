"""What the compiler, the linker or the packer refused, in one sentence with the way out.

A first app fails in a handful of ways, and each of them used to come out as something like
"missing/duplicate .lap_app" on line 1. These are looked for only after a build has failed, so nothing here can
stop an app that builds; notes() are warnings for an app that did build and will still not do what it should.

Answers are lines in the compiler's own form, file:line:col: error: words, so Studio, VS Code and lsdk show them
at their place.
"""
import json
import re
import subprocess
from pathlib import Path

import condload

FIELDS = {"id": 31, "name": 15, "sub": 31, "version": 15, "author": 23}        # what fits, in bytes
APP_BYTES = 4 * 1024 * 1024
DIAG = re.compile(r"^(?P<file>(?:[A-Za-z]:)?[^:\n]+?):(?P<line>\d+):(?P<col>\d+): (?:fatal )?error: (?P<msg>.*)$")


def line(path, n, words, col=1, kind="error"):
    return "%s:%d:%d: %s: %s\n" % (path, n, col, kind, words)


def read(path):
    return Path(path).read_text(encoding="utf-8", errors="replace")


def at(text, pos):
    """Line and column of a place in a text."""
    return text.count("\n", 0, pos) + 1, pos - (text.rfind("\n", 0, pos) + 1) + 1


def ending(source):
    """The LAP_APP line that would do for this app."""
    app = source.parent.parent if source.parent.name == "src" else source.parent
    name = re.sub(r"[^a-z0-9]+", "_", app.name.lower()).strip("_")[:15] or "demo"
    return 'LAP_APP(.id = "%s", .name = "%s", .version = "0.1", .draw = draw);' % (name, name.replace("_", " ").upper())


def size(n):
    return "%.1f MB" % (n / 1048576) if n >= 1048576 else "%d KB" % round(n / 1024)


def blocks(sources):
    """[(file, text without comments, begin, end)] of every LAP_APP(...) in the app."""
    out = []
    for f in sources:
        text = condload._clean(read(f))
        for m in re.finditer(r"(?m)^[ \t]*(?:const[ \t]+)?(LAP_APP)\s*\(", text):
            depth, end = 0, len(text)
            for t in condload.TOKEN.finditer(text, m.end() - 1):
                depth += (t[0] == "(") - (t[0] == ")")
                if not depth:
                    end = t.end()
                    break
            out.append((f, text, m.start(1), end))
    return out


def field(block, name):
    """(value, line, col) of .name = "..." in a LAP_APP; value None when it is not there or no plain string."""
    f, text, begin, end = block
    m = re.compile(r'\.%s\s*=\s*(?:"((?:[^"\\\n]|\\.)*)"(?=\s*[,)]))?' % name).search(text, begin, end)
    return (m[1], *at(text, m.start())) if m else (None, *at(text, begin))


def no_app(sources):
    """No LAP_APP, or more than one."""
    found = blocks(sources)
    if len(found) > 1:
        (f, t, b, _), (f2, t2, b2, _) = found[:2]
        first = "line %d" % at(t, b)[0] if f == f2 else "%s too" % f.name
        return line(f2, at(t2, b2)[0], "one folder is one app, and there is a LAP_APP in %s. Give the second app a folder of its own" % first, at(t2, b2)[1])
    if found:
        return ""
    for f in sources:
        text = condload._clean(read(f))
        m = re.search(r"(?m)^[ \t]*(?:\w+[ \t]+)+(main|setup|loop|app_main)\s*\(", text)
        if m:
            return line(f, at(text, m.start(1))[0], "the board does not call %s(). It calls draw() about 25 times a second: put what is to be seen there, "
                        "and end the file with %s" % (m[1], ending(f)), at(text, m.start(1))[1])
    last = max(1, len(read(sources[0]).rstrip().splitlines()))
    return line(sources[0], last, "nothing says what the app is called and what draws it. End the file with " + ending(sources[0]))


def manifest(sources):
    """A field of LAP_APP the board cannot take."""
    found = blocks(sources)
    if not found:
        return ""
    b, out = found[0], ""
    for name, most in FIELDS.items():
        value, n, col = field(b, name)
        there = re.compile(r"\.%s\s*=" % name).search(b[1], b[2], b[3])
        if not there and name in ("id", "name") or value == "" and name in ("id", "name"):
            out += line(b[0], n, "LAP_APP needs a .%s, %s" % (name, 'small letters and digits: .id = "demo"' if name == "id" else 'the word on its tile: .name = "DEMO"'), col)
        elif value is not None and len(value.encode()) > most:
            out += line(b[0], n, ".%s is %d characters long and %d fit" % (name, len(value.encode()), most), col)
        elif value is not None and name == "id" and (not re.fullmatch(r"[a-z0-9_.-]+", value) or value in (".", "..")):
            better = re.sub(r"[^a-z0-9.-]+", "_", value.lower()).strip("_.") or "demo"
            out += line(b[0], n, '.id = "%s" cannot be an id: it takes small letters, digits, _ . and -. "%s" would do' % (value, better), col)
    return out


def icon_art(sources):
    """A row of .icon_art that is too long or not plain ASCII."""
    for f, text, begin, end in blocks(sources):
        m = re.compile(r"\.icon_art\s*=\s*\{(.*?)\}\s*[,)]", re.S).search(text, begin, end)
        for i, r in enumerate(re.finditer(r'"((?:[^"\\\n]|\\.)*)"', m[1]) if m else ()):
            row = re.sub(r"\\(.)", r"\1", r[1])
            where = at(text, m.start(1) + r.start())
            odd = next((c for c in row if not 32 <= ord(c) <= 126), None)
            if odd:
                return line(f, where[0], "row %d of .icon_art holds '%s'. Only plain ASCII characters go there, LAP_ICON_PX has the colours" % (i + 1, odd), where[1])
            if len(row) > 10:
                return line(f, where[0], "row %d of .icon_art is %d characters long and 10 fit" % (i + 1, len(row)), where[1])
    return ""


def own_json(directory, error):
    """app.json that is not JSON."""
    return line(Path(directory) / "app.json", error.lineno, "app.json cannot be read from here on: %s" % error.msg, error.colno)


def json_value(directory, key, words):
    """A value of app.json that nothing knows."""
    text = read(Path(directory) / "app.json")
    m = re.search(r'"%s"\s*:' % re.escape(key), text)
    return line(Path(directory) / "app.json", at(text, m.start())[0] if m else 1, words)


def too_big(relink, tool, sources, words):
    """The app is too large for `words`: name its largest piece. relink(): the path of the app with its names still in it, or None."""
    path = relink()
    if path:
        r = subprocess.run([str(tool), "--print-size", "--size-sort", str(path)], capture_output=True, text=True, errors="replace")
        rows = [x.split() for x in r.stdout.splitlines()]
        rows = [(int(x[1], 16), re.sub(r"\.\d+$", "", x[3])) for x in rows if len(x) == 4]
        if rows:
            n, name = rows[-1]
            for f in sources:
                text = condload._clean(read(f))
                m = re.search(r"\b%s\b" % re.escape(name), text)
                if m:
                    return line(f, at(text, m.start())[0], "%s. The largest piece is %s with %s: make it smaller, or keep it on the SD card and read what is needed with lap_sd_read"
                                % (words, name, size(n)), at(text, m.start())[1])
    return line(sources[0], 1, words)


def where_declared(root, name):
    """The SDK header that has a call, or None."""
    rx = re.compile(r"(?m)^(?!\s*(?:/?\*|//|#)).*\b%s\s*\(" % re.escape(name))
    for f in [*sorted((root / "include").glob("*.h")), *sorted((root / "lib").glob("*.h"))]:
        if not f.stem.endswith("_private") and name in (text := read(f)) and rx.search(re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m[0]), text, flags=re.S)):
            return f.name
    return None


def compiler(root, directory, sources, said, instead):
    """What gcc printed, with the way out where it leaves a beginner alone. The text to show instead, or `said`."""
    if "multiple definition of `lap_" in said:
        two = no_app(sources)
        if two:
            return two
    out, need = [], {}                                          # need: file -> header it forgot
    for raw in said.splitlines():
        m = DIAG.match(raw)
        if not m:
            out.append((None, raw))
            continue
        f, msg = m["file"], m["msg"]
        call = re.match(r"implicit declaration of function '(\w+)'(; did you mean .*?\?)?", msg)
        header = re.match(r"(\S+): No such file or directory", msg)
        if call:
            has = where_declared(root, call[1])
            better = instead(call[1])
            if has:
                need.setdefault((f, has), m)
                continue
            if better:
                raw = line(f, int(m["line"]), "%s is not there for apps. Use %s" % (call[1], better), int(m["col"])).rstrip()
        elif header:
            known = header[1].startswith(("Arduino", "freertos", "esp_", "driver/", "Wire", "SPI", "M5"))
            raw = line(f, int(m["line"]), "there is no %s for apps%s" % (header[1], ". Everything the board offers is in lakeshark_app.h, lakeshark_ui.h and lap3d.h" if known
                       else ": put it beside the app's .c files. The SDK's own are listed in docs/LIBRARIES.md"), int(m["col"])).rstrip()
        out.append((f, raw))
    first = []
    for (f, header), m in need.items():
        first.append(line(f, int(m["line"]), 'add #include "%s" at the top of this file: %s is declared there'
                          % (header, re.search(r"'(\w+)'", m["msg"])[1]), int(m["col"])).rstrip())
    blind = {f for (f, header) in need if header == "lakeshark_app.h"}     # what follows from it is no news
    return "\n".join(first + [raw for f, raw in out if f not in blind and not (blind and f is None)]) + "\n"


def permissions(root):
    """{"LAP_CAP_RADIO_RX": 2, ...} as the header has them."""
    return {n: int(v) for n, v in re.findall(r"#define (LAP_CAP_\w+) (\d+)u", read(root / "include/lakeshark_app.h"))}


def notes(sources, wants, manifest_, icon, policy, caps):
    """Warnings for an app that builds. wants: its calls to the firmware; icon: the raw rows of LAP_ICON_PX or None;
    policy: a call's permission by name; caps: permissions()."""
    found, out = blocks(sources), ""
    b = found[0] if len(found) == 1 else None
    if b and re.match(r"LAP_APP\s*\(\s*\.", b[1][b[2]:b[2] + 80]) and not re.compile(r"\.draw\s*=").search(b[1], b[2], b[3]):
        out += line(b[0], at(b[1], b[2])[0], "LAP_APP has no .draw, so the app's screen stays black", at(b[1], b[2])[1], "warning")
    if b:
        for cap, bit in caps.items():
            calls = sorted(n for n in wants if cap in (policy(n) or "").split(" | "))
            if calls and not manifest_["flags"] & bit:
                f, n, col = call_site(sources, calls)
                name = f[1]
                out += line(f[0], n, "the board refuses %s to this app: add .flags = %s to LAP_APP" % (name, cap) if ".flags" not in b[1][b[2]:b[3]] else
                            "the board refuses %s to this app: add | %s to .flags in LAP_APP" % (name, cap), col, "warning")
    if icon is not None:
        f, text, begin = next(((f, t, m.start()) for f in sources for t in [condload._clean(read(f))] for m in re.finditer(r"(?m)^[ \t]*LAP_ICON_PX\s*\(", t)), (sources[0], "", 0))
        for y, r in enumerate(icon):
            row = r.split(b"\0")[0].decode("latin1")
            odd = next((c for c in row if c not in "0123456789abcdefABCDEF. "), None)
            words = None
            if odd:
                words = "row %d of LAP_ICON_PX holds '%s', and the tile stays without its picture: a dot is 0 to 9, a to f, or . for clear" % (y + 1, odd)
            elif len(row) != 20:
                words = "LAP_ICON_PX has %d rows and a tile 18: the rest stays clear" % y if not row and not any(x.strip(b"\0") for x in icon[y:]) else \
                        "row %d of LAP_ICON_PX is %s characters long, a tile has 20 dots" % (y + 1, "more than 20" if len(r) > 20 and r[20] else len(row))
            if words:
                out += line(f, at(text, begin)[0], words, 1, "warning")
                break
    return out


def call_site(sources, names):
    """((file, name), line, col) of the first of these calls the app's own text makes; its first file and name when a library makes it."""
    for f in sources:
        text = condload._clean(read(f))
        m = re.search(r"\b(%s)\s*\(" % "|".join(map(re.escape, names)), text)
        if m:
            return (f, m[1]), *at(text, m.start())
    return (sources[0], names[0]), 1, 1
