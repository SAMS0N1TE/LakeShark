"""Does every app of ours build for the board? Run before anything goes to the store; catalog.py does it
for the apps it is about to sign, and signs none when one fails.

    python app-sdk/tools/all_apps.py [APP | lap_X ...] [--jobs N] [--json FILE]

Every folder of app-sdk/apps (or the ones named) is built with this SDK into a temporary folder. One line each, faults
on top, then by the stack left: size, the stack its deepest way takes and leaves, the lowest API it runs on, and why
not. Then the libraries of app-sdk/lib, each in a small app of its own that holds every function its header names: one
no app uses yet can be broken without anybody seeing it. The end code is 1 when an app or a library does not build.
On a PC with a build queue, start it through the queue.
"""
import argparse
import concurrent.futures
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lap  # noqa: E402
import lsdk  # noqa: E402
import stackuse  # noqa: E402


def one(app, tmp):
    r = {"app": app.name, "ok": False, "size": 0, "api": "", "way": "", "stack": 0, "left": None, "why": "", "not_counted": []}
    try:
        res = lsdk.build(app, Path(tmp) / (app.name + ".lap"))
    except (Exception, SystemExit) as e:                 # one broken folder must not hide the others
        r["why"] = "%s: %s" % (type(e).__name__, e)
        return r
    r["ok"], r["size"] = res.ok, res.size
    if res.manifest:
        r["api"] = "%d.%d" % (res.manifest["api_major"], res.manifest["api_minor"])
    if res.stack:
        uses, r["not_counted"] = res.stack
        if uses:
            r["way"], r["stack"], r["left"] = uses[0].kind, uses[0].bytes, uses[0].left
    if not res.ok:
        p = next((p for p in res.problems if p["severity"] == "error"), None)
        r["why"] = "%s:%d: %s" % (Path(p["file"]).name, p["line"], p["message"]) if p else res.output.strip()[-300:]
    elif r["left"] is None:
        r["ok"], r["why"] = False, "its stack could not be counted"
    elif r["left"] < stackuse.NEAR:
        r["why"] = "little stack left"
    return r


def functions(header):
    """The functions a library header names, as the board's compiler reads them; ValueError with its words when it cannot."""
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "a.c"
        src.write_text(LIB_HEAD % header.as_posix(), encoding="utf-8")
        r = subprocess.run([str(lap.compiler()), *lap.CFLAGS, "-I" + str(SDK / "include"), "-I" + str(header.parent), "-aux-info", str(Path(tmp) / "list"),
                            "-c", str(src), "-o", str(Path(tmp) / "a.o")], capture_output=True, text=True, errors="replace")
        if r.returncode:
            raise ValueError(next((l for l in r.stderr.splitlines() if "error:" in l), r.stderr.strip()[-200:]))
        said = (Path(tmp) / "list").read_text(encoding="utf-8", errors="replace")
    mine = r"/\*.*[/\\]%s:\d+:\w+ \*/.*?(\w+) \(" % re.escape(header.name)
    return sorted({m[1] for m in (re.match(mine, line) for line in said.splitlines()) if m})


LIB_HEAD = '#include "lakeshark_app.h"\n#include "lakeshark_ui.h"\n#include "%s"\n'
LIB_APP = LIB_HEAD + '''static const void *const volatile EVERY[] = { %s };
static void draw(void) { lap_clear(EVERY[lap_millis() %% (sizeof(EVERY) / sizeof(*EVERY))] != 0); }
LAP_APP(.id = "library", .name = "LIBRARY", .sub = "test", .version = "0.1", .draw = draw);
'''


def library(header, tmp):
    """The row of one library."""
    try:
        names = functions(header)
        app = Path(tmp) / header.stem
        app.mkdir()
        (app / "main.c").write_text(LIB_APP % (header.as_posix(), ", ".join("(const void *)" + n for n in names) or "0"), encoding="utf-8")
        r = one(app, tmp)
        r["why"] = r["why"] or "%d functions" % len(names)
    except ValueError as e:
        r = {"app": header.stem, "ok": False, "size": 0, "api": "", "way": "", "stack": 0, "left": None, "why": str(e), "not_counted": []}
    r["way"], r["stack"], r["left"] = "library", 0, None      # it is not called here, only held
    return r


def headers():
    return sorted(h for h in (SDK / "lib").glob("*.h") if "private" not in h.name)


def look(apps, jobs=2, libraries=()):
    """[a row for each folder], faults first, then the least stack left."""
    with tempfile.TemporaryDirectory() as tmp, concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        rows = list(pool.map(lambda d: one(Path(d).resolve(), tmp), apps)) + list(pool.map(lambda h: library(h, tmp), libraries))
    return sorted(rows, key=lambda r: (r["ok"], r["way"] == "library", r["left"] or 0, r["app"]))


def table(rows):
    """Prints it; the names of those that do not build."""
    print("%-18s %-5s %7s %5s %-7s %6s %6s  %s" % ("app", "board", "bytes", "API", "way", "stack", "left", "why"))
    for r in rows:
        print("%-18s %-5s %7s %5s %-7s %6s %6s  %s" % (r["app"], "ok" if r["ok"] else "FAIL", r["size"] or "", r["api"], r["way"],
                                                      r["stack"] or "", "" if r["left"] is None else r["left"], r["why"]))
    bad = [r["app"] for r in rows if not r["ok"]]
    apps = sum(r["way"] != "library" for r in rows)
    print("%d apps%s, %s%s" % (apps, " and %d libraries" % (len(rows) - apps) if apps < len(rows) else "",
                              "all build for the board" if not bad else "%d do not build for the board: " % len(bad), ", ".join(bad)))
    return bad


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("app", nargs="*")
    p.add_argument("--jobs", type=int, default=2)
    p.add_argument("--json")
    a = p.parse_args()
    known = {h.stem: h for h in headers()}
    libraries = [known[n] for n in a.app if n in known] if a.app else headers()
    apps = [SDK / "apps" / n for n in a.app if n not in known] if a.app else sorted(d for d in (SDK / "apps").iterdir() if d.is_dir())
    missing = [d.name for d in apps if not lap.project_sources(d)]
    apps = [d for d in apps if d.name not in missing]
    if a.app and missing:
        raise SystemExit("no such app: " + ", ".join(missing))
    rows = look(apps, a.jobs, libraries)
    bad = table(rows)
    if a.json:
        Path(a.json).write_text(json.dumps(rows, indent=1), encoding="utf-8")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
