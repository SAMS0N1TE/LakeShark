#!/usr/bin/env python3
"""lsdk: make, build, run and install LakeShark board apps.

    lsdk setup [--get]               what this computer has and lacks for all that
                                     follows; --get downloads the board's compiler
    lsdk new NAME [--template NAME] [--dir DIR]
    lsdk build [APP]                 compile for the board; errors as file:line:col: message
    lsdk sim [APP] [--frames N] [-l] [--script S]
                                     run it in the simulator: live in this terminal,
                                     or N frames as pictures in APP/build/frames
    lsdk test [APP] [NAME ...] [--accept]
                                     play the recorded tests in APP/tests on all
                                     three screen shapes
    lsdk check [APP] [--fix]         size, stack, API level, screens, tests and the
                                     store's rules in one look
    lsdk install [APP|FILE.lap] [--port COMx] [--via auto|bridge|serial] [--open]
                                     put it on the board: through the desktop bridge
                                     when it holds the port, else over USB serial
    lsdk logs [ID] [--all]           the board's console, the app's lines
    lsdk info [APP|FILE.lap|ID] [--board]
    lsdk rm ID [--data]
    lsdk studio [--port 8790] [--no-browser]
                                     LakeShark Studio in the browser, on 127.0.0.1
    lsdk snippets                    rewrite the VS Code snippets from the headers
    lsdk mcp [--workspace DIR]        MCP server over stdio (no network listener)
    lsdk login [--open] | logout | whoami
                                     sign in to the community store with GitHub
                                     (a code to type at github.com/login/device)
    lsdk publish [APP] [--dry-run]   check, build and send it to the community store
    lsdk submissions [PR]            what the store made of what you sent

APP is an app folder (its .c files and app.json); the default is the folder
you are in. Python 3.9+, Espressif's RISC-V toolchain for build; the simulator
needs this repository's bench and a host compiler (see README, "Your first
app in 5 minutes"); install, logs and rm need pyserial.
"""
import argparse
import glob
import itertools
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

SDK = Path(sys._MEIPASS) / "app-sdk" if getattr(sys, "frozen", False) else Path(__file__).resolve().parent
REPO = SDK.parent
BENCH = REPO / "bench"
TEMPLATES = SDK / "templates"
sys.path.insert(0, str(SDK))
import lap  # noqa: E402
import lsstore  # noqa: E402

TEMPLATE_INFO = {                                        # in the order the start page shows them
    "blank": ("A face, one live value, the board's keys and OPTIONS", "tools"),
    "arcade2d": ("Scrolling sprites, tile collision, music and score slots", "games"),
    "radio": ("Spectrum and waterfall on any radio, with RADIO, TUNE and OPTIONS", "radio"),
    "cells": ("Every LTE tower around you, and one to follow with the antenna", "radio"),
    "3d": ("The 3D engine: a lit scene you walk round with a finger", "games"),
    "flight3d": ("Loaded mesh, lap3d flight and held-key/mouse steering", "games"),
    "catch": ("Names whatever is new on the air, with a picture of the whole sitting", "radio"),
    "sky": ("The stars, sun, moon and planes over you, turning as you turn", "tools"),
    "dots": ("A picture in dots: a ball rolling with the motion sensor", "games"),
    "biome": ("RF screensaver with editable particle rules and a live BLE response", "radio"),
    "service": ("A background service watching the decoded timeline", "radio"),
    "web": ("A page the board serves to phones on its network, with the code to scan", "tools"),
    "map": ("The board's offline map, with your own marks on it", "tools"),
}
TEMPLATE_SUB = {"catch": "what is new on the air", "sky": "what stands over you", "biome": "RF screensaver", "arcade2d": "sprites tiles and music", "flight3d": "fly a loaded mesh", "blank": "my first app", "radio": "spectrum on any radio", "dots": "a ball that rolls",
                "3d": "a lit 3d scene", "cells": "LTE towers around you", "service": "watches the decodes",
                "web": "a page for your phone", "map": "marks on the offline map"}      # LAP_APP .sub: 31 at most
ID_RE = re.compile(r"^[a-z0-9_.-]{1,31}$")


class LsdkError(Exception):
    pass


# ------------------------------------------------------------------ host tools

def host_env():
    """The environment for the simulator build: ninja, CMake and a host gcc on
    PATH (this machine keeps them in Espressif's, CMake's and CLion's folders).
    LSDK_HOST_PATH, if set, goes first."""
    env = dict(os.environ)
    add = [p for p in os.environ.get("LSDK_HOST_PATH", "").split(os.pathsep) if p]
    if os.name == "nt":
        want = [("ninja.exe", [r"C:\Espressif\tools\ninja\*"]),
                ("cmake.exe", [r"C:\Espressif\tools\cmake\*\bin", r"C:\Program Files\CMake\bin"]),
                ("gcc.exe", [r"C:\Program Files\JetBrains\CLion*\bin\mingw\bin", r"C:\mingw64\bin",
                             r"C:\msys64\ucrt64\bin"])]
        for exe, pats in want:
            if any(Path(d, exe).exists() for d in add):
                continue
            found = None
            for pat in pats:
                for d in sorted(glob.glob(pat), reverse=True):
                    if Path(d, exe).exists():
                        found = d
                        break
                if found:
                    break
            if found:
                add.append(found)
            elif not shutil.which(exe):
                pass                                  # reported when the build fails
    env["PATH"] = os.pathsep.join(add + [env.get("PATH", "")])
    return env


# -------------------------------------------------------------------- problems

