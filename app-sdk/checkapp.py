"""One look at an app before anybody else gets it: does it build, does it fit,
how deep does it go, which boards take it, does it hold on every screen, do its
tests pass, is the store's form filled in. Every row says what was measured.

    lsdk check [APP]          Studio: CHECK (F9)

A row is {"id", "level": ok | warn | bad, "title", "text", "path", "line", "fix"};
"fix" names something Studio and `lsdk check --fix` can do themselves.
"""
import concurrent.futures
import functools
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import apidoc
import lap
import lsdk
import lsstore
import simtest

STACK = 12 * 1024                 # the app worker's (components/apps/tui/ls_lap.c worker_stack)
MEMORY = 4 * 1024 * 1024          # LS_LAP_MAX_MEMORY
FILE = lap.MAX_BYTES


def row(id, level, title, text, path=None, line=None, fix=None, part=None, of=None):
    out = {"id": id, "level": level, "title": title, "text": text}
    if path:
        out.update(path=path, line=line or 1)
    if fix:
        out["fix"] = fix
    if of:
        out.update(part=part, of=of)              # a gauge
    return out


def kb(n):
    return "%d B" % n if n < 1024 else "%.1f KB" % (n / 1024) if n < 10240 else "%d KB" % round(n / 1024)


# ------------------------------------------------------------------ the stack

