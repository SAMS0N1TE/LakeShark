"""The app as a DLL for the simulator (Windows).

lssim exports the app API; an app is compiled on its own against it and loaded
at run time. Only the files that changed are compiled again, so a save is on
the simulated screen in about a second, and each build is a new
build/live/app-N.dll: the running one is in use, and simhot.py needs both.

The SDK's own app-sdk/lib is compiled once per compiler and kept.
"""
import concurrent.futures
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess

import condload
import lap

FLAGS = ["-std=gnu11", "-O1", "-g", "-fno-optimize-sibling-calls", "-fno-inline", "-Wall", "-Wextra"]
JOBS = max(1, min(4, int(os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or 4)))


def folder(app):
    return Path(app) / "build" / "live"


def dlls(app):
    """The app's DLLs, oldest first."""
    found = [(int(m[1]), p) for p in folder(app).glob("app-*.dll") for m in [re.fullmatch(r"app-(\d+)\.dll", p.name)] if m]
    return [p for _, p in sorted(found)]


def newest(app):
    all_ = dlls(app)
    return all_[-1] if all_ else None


def _env(cc):
    env = dict(os.environ, PATH=str(cc.parent) + os.pathsep + os.environ.get("PATH", ""))
    # Ignore host GCC configuration inherited from unrelated developer installs.
    for key in ("GCC_EXEC_PREFIX", "COMPILER_PATH", "LIBRARY_PATH", "CPATH", "C_INCLUDE_PATH"):
        env.pop(key, None)
    return env


def _run(cmd, env):
    r = subprocess.run([str(c) for c in cmd], env=env, capture_output=True, text=True, errors="replace",
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    return r.returncode, r.stdout + r.stderr


def _deps(d):
    try:
        text = d.read_text(encoding="utf-8", errors="replace").replace("\\\n", " ").replace("\\\r\n", " ")
    except OSError:
        return None
    text = text.split(": ", 1)[-1]
    return [w.replace("\\ ", " ") for w in re.findall(r"(?:\\ |\S)+", text)]


def _fresh(obj, stamp):
    """obj was made with this command line from files that have not changed since."""
    try:
        if obj.with_suffix(".cmd").read_text(encoding="utf-8") != stamp:
            return False
        at = obj.stat().st_mtime_ns
        deps = _deps(obj.with_suffix(".d"))
        return deps is not None and all(Path(p).stat().st_mtime_ns <= at for p in deps)
    except OSError:
        return False


def _compile(cc, env, args, jobs):
    """jobs: [(source, object)]. (ok, text) with every file's messages, unchanged files' too."""
    def one(job):
        src, obj = job
        stamp = "\n".join([str(cc), *map(str, args), str(src)])
        said = obj.with_suffix(".txt")
        if _fresh(obj, stamp):
            return 0, said.read_text(encoding="utf-8") if said.is_file() else "", False
        obj.parent.mkdir(parents=True, exist_ok=True)
        # The messages of the last good object are no use once this fails.
        obj.with_suffix(".cmd").unlink(missing_ok=True)
        rc, text = _run([cc, *args, "-MMD", "-MF", obj.with_suffix(".d"), "-c", src, "-o", obj], env)
        if not rc:
            said.write_text(text, encoding="utf-8")
            obj.with_suffix(".cmd").write_text(stamp, encoding="utf-8")
        return rc, text, True
    with concurrent.futures.ThreadPoolExecutor(JOBS) as pool:
        got = list(pool.map(one, jobs))
    return all(not g[0] for g in got), "".join(g[1] for g in got), any(g[2] for g in got)


def _library(sdk, cc, env, cache, say):
    """app-sdk/lib as an archive, kept until its sources, the headers or the compiler change."""
    files = sorted((sdk / "lib").glob("*.[ch]")) + sorted((sdk / "include").glob("*.h")) + [sdk / "tools" / "sim_alloc.h"]
    h = hashlib.sha256((str(cc) + " ".join(FLAGS) + str(cc.stat().st_mtime_ns)).encode())
    for f in files:
        h.update(f.name.encode() + f.read_bytes())
    home = cache / ("lib-" + h.hexdigest()[:16])
    out = home / "liblapkit.a"
    if out.is_file():
        return out, ""
    say("compiling the SDK library once")
    for old in cache.glob("lib-*"):
        shutil.rmtree(old, ignore_errors=True)
    objs = [(s, home / (s.stem + ".o")) for s in files if s.suffix == ".c"]
    ok, text, _ = _compile(cc, env, [*FLAGS, "-include", sdk / "tools" / "sim_alloc.h", "-I", sdk / "include", "-I", sdk / "lib"], objs)
    if ok:
        rc, more = _run([cc.with_name("ar.exe" if os.name == "nt" else "ar"), "rcs", out, *[o for _, o in objs]], env)
        text += more
        ok = not rc
    return (out if ok else None), text


def build(sdk, app, cc, implib, cache, say=print):
    """(ok, compiler output, dll, whether anything was new)."""
    app, cc = Path(app), Path(cc)
    env = _env(cc)
    live = folder(app)
    live.mkdir(parents=True, exist_ok=True)
    said = condload.app_problems(sdk, app, lap.project_sources(app))
    if said:                                            # the board would crash where this simulator may not
        return False, said, None, False
    kit, text = _library(sdk, cc, env, cache, say)
    if not kit:
        return False, text, None, False
    args = [*FLAGS, "-include", sdk / "tools" / "sim_alloc.h", "-I", sdk / "include", "-I", sdk / "lib", "-I", app]
    jobs = [(s, live / "obj" / (re.sub(r"[^A-Za-z0-9_.-]", "_", s.relative_to(app).as_posix()) + ".o"))
            for s in lap.project_sources(app)]
    ok, text, new = _compile(cc, env, args, jobs)
    if not ok:
        return False, text, None, new
    last = newest(app)
    want = "\n".join(str(o) for _, o in jobs) + "\n%s\n%s" % (kit, implib)
    linked = live / "linked.txt"
    if last and not new and linked.is_file() and linked.read_text(encoding="utf-8") == want \
            and last.stat().st_mtime_ns >= max(p.stat().st_mtime_ns for p in [implib, kit, *[o for _, o in jobs]]):
        return True, text, last, False
    n = int(last.stem.split("-")[1]) + 1 if last else 1
    out = live / ("app-%d.dll" % n)
    rc, more = _run([cc, "-shared", "-static-libgcc", "-Wl,--export-all-symbols", *[o for _, o in jobs], kit, implib,
                     "-lm", "-o", out], env)
    text += more
    if rc:
        return False, text, None, True
    linked.write_text(want, encoding="utf-8")
    for old in dlls(app)[:-2]:
        try:
            old.unlink()                                # one a running simulator holds stays until next time
        except OSError:
            pass
    return True, text, out, True