DIAG = re.compile(r"^(?P<file>(?:[A-Za-z]:)?[^:\n]+?):(?P<line>\d+):(?:(?P<col>\d+):)? "
                  r"(?P<sev>fatal error|error|warning|note): (?P<msg>.*)$")
UNDEF = re.compile(r"undefined reference to [`'](?P<sym>[^'`]+)'")


find_symbol = lap.find_symbol


def parse_problems(text, app=None):
    """gcc/ld output -> [{file, line, col, severity, message}] (files absolute)."""
    out, seen = [], set()
    for raw in text.splitlines():
        line = raw.rstrip()
        m = DIAG.match(line)
        if m:
            sev = "error" if m.group("sev") == "fatal error" else m.group("sev")
            f = str(Path(m.group("file")).resolve()) if not m.group("file").startswith("<") else m.group("file")
            p = {"file": f, "line": int(m.group("line")), "col": int(m.group("col") or 1),
                 "severity": sev, "message": m.group("msg").strip()}
        else:
            u = UNDEF.search(line)
            if not u or not app:
                continue
            f, n, c = find_symbol(app, u.group("sym"))
            p = {"file": f, "line": n, "col": c, "severity": "error",
                 "message": lap.missing_text(u.group("sym"), app) if lap.instead(u.group("sym")) else
                            "%s is not in this build (undefined reference)" % u.group("sym")}
        key = (p["file"], p["line"], p["col"], p["message"])
        if key not in seen:
            seen.add(key)
            out.append(p)
    return out


def format_problem(p, base=None):
    f = p["file"]
    try:
        f = _near(f, base)
        if f.startswith(".."):
            f = p["file"]
    except ValueError:
        pass
    return "%s:%d:%d: %s: %s" % (f.replace("\\", "/"), p["line"], p["col"], p["severity"], p["message"])


# --------------------------------------------------------------------- the app

def app_dir(path=None):
    d = Path(path or ".").resolve()
    if d.is_file():
        d = d.parent
    if not d.is_dir():
        raise LsdkError("there is no folder %s" % d)
    if not lap.project_sources(d):
        other = next((f.name for s in ("*.cpp", "*.cc", "*.ino") for f in sorted(d.glob(s))), None)
        if other:
            raise LsdkError("apps are written in C: %s has to become a .c file" % other)
        raise LsdkError("%s has no .c files. Go into the app's folder, or name it: lsdk build FOLDER. lsdk new NAME makes one" % d)
    return d


def source_id(app):
    """The id the app declares in LAP_APP, read from its source."""
    for f in lap.project_sources(app):
        m = re.search(r'LAP_APP\s*\([^;]*?\.id\s*=\s*"([^"]+)"', f.read_text(encoding="utf-8", errors="replace"), re.S)
        if m:
            return m.group(1)
    return None


def lap_path(app):
    return Path(app) / "build" / (Path(app).name + ".lap")


def new_app(name, template="blank", dest=None, author=None):
    """A working starter app in DEST/NAME from a template. Returns its folder."""
    if template not in TEMPLATE_INFO:
        raise LsdkError("no template '%s' (%s)" % (template, ", ".join(TEMPLATE_INFO)))
    app_id = name.lower()
    if not ID_RE.match(app_id) or app_id in (".", ".."):
        better = re.sub(r"[^a-z0-9.-]+", "_", app_id).strip("_.")[:31]
        raise LsdkError("a name is 1-31 of a-z 0-9 _ . - (it becomes the app's id)" + (": %s would do" % better if better else ""))
    folder = Path(dest or ".").resolve() / app_id
    if folder.exists() and any(folder.iterdir()):
        raise LsdkError("%s already exists" % folder)
    title = re.sub(r"[_.-]+", " ", app_id).upper()[:15].strip() or app_id.upper()[:15]
    art = title[:10].center(10)
    author = author or os.environ.get("LSDK_AUTHOR") or _git_name() or "me"
    sub = TEMPLATE_SUB[template]
    category = TEMPLATE_INFO[template][1]
    words = {"@ID@": app_id, "@NAME@": title, "@SUB@": sub,
             "@AUTHOR@": author[:23].replace('"', "'"), "@ART@": art}
    folder.mkdir(parents=True, exist_ok=True)
    for src in sorted((TEMPLATES / template).rglob("*")):
        if src.is_dir():
            continue
        if src.suffix.lower() in ('.png', '.l3m'):
            dst = folder / src.relative_to(TEMPLATES / template)
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(src.read_bytes())
            continue
        text = src.read_text(encoding="utf-8")
        for k, v in words.items():
            text = text.replace(k, v)
        dst = folder / src.relative_to(TEMPLATES / template)
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(text, encoding="utf-8", newline="\n")
    if not (folder / "app.json").exists():                 # schema 2: ready for the store once answered
        lsstore.write_meta(folder, lsstore.new_meta(app_id, category, TEMPLATE_INFO[template][0]))
    if not (folder / "LICENSE").exists():
        (folder / "LICENSE").write_text(lsstore.mit_license(author), encoding="utf-8", newline="\n")
    (folder / ".gitignore").write_text("build/\n", encoding="utf-8", newline="\n")
    vs = folder / ".vscode"
    vs.mkdir(exist_ok=True)
    if getattr(sys, "frozen", False):
        # Do not generate Python tasks pointing into PyInstaller's temporary SDK.
        (vs / "README.txt").write_text("Build and install this app in LakeShark Studio. External SDK tasks require the source SDK and Python.\n", encoding="utf-8")
        return folder
    (vs / "tasks.json").write_text(json.dumps(vscode_tasks(str(SDK / "lsdk.py").replace("\\", "/"), "${workspaceFolder}"),
                                              indent=2) + "\n", encoding="utf-8", newline="\n")
    shutil.copy(SDK / ".vscode" / "lakeshark.code-snippets", vs / "lakeshark.code-snippets")
    (vs / "c_cpp_properties.json").write_text(json.dumps({"version": 4, "configurations": [
        {"name": "LakeShark app", "includePath": ["${workspaceFolder}", str(SDK / "include").replace("\\", "/"), str(SDK / "lib").replace("\\", "/")],
         "defines": ["__riscv"], "cStandard": "gnu17"}]}, indent=2) + "\n", encoding="utf-8", newline="\n")
    return folder