def _graph(app):
    """({function: (frame, file, line, dynamic)}, {function: {called}}, {the app's own}) of the app and the SDK library, from the board's compiler."""
    app, cc = Path(app), lap.compiler()
    nodes, calls, mine = {}, {}, set()

    def read(text, unit, own):
        def key(title):                                  # statics carry their file: one name, one function
            return unit + ":" + title.rsplit(":", 1)[-1] if ":" in title else title
        for m in re.finditer(r'node: \{ title: "([^"]+)" label: "([^"]*)"', text):
            f = m[2].split(r"\n")
            if len(f) < 3 or not re.match(r"\d+ bytes", f[2]):
                continue
            where = re.match(r"(.*):(\d+):\d+$", f[1])
            nodes[key(m[1])] = (int(f[2].split()[0]), where[1], int(where[2]), "dynamic" in f[2] and "bounded" not in f[2])
            if own:
                mine.add(key(m[1]))
        for m in re.finditer(r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"', text):
            calls.setdefault(key(m[1]), set()).add(key(m[2]))

    for obj in lap.library(cc):
        read(obj.with_suffix(".ci").read_text(encoding="utf-8", errors="replace"), obj.stem, False)
    sources = lap.project_sources(app)
    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ThreadPoolExecutor(3) as pool:
        def one(job):
            i, src = job
            obj = Path(tmp) / ("%d.o" % i)
            r = subprocess.run([str(cc), *lap.CFLAGS, "-fcallgraph-info=su", "-w", "-I", str(lap.ROOT / "include"), "-I", str(lap.ROOT / "lib"),
                                "-I", str(app), "-c", str(src), "-o", str(obj)], capture_output=True, text=True, errors="replace",
                               creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            return i, "" if r.returncode else obj.with_suffix(".ci").read_text(encoding="utf-8", errors="replace")
        for i, text in pool.map(one, enumerate(sources)):
            read(text, "%d" % i, True)
    return nodes, calls, mine


def deepest(app):
    """(bytes, [(function, frame, file, line)], recursive function or None, function with a run-time sized frame or None)"""
    nodes, calls, mine = _graph(app)
    best, on, loops = {}, set(), []

    def walk(f):
        if f in best:
            return best[f]
        if f in on:
            loops.append(f)
            return 0, []
        if f not in nodes:
            return 0, []
        on.add(f)
        under = max((walk(c) for c in calls.get(f, ())), key=lambda r: r[0], default=(0, []))
        on.discard(f)
        best[f] = (nodes[f][0] + under[0], [f] + under[1])
        return best[f]
    sys.setrecursionlimit(max(sys.getrecursionlimit(), 10000))
    total, path = max((walk(f) for f in mine), key=lambda r: r[0], default=(0, []))
    name = lambda f: f.split(":", 1)[-1]
    return (total, [(name(f), *nodes[f][:3]) for f in path], next(((name(f), *nodes[f][1:3]) for f in loops if f in mine), None),
            next(((name(f), *n[1:3]) for f, n in nodes.items() if n[3] and f in mine), None))


def rel(app, path):
    try:
        return Path(path).resolve().relative_to(Path(app).resolve()).as_posix()
    except ValueError:
        return None


def check_stack(app):
    total, path, loop, sized = deepest(app)
    if not path:
        return []
    names = " > ".join(p[0] for p in path)
    heavy = max(path, key=lambda p: p[1])
    text = "%s of the %s an app runs on: %s" % (kb(total), kb(STACK), names)
    level = "ok" if total <= STACK / 2 else "warn" if total <= STACK * 2 / 3 else "bad"
    if level != "ok":
        text += ". %s() alone takes %s; the board's own calls need room under it" % (heavy[0], kb(heavy[1]))
    out = [row("stack", level, "STACK", text, rel(app, heavy[2]), heavy[3], part=total, of=STACK)]
    if loop:
        out.append(row("recursion", "warn", "RECURSION", "%s() calls itself: how deep it goes is not known here" % loop[0], rel(app, loop[1]), loop[2]))
    if sized:
        out.append(row("sized", "warn", "ARRAY SIZE", "%s() makes an array whose size is only known when it runs" % sized[0], rel(app, sized[1]), sized[2]))
    return out


# ------------------------------------------------------------------ the API level

def targets():
    """[((major, minor), "LAP_TARGET_API_21")] in order, as the header has them."""
    text = (lap.ROOT / "include" / "lakeshark_app.h").read_text(encoding="utf-8")
    out = [((int(b), int(c)), a) for a, b, c in re.findall(
        r"defined\((LAP_TARGET_API_\d+)\)\s*(?:/\*.*?\*/\s*)?#define LAP_API_MAJOR (\d+)\s*#define LAP_API_MINOR (\d+)", text, re.S)]
    return sorted(set(out))


@functools.lru_cache(1)
def _since():
    return {e["name"]: tuple(int(v) for v in e["since"].split(".")) for e in apidoc.entries() if e.get("since")}


def needed(app):
    """((major, minor), name, path, line) of the newest thing the app uses."""
    since = _since()
    newest = ((1, 0), None, None, None)
    for f in sorted([*Path(app).glob("*.[ch]"), *(Path(app) / "src").rglob("*.[ch]")]):
        text = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:[^"\\\n]|\\.)*"', lambda m: re.sub(r"[^\n]", " ", m[0]), f.read_text(encoding="utf-8", errors="replace"), flags=re.S)
        for m in re.finditer(r"\b(?:lap|l3|LAP)_\w+", text):
            v = since.get(m[0])
            if v and v > newest[0]:
                newest = (v, m[0], rel(app, f), text.count("\n", 0, m.start()) + 1)
    return newest


def check_api(app, manifest):
    says = (manifest["api_major"], manifest["api_minor"])
    v, name, path, line = needed(app)
    dot = lambda t: "%d.%d" % t
    if says <= max(v, (1, 3)):
        return [row("api", "ok", "API", "%s, and it uses %s" % (dot(says), "nothing newer" if not name else "%s from %s" % (name, dot(v))), path, line)]
    for level, macro in targets():                      # the lowest that still compiles: types and constants have no release of their own
        if level < v or level >= says:
            continue
        with tempfile.TemporaryDirectory() as tmp:
            ok = all(not subprocess.run([str(lap.compiler()), "-march=rv32imafc_zicsr_zifencei", "-mabi=ilp32f", "-fsyntax-only", "-w", "-D" + macro,
                                         "-Werror=implicit-function-declaration", "-I", str(lap.ROOT / "include"), "-I", str(lap.ROOT / "lib"), "-I", str(app), str(s)],
                                        capture_output=True, cwd=tmp, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)).returncode
                     for s in lap.project_sources(app))
        if ok:
            return [row("api", "warn", "API", "it asks for %s and needs only %s: boards that have not been updated would take it too" % (dot(says), dot(level)),
                        path, line, "target:" + macro)]
    return [row("api", "ok", "API", dot(says) + (", for %s" % name if name else ""), path, line)]


# ------------------------------------------------------------------ the screens

def check_shape(app, shape, no_radio=False):
    """The app's first seconds on one screen: does it stand, and does everything on it fit."""
    out, label = [], {"tall": "TALL", "wide": "SIDEWAYS", "square": "SQUARE"}[shape] + (", no radio" if no_radio else "")
    with simtest.Stage(app, shape, no_radio) as st:
        st.run(50)
        cut = {}
        if not st.fault:
            for path, line, over, words in st.cut_off():
                if (path, line) not in cut or cut[path, line][0] < over:
                    cut[path, line] = (over, words)
        if not st.fault:
            st.run(1)
        if st.fault:
            f = st.fault
            at = f["stack"][0] if f["stack"] else {"path": None, "line": None}
            return [row("screen-" + shape, "bad", label, "the app " + f["message"], at["path"], at["line"])]
        for c in st.complaints[:3]:
            out.append(row("contract-" + shape, "warn", label, c.replace("simulator contract: ", "")))
        if not no_radio:
            for (path, line), (over, words) in sorted(cut.items())[:6]:
                out.append(row("cut-" + shape, "warn", label, "words run %d %s past the edge" % (over, "cell" if over == 1 else "cells"), path, line))
    return out or [row("screen-" + shape, "ok", label, "50 frames, everything fits")]


# ------------------------------------------------------------------ all of it

def check(app, say=lambda s: None):
    """Every row, worst first within the order they are looked at."""
    app = lsdk.app_dir(app)
    say("building for the board")
    res = lsdk.build(app)
    if res.error_code:
        raise lsdk.LsdkError(res.error_code)
    if not res.ok:
        p = next((p for p in res.problems if p["severity"] == "error"), {"message": "it does not build", "file": None, "line": 1})
        return [row("build", "bad", "BUILD", p["message"], rel(app, p["file"]) if p["file"] else None, p["line"])]
    rows = []
    warned = [p for p in res.problems if p["severity"] == "warning"]
    e = lap.Elf(Path(res.lap).read_bytes())
    ram = sum(p[5] for p in e.segments)
    rows.append(row("build", "warn" if warned else "ok", "BUILD", "%d compiler %s, the first: %s" % (len(warned), "warning" if len(warned) == 1 else "warnings", warned[0]["message"])
                    if warned else "no warnings", rel(app, warned[0]["file"]) if warned else None, warned[0]["line"] if warned else None))
    rows.append(row("size", "ok" if res.size < FILE * .8 else "warn", "SIZE", "%s of the %s an app file may be" % (kb(res.size), kb(FILE)), part=res.size, of=FILE))
    rows.append(row("memory", "ok" if ram < MEMORY / 2 else "warn", "MEMORY", "%s loaded, before anything it asks for; an app gets 4 MB" % kb(ram), part=ram, of=MEMORY))
    say("the stack and the API level")
    rows += check_stack(app)
    rows += check_api(app, e.manifest)
    say("building for the simulator")
    sim = lsdk.sim_build(app, say=say, quick=True)
    if not sim.ok:
        p = (sim.problems or [{"message": sim.output.strip()[-200:]}])[0]
        rows.append(row("sim", "bad", "SIMULATOR", p["message"], rel(app, p["file"]) if p.get("file") else None, p.get("line")))
    elif lsdk.sim_is_dll():
        say("three screens")
        with concurrent.futures.ThreadPoolExecutor(3) as pool:
            for got in pool.map(lambda a: check_shape(app, *a), [("tall",), ("wide",), ("square",), ("tall", True)]):
                rows += got
        names = simtest.names(app)
        say("its tests")
        for n in names:
            try:
                r = simtest.run(app, n)
            except simtest.TestError as x:
                rows.append(row("test", "bad", "TEST", "%s: %s" % (n, x), "tests/%s.test" % n))
                continue
            bad = next((s for s in r["shapes"] if not s["ok"]), None)
            rows.append(row("test", "bad" if bad else "ok", "TEST", "%s: %s" % (n, "passes on " + ", ".join(s["shape"] for s in r["shapes"]) if not bad
                        else "%s, frame %d: %s" % (bad["shape"], bad["frame"], bad["why"])), "tests/%s.test" % n, bad["line"] if bad else None))
        if not names:
            rows.append(row("test", "warn", "TEST", "none kept: RECORD one in Tests, and every save plays it again"))
    say("the store's rules")
    meta = lsstore.read_meta(app)
    errors, missing = lsstore.check_meta(meta, lsdk.source_id(app))
    _, left, wrong = lsstore.bundle_files(app)
    for x in errors + wrong:
        rows.append(row("store", "bad", "STORE", x, "app.json"))
    if missing:
        rows.append(row("store", "warn", "STORE", "app.json still needs " + ", ".join(missing), "app.json", 1, "form"))
    if left:
        rows.append(row("left", "warn", "STORE", "%s would not be sent (%s)" % (left[0][0], left[0][1]) + (" and %d more" % (len(left) - 1) if len(left) > 1 else "")))
    if not any((app / "media").glob("screen-*")):
        rows.append(row("shots", "warn", "STORE", "no picture of it yet: a card needs one", None, None, "shots"))
    if not (errors or wrong or missing or left):
        rows.append(row("store", "ok", "STORE", "the form is filled in"))
    return rows


def fix(app, what):
    """Do what a row's "fix" names. Words for what was done."""
    app = lsdk.app_dir(app)
    if what.startswith("target:"):
        macro = what[7:]
        if macro not in [m for _, m in targets()]:
            raise ValueError("no such target")
        done = []
        for f in lap.project_sources(app) + sorted(app.glob("*.h")):
            text = f.read_text(encoding="utf-8")
            if "lakeshark_app.h" not in text or re.search(r"#define LAP_TARGET_API_", text):
                continue
            at = re.search(r"^[ \t]*#include", text, re.M).start()
            f.write_text(text[:at] + "#ifndef %s\n#define %s\n#endif\n" % (macro, macro) + text[at:], encoding="utf-8", newline="\n")
            done.append(f.name)
        return "%s in %s" % (macro, ", ".join(done))
    if what == "shots":
        import shutil
        lsdk.sim_build(app, quick=True)
        (app / "media").mkdir(exist_ok=True)
        made = []
        for shape in ("tall", "wide", "square"):
            out = lsdk.sim_frames(app, 60, shape)
            src = out / "last.png"
            if src.is_file():
                shutil.copyfile(src, app / "media" / ("screen-%s.png" % shape))
                made.append("screen-%s.png" % shape)
        if not made:
            raise ValueError("no picture came out (Pillow makes the PNGs)")
        return "media/: " + ", ".join(made)
    raise ValueError("nothing to do for " + what)