def _git_name():
    if getattr(sys, "frozen", False):
        return ""
    try:
        return subprocess.run(["git", "config", "user.name"], capture_output=True, text=True, timeout=3).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""


def vscode_tasks(lsdk, cwd):
    matcher = {"owner": "lakeshark", "fileLocation": ["autoDetect", cwd],
               "pattern": {"regexp": r"^(.*?):(\d+):(\d+): (error|warning|note): (.*)$",
                           "file": 1, "line": 2, "column": 3, "severity": 4, "message": 5}}
    def task(label, args, group=None, matcher_on=True):
        t = {"label": label, "type": "process", "command": "python", "args": [lsdk] + args,
             "options": {"cwd": cwd}, "problemMatcher": [matcher] if matcher_on else []}
        if group:
            t["group"] = group
        return t
    return {"version": "2.0.0", "tasks": [
        task("lsdk: build", ["build"], {"kind": "build", "isDefault": True}),
        task("lsdk: sim", ["sim"]),
        task("lsdk: sim frames", ["sim", "--frames", "60"]),
        task("lsdk: install", ["install"]),
        task("lsdk: install and open", ["install", "--open"]),
        task("lsdk: logs", ["logs"], matcher_on=False),
        task("lsdk: studio", ["studio"], matcher_on=False),
    ]}


class BuildResult:
    stack = ()                     # what stackuse.measure() found

    def __init__(self, ok, problems, output, lap_file=None, manifest=None, size=0, error_code=None):
        self.ok, self.problems, self.output = ok, problems, output
        self.lap, self.manifest, self.size = lap_file, manifest, size
        self.error_code = error_code

    def to_json(self):
        out = {"ok": self.ok, "problems": self.problems, "output": self.output,
               "lap": str(self.lap) if self.lap else None, "manifest": self.manifest, "size": self.size}
        if self.error_code:
            out["error_code"] = self.error_code
        return out


def build(app, out=None, defines=()):
    """Compile for the board with lap.py. Never raises for the app's own mistakes."""
    app = app_dir(app)
    out = Path(out) if out else lap_path(app)
    log, stack = [], []
    try:
        path = lap.build(app, out, log=log, defines=defines, stack=stack)
    except lap.CompilerMissing as e:
        return BuildResult(False, [{"file": str(next(iter(lap.project_sources(app)), app)), "line": 1, "col": 1,
                                    "severity": "error", "message": str(e)}], str(e), error_code="compiler_missing")
    except lap.CompileError as e:
        res = BuildResult(False, parse_problems(e.output, app) or
                           [{"file": str(next(iter(lap.project_sources(app)))), "line": 1, "col": 1, "severity": "error",
                             "message": "the compiler failed: " + e.output.strip().splitlines()[-1] if e.output.strip() else "the compiler failed"}],
                           e.output)
        res.stack = stack
        return res
    except ValueError as e:
        msg = str(e)
        if isinstance(e, lap.MissingCalls):            # calls the board does not export, all of them
            ps = [dict(zip(("file", "line", "col"), find_symbol(app, name)), severity="error", message=lap.missing_text(name, app))
                  for name in e.names]
        else:
            ps = [{"file": str(lap.project_sources(app)[0]), "line": 1, "col": 1, "severity": "error", "message": "lap: " + msg}]
        return BuildResult(False, ps, "".join(log) + msg + "\n")
    data = Path(path).read_bytes()
    e = lap.Elf(data)
    res = BuildResult(True, parse_problems("".join(log), app), "".join(log), Path(path), e.manifest, len(data))
    res.stack = stack
    return res


# ------------------------------------------------------------------- simulator

def sim_build_dir():
    return Path(os.environ.get("LSDK_SIM_BUILD") or BENCH / "build-lsdk")


def lssim_exe():
    if getattr(sys, "frozen", False):
        return SDK / "sim" / "lssim.exe"
    return sim_build_dir() / ("lssim.exe" if os.name == "nt" else "lssim")


def sim_is_dll():
    """Windows runs an app as a DLL beside lssim; elsewhere it is compiled into it."""
    return os.name == "nt"


def _which(exe):
    return shutil.which(exe, path=host_env()["PATH"])


def _cmake_build(bdir, env, say):
    """Build lssim, naming how far it is: the first time is a long one."""
    first, at, begun, out = not lssim_exe().exists(), 0.0, time.time(), []
    if first:
        say("building the simulator, once for this SDK: it is the board's whole firmware, made for this PC")
    p = subprocess.Popen(["cmake", "--build", str(bdir), "--target", "lssim"], env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, errors="replace",
                         creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    for line in p.stdout:
        out.append(line)
        m = re.match(r"\[(\d+)/(\d+)\]", line)
        if m and int(m[2]) > 20 and time.time() - at > 5:
            at, done, of = time.time(), int(m[1]), int(m[2])
            left = (at - begun) / done * (of - done)
            say("simulator %d of %d%s" % (done, of, ", about %d min to go" % round(left / 60) if done > 40 and left > 60 else ""))
    p.stdout.close()
    return p.wait(), "".join(out)


def _broken(app, text, probs, what):
    if not any(p["severity"] == "error" for p in probs):
        src = next(iter(lap.project_sources(app)), app)
        probs = probs + [{"file": str(src), "line": 1, "col": 1, "severity": "error",
                          "message": "%s: %s" % (what, (text.strip().splitlines() or ["?"])[-1])}]
    return BuildResult(False, probs, text)


def sim_host(app, say=print):
    """lssim itself, up to date with this checkout. None, or a failed BuildResult."""
    if getattr(sys, "frozen", False):
        return None
    if not (BENCH / "CMakeLists.txt").exists():
        raise LsdkError("the simulator needs the LakeShark repository's bench/ next to app-sdk/")
    env, bdir = host_env(), sim_build_dir()
    for exe in ("cmake", "ninja", "gcc"):
        if not _which(exe):
            raise LsdkError("the simulator needs %s. lsdk setup lists what is missing and how to get it (LSDK_HOST_PATH names a folder it should look in)" % exe)
    cache = bdir / "CMakeCache.txt"
    had = cache.read_text(errors="replace") if cache.exists() else ""
    m = re.search(r"^LAPSIM_EXTRA_APPS:STRING=(.*)$", had, re.M)
    have = [d for d in (m.group(1).split(";") if m else []) if d]
    if sim_is_dll():                                    # one lssim for every app
        want, ready = [], "LSSIM_DYNAMIC_APPS:BOOL=ON" in had and not have
    else:
        want = [d for d in have if Path(d).is_dir() and Path(d).name != app.name] + [app.as_posix()]
        ready = bool(had) and want == have
    if not ready:
        say("configuring the simulator build (%s)" % bdir)
        r = subprocess.run(["cmake", "-G", "Ninja", "-S", str(BENCH), "-B", str(bdir), "-DLS_SANITIZE=OFF",
                            "-DLSSIM_DYNAMIC_APPS=" + ("ON" if sim_is_dll() else "OFF"),
                            "-DLAPSIM_EXTRA_APPS=" + ";".join(want)], env=env, capture_output=True, text=True,
                           errors="replace")
        if r.returncode:
            raise LsdkError("cmake configure failed:\n" + (r.stdout + r.stderr)[-3000:])
    rc, text = _cmake_build(bdir, env, say)
    probs = [p for p in parse_problems(text, app) if p["severity"] == "error" or str(Path(p["file"])).startswith(str(app))]
    if rc:
        return _broken(app, text, probs, "the simulator build failed")
    return None if sim_is_dll() else BuildResult(True, probs, text, lssim_exe())


def sim_build(app, say=print, quick=False):
    """Compile the app for the simulator. quick: lssim is known to be current
    (an edit while it runs), only the app's own files are looked at."""
    app = app_dir(app)
    if not (quick and sim_is_dll() and lssim_exe().exists()):
        host = sim_host(app, say)
        if host:
            return host
    import simapp
    if getattr(sys, "frozen", False):
        import host_toolchain
        cc, implib, cache = host_toolchain.compiler_path(), SDK / "sim" / "liblssim.a", host_toolchain.root() / "applib"
        if not cc.is_file():
            message = "Get the simulator compiler (39 MB) from Studio's Build menu, then run again."
            return BuildResult(False, [{"file": str(app), "line": 1, "col": 1, "severity": "error", "message": message}],
                               message, error_code="host_compiler_missing")
    else:
        cc, implib, cache = _which("gcc"), sim_build_dir() / "liblssim.dll.a", sim_build_dir() / "applib"
    ok, text, dll, _ = simapp.build(SDK, app, cc, implib, cache, say)
    probs = parse_problems(text, app)
    if not ok:
        return _broken(app, text, probs, "the app did not build for the simulator")
    return BuildResult(True, probs, text, dll)


def sim_env(app, script=None, no_radio=False, air=None):
    """air: the recording in APP/air its receiver hears; None the one that is on, False none."""
    env = dict(os.environ) if getattr(sys, "frozen", False) else host_env()
    if sim_is_dll():
        import simapp
        dll = simapp.newest(app)
        if dll:
            env["LAPSIM_DLL"] = str(dll.resolve())
    env["LAPSIM"] = Path(app).name
    # A new board shows miles, feet and F: what an app reads (LAPSIM_UNITS) and what
    # the firmware draws for it, a map's scale say (LSSIM_UNITS). LAPSIM_UNITS=metric is the other choice.
    metric = env.get("LAPSIM_UNITS") == "metric"
    env.update(LAPSIM_UNITS="metric" if metric else "us", LSSIM_UNITS="m" if metric else "ft")
    # Biome apps own the whole glass, just as in the scene editor.
    if (Path(app) / "biome_scene.h").is_file():
        env.setdefault("LSSIM_IMMERSIVE", "1")
    if script:
        env["LAPSIM_SCRIPT"] = script
    if no_radio:                                       # a board with no radio, as a Nano without an SDR
        env["LAPSIM_RADIO"] = "none"
    env.pop("LAPSIM_AIR", None)
    if air is not False:
        import airfile
        spec = airfile.spec(app, air)
        if spec:
            env["LAPSIM_AIR"] = spec
    return env


def simapp_dll(app):
    import simapp
    return simapp.newest(app)


def sim_workdir(app):
    d = Path(app) / "build" / "sim"
    d.mkdir(parents=True, exist_ok=True)
    return d


# Upright boards ship with the HOME, MESH, RADIOS, SET row hidden: its rows are the app's.
SHAPES = {"tall": ["--no-tabs"], "wide": ["-l"], "square": ["--corep4x"]}


def shape_of(landscape):
    """'tall', 'wide' or 'square'; older callers say landscape True or False."""
    if landscape in SHAPES:
        return landscape
    return "wide" if landscape else "tall"


_copying = threading.Lock()


def sim_copy(app):
    """A private copy of lssim to run, so a rebuild never meets a running one."""
    with _copying:                                     # three shapes start at once
        return _sim_copy(app)


def _sim_copy(app):
    src = lssim_exe()
    dst = Path(app) / "build" / "lssim-run"
    if sim_is_dll():
        # The app import library names this executable; preserve its basename.
        dst = Path(app) / "build" / "sim-host" / "lssim.exe"
    dst.parent.mkdir(parents=True, exist_ok=True)
    if getattr(sys, "frozen", False):
        for dll in src.parent.glob("*.dll"):
            shutil.copy2(dll, dst.parent / dll.name)
    try:
        a, b = src.stat(), dst.stat() if dst.exists() else None
        if not b or (a.st_size, int(a.st_mtime)) != (b.st_size, int(b.st_mtime)):
            shutil.copy2(src, dst)
    except OSError:
        pass                                           # still running: use the one there
    return dst


def desk_env(app, env):
    """The app in a window of the board's desktop, as large as it goes."""
    env["LSSIM_DESK_OPEN"] = Path(app).name
    env.setdefault("LSSIM_DESK_MAX", "1")
    env.setdefault("LSSIM_GRID", "148x50")
    return env


def sim_frames(app, frames=60, landscape=False, script=None, no_radio=False, text=None, air=None, desk=False):
    """Run N frames and keep each as a picture. Returns the folder. With a
    list `text`, the last frame's cells are appended to it as text."""
    out = Path(app) / "build" / "frames"
    if out.exists():
        shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    env = sim_env(app, script, no_radio, air)
    env["LSSIM_FRAMES"] = str(out)
    args = [str(sim_copy(app)), "lap", "-A", "40", "-f", str(frames), "-o", str(out / "last.bmp")] + \
        SHAPES[shape_of(landscape)] + (["-d"] if text is not None else [])
    if desk:
        args[1:] = ["desk", "-f", str(frames), "-o", str(out / "last.bmp")] + (["-d"] if text is not None else [])
        desk_env(app, env)
    r = subprocess.run(args, env=env, cwd=sim_workdir(app), capture_output=True, text=True, errors="replace")
    if r.returncode:
        raise LsdkError("lssim failed:\n" + (r.stdout + r.stderr)[-2000:])
    if text is not None:
        text.append(r.stdout)
    try:                                                # PNGs when Pillow is here
        from PIL import Image
        for bmp in sorted(out.glob("*.bmp")):
            Image.open(bmp).save(bmp.with_suffix(".png"))
            bmp.unlink()
    except ImportError:
        pass
    return out


def sim_feed_process(app, landscape=False, no_radio=False, stepped=None, work=None, air=None):
    """lssim --feed for Studio's run panel: stdin/stdout pipes. stepped: a folder to
    run in, with frames only on request and a clock that stands between them (simtest.py)."""
    args = [str(sim_copy(app)), "lap", "--feed"] + (["-A", "40"] if stepped else []) + SHAPES[shape_of(landscape)]
    env = sim_env(app, no_radio=no_radio, air=air)
    if stepped:
        env["LSSIM_STEPPED"] = "1"
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    return subprocess.Popen(args, env=env, cwd=stepped or work or sim_workdir(app), stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=flags)


def sim_terminal(app, landscape=True, no_radio=False, air=None, desk=False):
    """Live in this terminal, through lsterm --sim (Ctrl-] quits)."""
    if getattr(sys, "frozen", False):
        raise LsdkError("The simulator terminal requires the source SDK. Use Studio's Build and Install on the board.")
    env = sim_env(app, no_radio=no_radio, air=air)
    env["LSSIM_EXE"] = str(sim_copy(app))
    if desk:
        desk_env(app, env)
        env.pop("LSSIM_GRID", None)                 # the terminal's own size
    lsterm = REPO / "host" / "lsterm" / "lsterm.py"
    return subprocess.call([sys.executable, str(lsterm), "--sim", "desk" if desk else "lap:" + Path(app).name], env=env,
                           cwd=sim_workdir(app))


# ----------------------------------------------------------------------- board

def board_link(args):
    import lapboard
    return lapboard.link(getattr(args, "port", None), getattr(args, "via", "auto"))


def progress_bar(sent, total, text):
    w = 30
    k = int(w * sent / total) if total else w
    sys.stdout.write("\r[%s%s] %6d / %d  %-24s" % ("=" * k, " " * (w - k), sent, total, text[:24]))
    sys.stdout.flush()


# -------------------------------------------------------------------- commands

def _near(path, base=None):
    """A path as somebody standing here would write it; whole when it is on another drive."""
    try:
        return os.path.relpath(path, base or os.getcwd())
    except ValueError:
        return str(path)


def cmd_test(a):
    import simtest
    app = app_dir(a.app)
    res = sim_build(app, quick=True)
    report(res)
    if not res.ok:
        return 1
    if not sim_is_dll():
        raise LsdkError("tests need the Windows simulator")
    names, bad = a.names or simtest.names(app), 0
    if not names:
        print("no tests in %s: LakeShark Studio's Tests panel records one" % (app / "tests"))
    for n in names:
        got = simtest.run(app, n, a.accept)
        bad += not got["ok"]
        print("%-4s %-24s %s" % ("ok" if got["ok"] else "FAIL", n, "  ".join(
            s["shape"] if s["ok"] else "%s frame %d: %s" % (s["shape"], s["frame"], s["why"]) for s in got["shapes"])))
        for s in got["shapes"]:
            for w, g in itertools.zip_longest(s.get("want") or [], s.get("got") or [], fillvalue="") if s.get("want") is not None else []:
                if w != g:
                    print("       kept |%s\n       now  |%s" % (w, g))
    return 1 if bad else 0


def cmd_check(a):
    import checkapp
    rows = checkapp.check(a.app, say=lambda s: print("lsdk: " + s, file=sys.stderr))
    for r in rows:
        print("%-5s %-18s %s%s" % (r["level"].upper(), r["title"], "%s:%d  " % (r["path"], r["line"]) if r.get("path") else "", r["text"]))
    if a.fix:
        for r in rows:
            if r.get("fix") and r["fix"] != "form":
                print("fixed %-18s %s" % (r["title"], checkapp.fix(a.app, r["fix"])))
    return 1 if any(r["level"] == "bad" for r in rows) else 0

def report(res, base=None):
    for p in res.problems:
        print(format_problem(p, base), file=sys.stderr if p["severity"] == "error" else sys.stdout)
    if not res.ok and not res.problems:
        sys.stderr.write(res.output)


def setup_rows():
    """[(name, what for, path or None, how to get it)]: what building, running and installing needs."""
    import importlib.util
    win = os.name == "nt"
    try:
        cc = lap.compiler()
    except lap.CompilerMissing:
        cc = None
    have = lambda m: "Python has it" if importlib.util.find_spec(m) else None
    get = (lambda w, other: "winget install " + w) if win else (lambda w, other: "your package manager: " + other)
    return [("board compiler", "lsdk build", cc, "lsdk setup --get (from Espressif, %d MB)" % _toolchain()["mb"] if win else "ESP-IDF: ./install.sh esp32p4"),
            ("cmake", "lsdk sim", _which("cmake"), get("Kitware.CMake", "cmake")),
            ("ninja", "lsdk sim", _which("ninja"), get("Ninja-build.Ninja", "ninja-build")),
            ("gcc", "lsdk sim", _which("gcc"), get("BrechtSanders.WinLibs.POSIX.UCRT", "gcc")),
            ("bench/", "lsdk sim", BENCH if (BENCH / "CMakeLists.txt").exists() else None, "the whole LakeShark repository, not app-sdk alone"),
            ("Pillow", "PNG pictures", have("PIL"), "python -m pip install pillow"),
            ("pyserial", "lsdk install, logs", have("serial"), "python -m pip install pyserial")]


def _toolchain():
    import toolchain
    return toolchain.info()


def cmd_setup(a):
    if a.get:
        if os.name != "nt":
            raise LsdkError("lsdk brings the compiler on Windows only. Elsewhere install ESP-IDF: ./install.sh esp32p4")
        import toolchain
        last = [""]

        def show(message="", received=None, total=toolchain.SIZE, **_):
            text = message + (" %d of %d MB" % (received / 1e6, total / 1e6) if received else "")
            if text != last[0] and (not received or received % (1 << 24) == 0):
                last[0] = text
                print(text, flush=True)
        try:
            print("the compiler is in", toolchain.install(show))
        except (OSError, ValueError) as e:
            raise LsdkError("the compiler did not arrive: %s" % e)
    lacks = 0
    for name, use, path, how in setup_rows():
        lacks += not path
        print("%-5s %-15s %-19s %s" % ("ok" if path else "LACKS", name, use, path or how))
    return 1 if lacks else 0


def cmd_new(a):
    folder = new_app(a.name, a.template, a.dir, a.author)
    print("made %s from the %s template" % (folder, a.template))
    print("next:  cd %s" % _near(folder))
    print("       lsdk build      lsdk sim      lsdk install")


def cmd_build(a):
    app = app_dir(a.app)
    res = build(app, a.output, a.define)
    report(res)
    if not res.ok:
        return 1
    m = res.manifest
    print("%s: %d bytes; %s %s (API %d.%d)" % (_near(res.lap), res.size, m["id"], m["version"],
                                              m["api_major"], m["api_minor"]))
    for line in res.output.splitlines():
        if line.startswith("stack: "):
            print(line)
    return 0


def cmd_sim(a):
    app = app_dir(a.app)
    res = sim_build(app, say=lambda s: print("lsdk: " + s, flush=True))
    report(res)
    if not res.ok:
        return 1
    if a.frames:
        out = sim_frames(app, a.frames, a.shape or a.landscape, a.script, a.no_radio, air=a.air, desk=a.desk)
        print("%d frames in %s" % (len(list(out.glob("*.*"))), out))
        return 0
    if not sys.stdout.isatty():
        out = sim_frames(app, 30, a.shape or a.landscape, a.script, a.no_radio, air=a.air, desk=a.desk)
        print("not a terminal: 30 frames in %s (lsdk sim --frames N for more)" % out)
        return 0
    print("lsdk: the app live in this terminal; Ctrl-] quits", flush=True)
    time.sleep(0.6)
    return sim_terminal(app, no_radio=a.no_radio, air=a.air, desk=a.desk)


def resolve_lap(target):
    p = Path(target or ".")
    if p.is_file() and p.suffix == ".lap":
        return p
    app = app_dir(p)
    res = build(app)
    report(res)
    if not res.ok:
        raise LsdkError("build failed")
    return res.lap


def cmd_install(a):
    import lapboard
    lap_file = resolve_lap(a.app)
    data = Path(lap_file).read_bytes()
    lk = board_link(a)
    print("installing %s (%d bytes) through %s" % (lap_file.name, len(data), lk.describe()))
    name, manifest, reply = lapboard.install(lk, data, progress_bar)
    print("\n" + reply)
    if a.open:
        try:
            for line in lapboard.open_on_board(lk, manifest["id"]):
                print(line)
        except lapboard.BoardError as e:
            print("open: %s" % e)
    return 0


def cmd_logs(a):
    lk = board_link(a)
    want = a.id or (source_id(app_dir(".")) if list(Path(".").glob("*.c")) else None)
    tag = "[app %s]" % want if want else None
    print("the board's console through %s%s; Ctrl-C stops" % (lk.describe(), (", lines of " + want) if want and not a.all else ""),
          flush=True)

    def on_line(line):
        if a.all or not tag or tag in line or line.startswith("APP ") or (want and want in line):
            print(line, flush=True)
    try:
        lk.tail(on_line, lambda: False)
    except KeyboardInterrupt:
        pass
    return 0


def cmd_info(a):
    import lapboard
    target = a.target or "."
    if a.board:
        app_id = target if not Path(target).exists() else source_id(app_dir(target))
        for row in lapboard.info(board_link(a), app_id):
            print(json.dumps(row, indent=2))
        return 0
    p = Path(target)
    if p.is_dir():
        p = lap_path(app_dir(p))
        if not p.exists():
            raise LsdkError("not built yet: lsdk build")
    print(json.dumps(lap.Elf(p.read_bytes()).manifest, indent=2))
    return 0


def cmd_rm(a):
    import lapboard
    print(lapboard.remove(board_link(a), a.id, a.data))
    return 0


def cmd_list(a):
    import lapboard
    for row in lapboard.list_apps(board_link(a)):
        print("%-16s %-16s %-8s %7s B  signed=%s" % (row.get("id"), row.get("name"), row.get("version"),
                                                  row.get("size"), row.get("signed")))
    return 0


def cmd_studio(a):
    sys.path.insert(0, str(SDK / "studio"))
    import server
    return server.main(port=a.port, browser=not a.no_browser, workspace=a.workspace)


def cmd_snippets(a):
    import apidoc
    out = SDK / ".vscode" / "lakeshark.code-snippets"
    out.write_text(json.dumps(apidoc.vscode_snippets(), indent=1) + "\n", encoding="utf-8", newline="\n")
    print("wrote", out)
    return 0


def cmd_mcp(a):
    # Load by filename: the local mcp/ folder must not shadow the official SDK.
    import importlib.util
    spec = importlib.util.spec_from_file_location("lakeshark_mcp", SDK / "mcp" / "server.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.main(["--workspace", a.workspace] if a.workspace else [])


# ----------------------------------------------------------- community store

def cmd_login(a):
    client = lsstore.Client()

    def show(code, url):
        print("Open %s and type this code:\n\n        %s\n" % (url, code))
        print("waiting for GitHub (Ctrl-C stops)", flush=True)
        if a.open:
            import webbrowser
            webbrowser.open(url)
    try:
        client.token = lsstore.device_login(client, show)
    except KeyboardInterrupt:
        print("\nstopped: not signed in")
        return 1
    login = ""
    try:
        login = client.me().get("login", "")
    except lsstore.StoreError:
        pass
    path = lsstore.save_login(client.token, login)
    print("signed in%s; kept in %s" % (" as " + login if login else "", path))
    return 0


def cmd_logout(a):
    print("signed out" if lsstore.clear_login() else "not signed in")
    return 0


def cmd_whoami(a):
    saved = lsstore.load_login()
    if not saved:
        print("not signed in: lsdk login")
        return 1
    try:
        me = lsstore.Client(token=saved["token"]).me()
    except lsstore.StoreError as e:
        print("%s (saved; %s)" % (saved.get("login") or "signed in", e))
        return 1
    print("%s  (GitHub id %s, account %s days old)" % (me.get("login"), me.get("github_id"), me.get("account_age_days")))
    owned = me.get("owned_ids") or []
    print("apps you own in the store: %s" % (", ".join(owned) if owned else "none yet"))
    if me.get("can_submit") is False:
        print("this account cannot send apps yet (accounts need to be 30 days old)")
    return 0


def cmd_publish(a):
    app = app_dir(a.app)
    meta = lsstore.prepare(app, source_id(app), interactive=lsstore.is_tty())
    client = None if a.dry_run else lsstore.Client.signed_in()
    print("building once to catch mistakes before sending", flush=True)
    res = build(app)
    report(res)
    if not res.ok:
        return 1
    if res.manifest["id"] != meta["id"]:
        raise LsdkError("the built app's id is '%s' but app.json says '%s'" % (res.manifest["id"], meta["id"]))
    data, left = lsstore.bundle(app, meta)
    for rel, why in left:
        print("left out %s: %s" % (rel, why))
    print("%s %s: %d KB to send" % (meta["id"], res.manifest["version"], (len(data) + 1023) // 1024))
    if a.dry_run:
        out = app / "build" / ("%s-store.zip" % meta["id"])
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)
        print("dry run: nothing sent; the bundle is %s" % out)
        return 0
    result = client.submit(data)
    print("sent: %s" % ("pull request #%s" % result["pr"] if result.get("pr") is not None else "the store has it"))
    print("status: %s" % lsstore.link_for(result))
    return 0


def cmd_submissions(a):
    client = lsstore.Client.signed_in()
    if a.pr:
        s = client.submission(a.pr)
        print(lsstore.describe(s))
        for key in ("review", "last_review", "comment", "check_comment"):
            if s.get(key):
                print("\n%s:\n%s" % (key.replace("_", " "), s[key]))
        print("\n" + lsstore.STATUS_LINK)
        return 0
    subs = client.submissions()
    if not subs:
        print("nothing sent yet: lsdk publish")
        return 0
    for s in subs:
        print(lsstore.describe(s))
        if s.get("last_review"):
            print("       review: %s" % " ".join(str(s["last_review"]).split())[:160])
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(prog="lsdk", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    se = sub.add_parser("setup", help="what this computer has and lacks")
    se.add_argument("--get", action="store_true", help="download the board's compiler (Windows)")
    n = sub.add_parser("new", help="a starter app from a template")
    n.add_argument("name")
    n.add_argument("--template", "-t", default="blank", choices=list(TEMPLATE_INFO))
    n.add_argument("--dir", default=None, help="where to make it (default: here)")
    n.add_argument("--author", default=None)
    b = sub.add_parser("build", help="compile for the board")
    b.add_argument("app", nargs="?")
    b.add_argument("-o", "--output")
    b.add_argument("--define", action="append", default=[], metavar="NAME", help="a name the app's source looks at with #ifdef, to leave something out")
    s = sub.add_parser("sim", help="run in the simulator")
    s.add_argument("app", nargs="?")
    s.add_argument("--frames", type=int, default=0)
    s.add_argument("-l", "--landscape", action="store_true")
    s.add_argument("--shape", choices=list(SHAPES), help="the screen: tall, wide or square")
    s.add_argument("--desk", action="store_true", help="in a window of the board's desktop, with its menu bar")
    s.add_argument("--script", default=None, help="LAPSIM_SCRIPT, e.g. '20:tilt=0.4,0;40:swipe=L;50:page=TEST'")
    s.add_argument("--no-radio", action="store_true", help="a board with no radio, as a Nano without an SDR")
    s.add_argument("--air", metavar="NAME", default=None, help="the recording in APP/air its receiver hears (default: the one Studio has on)")
    te = sub.add_parser("test", help="play the app's recorded tests on every screen shape")
    te.add_argument("app", nargs="?")
    te.add_argument("names", nargs="*", help="which tests (default: all in APP/tests)")
    te.add_argument("--accept", action="store_true", help="keep what the screens show now as what they should show")
    ck = sub.add_parser("check", help="size, stack, API level, screens, tests and the store's rules, before publishing")
    ck.add_argument("app", nargs="?")
    ck.add_argument("--fix", action="store_true", help="do what a row offers to do")
    for name, helptext in (("install", "put it on the board"), ("logs", "the board's console"),
                           ("info", "what a .lap or the board says"), ("rm", "remove from the board"),
                           ("list", "the apps on the board")):
        c = sub.add_parser(name, help=helptext)
        c.add_argument("--port", default=None)
        c.add_argument("--via", default="auto", choices=["auto", "bridge", "serial"])
        if name == "install":
            c.add_argument("app", nargs="?")
            c.add_argument("--open", action="store_true", help="open it in a desk window after")
        elif name == "logs":
            c.add_argument("id", nargs="?")
            c.add_argument("--all", action="store_true")
        elif name == "info":
            c.add_argument("target", nargs="?")
            c.add_argument("--board", action="store_true")
        elif name == "rm":
            c.add_argument("id")
            c.add_argument("--data", action="store_true", help="its data folder too")
    st = sub.add_parser("studio", help="LakeShark Studio in the browser")
    st.add_argument("--port", type=int, default=8790)
    st.add_argument("--no-browser", action="store_true")
    st.add_argument("--workspace", default=None)
    sub.add_parser("snippets", help="rewrite the VS Code snippets")
    mc = sub.add_parser("mcp", help="LakeShark MCP server over stdio")
    mc.add_argument("--workspace", default=None, help="app folders (default: app-sdk/apps or LSDK_WORKSPACE)")
    li = sub.add_parser("login", help="sign in to the community store with GitHub")
    li.add_argument("--open", action="store_true", help="open github.com/login/device in the browser")
    sub.add_parser("logout", help="forget the store sign-in")
    sub.add_parser("whoami", help="who the store sign-in is")
    pu = sub.add_parser("publish", help="send the app to the community store")
    pu.add_argument("app", nargs="?")
    pu.add_argument("--dry-run", action="store_true", help="check, build and bundle; send nothing")
    su = sub.add_parser("submissions", help="what became of the apps you sent")
    su.add_argument("pr", nargs="?", type=int)
    a = p.parse_args(argv)
    fn = globals()["cmd_" + a.cmd]
    try:
        return fn(a) or 0
    except LsdkError as e:
        print("lsdk: %s" % e, file=sys.stderr)
        return 1
    except Exception as e:                       # board and serial errors: one line, not a trace
        if isinstance(e, ModuleNotFoundError) and (e.name or "").split(".")[0] == "serial":
            print("lsdk: the USB port needs pyserial: python -m pip install pyserial", file=sys.stderr)
            return 1
        if type(e).__name__ in ("BoardError", "SerialException", "URLError", "StoreError"):
            print("lsdk: %s" % e, file=sys.stderr)
            return 1
        raise


if __name__ == "__main__":
    sys.exit(main())
