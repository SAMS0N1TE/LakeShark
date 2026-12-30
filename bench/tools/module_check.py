#!/usr/bin/env python3
"""Check the modules (.lsm) the way the board build will see them, without a
firmware build: about a minute for all of them.

    python bench/tools/module_check.py [ids] [--build DIR] [--since REV] [--fix] [-j N]

  lint       what a module may not hold (fast-memory code, driver callbacks, ...)
  includes   every "file.h" is found by the board's own search paths; the PC
             build has more of them, so a bad path can work here and fail there.
             --fix writes the path that does work
  compile    each source through the board's compiler, syntax only
  link       nothing the image keeps uses a function or table that only a
             module has, and no module one that only another module has: the
             linker says so half an hour later. And nothing a module asks for
             is missing on this board: a name that no module of that build
             asked for is looked up in its libraries, linker scripts and the
             toolchain's, and in this tree's sources. Weakly it may be missing
  --since    the firmware's own C files changed since REV as well

DIR is any earlier firmware build folder (compile_commands.json), of this
worktree or another one. A component that a CMakeLists.txt requires only since
then is added to the search paths, as the next build will do. ids: "gps,fm" for just those modules. Exits 1 when
something is wrong."""
import argparse
import concurrent.futures as cf
import json
import os
import posixpath
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

TREE = Path(__file__).resolve().parents[2]


def slash(p):
    return str(p).replace('\\', '/')


def moved(text, old, new):
    """A path of the tree the build folder was made from, in this tree. The
    build folder itself (its sdkconfig.h, generated files) stays where it is."""
    return re.sub(re.escape(old) + r'(?!/build[^/\s"]*(?:[/"\s]|$))(?=[/"\s]|$)', lambda m: new, slash(text), flags=re.I) if old else slash(text)


def include_dirs(args):
    out, it = [], iter(args)
    for a in it:
        m = re.match(r'-(?:I|isystem|iquote)(.*)', a)
        if m:
            out.append(slash(m[1].strip() or next(it, '')))
    return out


def required(cmake):
    """The components a CMakeLists.txt names after REQUIRES and PRIV_REQUIRES."""
    text = re.sub(r'#[^\n]*', '', cmake)
    return {w for m in re.finditer(r'\b(?:PRIV_)?REQUIRES\b(?=([^)]*))', text)
            for w in re.split(r'\b[A-Z][A-Z_]+\b', m[1])[0].split() if re.fullmatch(r'[\w.+-]+', w)}


def new_requires(tree, listing):
    """{component folder in the tree: include folders its build did not have yet}, from project_description.json."""
    known = {**listing.get('all_component_info', {}), **listing.get('build_component_info', {})}
    out = {}
    for name, c in listing.get('build_component_info', {}).items():
        folder = next((f for f in ('components/' + name, name) if (Path(tree) / f / 'CMakeLists.txt').is_file()), None)
        if not folder:
            continue
        had, todo = set(), [name]
        while todo:
            n = todo.pop()
            if n not in had:
                had.add(n)
                todo += known.get(n, {}).get('reqs', []) + (c.get('priv_reqs', []) if n == name else [])
        todo = [n for n in required((Path(tree) / folder / 'CMakeLists.txt').read_text(encoding='utf-8', errors='replace'))
                if n in known and n not in had]
        dirs = []
        while todo:
            n = todo.pop()
            if n in had or n not in known:
                continue
            had.add(n)
            dirs += [slash(os.path.normpath(os.path.join(known[n]['dir'], d))) for d in known[n].get('include_dirs', [])]
            todo += known[n].get('reqs', [])
        if dirs:
            out[folder + '/'] = dirs
    return out


def find_includes(tree, sources, dirs, headers):
    """Quoted includes the board would not find: (file, include, path that works or None)."""
    tree = slash(tree)
    where = {}
    for h in headers:
        where.setdefault(h.rsplit('/', 1)[-1], []).append(h)
    seen, bad, todo = set(), [], [tree + '/' + s for s in sources]
    while todo:
        path = slash(os.path.normpath(todo.pop()))
        if path in seen or not os.path.isfile(path):
            continue
        seen.add(path)
        here = os.path.dirname(path)
        text = Path(path).read_text(encoding='utf-8', errors='replace')
        text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
        for h in re.findall(r'^\s*#\s*include\s+"([^"]+)"', text, re.M):
            hit = next((d + '/' + h for d in [here, *dirs] if os.path.isfile(d + '/' + h)), None)
            if hit:
                if slash(os.path.normpath(hit)).lower().startswith(tree.lower() + '/components/apps/'):
                    todo.append(hit)
                continue
            have = where.get(h.rsplit('/', 1)[-1])
            if not have:                                    # generated, or for another board
                continue
            to = slash(os.path.relpath(tree + '/' + have[0], here))
            for d in dirs:                                  # shorter when a search path covers it
                rel = slash(os.path.relpath(tree + '/' + have[0], d))
                if not rel.startswith('..') and ':' not in rel and len(rel) < len(to):
                    to = rel
            bad.append((path[len(tree) + 1:], h, to if len(have) == 1 else None))
    return len(seen), bad


def fix_includes(tree, bad):
    for f, h, to in bad:
        if to:
            p = Path(tree) / f
            data = p.read_bytes().decode('utf-8')
            p.write_bytes(data.replace('"%s"' % h, '"%s"' % to).encode('utf-8'))


def bare(text):
    """C without comments, strings and preprocessor lines."""
    text = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])+\'',
                  lambda m: ' ' if m[0][0] == '/' else '0', text, flags=re.S)
    return re.sub(r'^[ \t]*#(?:[^\n]*\\\r?\n)*[^\n]*', '', text, flags=re.M)


def defined(code, statics=()):
    """Names a source gives to others (functions, variables), and its own statics. Both sides of every #if."""
    out, own, depth, start = set(), set(), 0, 0
    heads = []
    for m in re.finditer(r'[{};]', code):
        if m[0] == '}':
            depth = max(0, depth - 1)
            if not depth:
                start = m.end() if not re.match(r'\s*(?:[,;=]|\w+\s*[;=\[,])', code[m.end():m.end() + 80]) else start
            continue
        if not depth:
            heads.append(code[start:m.start()] + m[0])
            if m[0] == ';':
                start = m.end()
        depth += m[0] == '{'
    for h in heads:
        h = re.sub(r'__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)', ' ', h.strip())
        if re.match(r'(?:extern\s+0?\s*\{?$|typedef\b)', h):
            continue
        f = re.match(r'[\w\s*]*?\b(\w+)\s*\((?:[^()]|\((?:[^()]|\([^()]*\))*\))*\)\s*\{$', h)
        v = None if f else re.match(r'(?!return\b)(?:struct\s+|const\s+|static\s+)*[A-Za-z_][\w\s*]*?[\s*](\w+)\s*(?:\[[^\]]*\]\s*)*(?:=|;$)', h)
        m = f or v
        if m and not re.match(r'extern\b(?!.*[={])', h, re.S):
            words = re.findall(r'\w+', h[:m.start(1)])
            (own if 'static' in words or any(w in statics for w in words) else out).add(m[1])
    return out, own


def static_macros(texts):
    """#define XP_PART static __attribute__((noinline))"""
    return {m for t in texts for m in re.findall(r'^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+(?:\w+[ \t]+)*static\b', t, re.M)}


def only_in_modules(texts, mods, statics=(), libs=()):
    """{file: names it uses that only (other) modules have}, from {file: C text} and {module: its sources}.
    A file under libs is in an archive: the linker takes it only when something it has is asked for."""
    module_srcs = {s for srcs in mods.values() for s in srcs}
    code = {f: bare(t) for f, t in texts.items()}
    defs = {f: defined(c, statics) for f, c in code.items()}
    mod, image = set(), set()
    for f, (out, _) in defs.items():
        if f in module_srcs:
            mod |= out
        else:
            image |= out
    words = {f: set(re.findall(r'\b[A-Za-z_]\w*', c)) for f, c in code.items()}
    home = {}
    for f, (names, _) in defs.items():
        for n in names:
            home.setdefault(n, []).append(f)
    live = {f for f in code if f in module_srcs or not f.startswith(tuple(libs) or ('/',)) or f.endswith('.cpp')}
    todo = list(live)
    while todo:
        for n in words[todo.pop()]:
            for g in home.get(n, ()):
                if g not in live:
                    live.add(g)
                    todo.append(g)
    out = {}
    for f in code:
        if f not in module_srcs and f in live:
            used = words[f] & (mod - image) - defs[f][1]
            if used:
                out[f] = used
    for srcs in mods.values():
        # A source may bring another whole one along (#include "../ls_sun.c").
        with_ = [posixpath.normpath(posixpath.join(posixpath.dirname(s), i)) for s in srcs
                 for i in re.findall(r'^\s*#\s*include\s+"([^"]+\.c)"', texts.get(s, ''), re.M)]
        own = {n for s in [*srcs, *with_] if s in defs for n in defs[s][0]}
        for f in srcs:
            used = words.get(f, set()) & (mod - image - own) - defs.get(f, ((), set()))[1]
            if used:
                out[f] = out.get(f, set()) | used
    return out


def taken(f, defs, words, libs, needs, seen=None):
    """Whether the linker takes `f` out of its archive: a file that is taken
    itself needs one of its names. needs(file): the names its object asks for."""
    seen = seen if seen is not None else set()
    seen.add(f)
    if not f.startswith(tuple(libs)):
        return True
    for g in words:
        if g not in seen and defs[f][0] & words[g] and defs[f][0] & needs(g) and taken(g, defs, words, libs, needs, seen):
            return True
    return False


def undefined(objs, nm):
    """(names an object needs, names it gives) as nm sees it"""
    need, give = set(), set()
    for l in subprocess.run([nm, *map(str, objs)], capture_output=True, text=True, errors='replace').stdout.splitlines():
        p = l.split()
        if len(p) >= 2 and len(p[-2]) == 1:
            if p[-2] == 'U':
                need.add(p[-1])
            elif p[-2] in 'TDBRSGCVW':
                give.add(p[-1])
    return need, give


def script_names(text):
    """What a linker script defines: PROVIDE ( memset = 0x4fc00268 ); _heap_end = .;"""
    return set(re.findall(r'([A-Za-z_]\w*)\s*=(?!=)', re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)))


def exported(build):
    """The names the modules of that build took from the image (ls_mod_exports.S)."""
    f = next(iter(sorted(Path(build).glob('ls_modules/ls_mod_exports.S'))), None)
    return set(re.findall(r'^\s*\.word\s+([A-Za-z_]\w*)\s*$', f.read_text(errors='replace'), re.M)) if f else set()


def image_gives(build, gcc):
    """All names the last link of a build folder could take, None when there is none to read."""
    ninja = Path(build) / 'build.ninja'
    m = re.search(r'^build (?!cmake_)[^\n:]+\.elf: .*?(?=\n\n)', ninja.read_text(encoding='utf-8', errors='replace'), re.S | re.M) if ninja.is_file() else None
    if not m:
        return None
    line = m[0].replace('$:', ':').replace('$ ', ' ')
    libs = {a if re.match(r'\w:|/', a) else str(Path(build) / a) for a in re.findall(r'(?<=\s)\S+\.(?:a|obj|o)(?=\s|$)', line)}
    cpu = re.findall(r'(?<=\s)-m(?:arch|abi)=\S+', line)
    for name in set(re.findall(r'(?<=\s)-l(\w[\w+]*)', line)) | {'c', 'm', 'gcc', 'stdc++', 'nosys'}:
        libs.add(subprocess.run([gcc, *cpu, '-print-file-name=lib%s.a' % name], capture_output=True, text=True).stdout.strip())
    names = set(re.findall(r'--defsym=(\w+)=', line))
    where = [Path(build), *map(Path, re.findall(r'(?<=\s)-L\s*(\S+)', line))]
    for t in set(re.findall(r'(?<=\s)-T\s*(\S+)', line)):
        f = next((d / t for d in where if (d / t).is_file()), None)
        if f:
            names |= script_names(f.read_text(encoding='utf-8', errors='replace'))
    some = sorted(x for x in libs if os.path.isfile(x))
    nm = re.sub(r'gcc(\.exe)?$', r'gcc-nm\1', gcc, flags=re.I)
    for i in range(0, len(some), 60):       # Windows allows a command 32 KB
        out = subprocess.run([nm, '-g', '--defined-only', *some[i:i + 60]], capture_output=True, text=True, errors='replace').stdout
        names.update(p[-1] for p in map(str.split, out.splitlines()) if len(p) == 3)
    return names


NOT_CALLS = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'defined', '_Alignof', '__attribute__', '__asm__', '_Static_assert', 'typeof', 'char', 'int', 'isfinite',
             'isnan', 'isinf', 'signbit', 'va_start', 'va_end', 'va_arg', 'va_copy', 'offsetof', 'portENTER_CRITICAL', 'portEXIT_CRITICAL',
             'pdMS_TO_TICKS', 'portMAX_DELAY'}


def new_names(of, texts, statics, known, parts=None):
    """{module source: names it calls or takes that no module of that build took and its own module has not}.
    parts: {file name: C text} of what a source may bring along (#include "x.inc", "../ls_sun.c")"""
    out = {}
    for srcs in of.values():
        code = {s: bare(texts[s]) for s in srcs if s in texts}
        own, seen, todo = set(), set(), [texts[s] for s in code]
        while todo:
            text = todo.pop()
            own |= set().union(*defined(bare(text), statics))
            for i in re.findall(r'^\s*#\s*include\s+"(?:[^"]*/)?([^"/]+\.(?:c|inc))"', text, re.M):
                if i not in seen and i in (parts or {}):
                    seen.add(i)
                    todo.append(parts[i])
        for s, c in code.items():
            names = {n for n in re.findall(r'\b([A-Za-z_]\w*)\s*\(', c) if not n.startswith(('__atomic_', '__builtin_', 'atomic_'))}
            names -= own | known | NOT_CALLS
            if names:
                out[s] = out.get(s, set()) | names
    return out


def compile_all(jobs, workers):
    def one(job):
        label, cmd, cwd = job
        r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, errors='replace')
        return label, r.returncode, [l for l in r.stderr.splitlines() if 'error' in l][:6] or r.stderr.splitlines()[:3]
    with cf.ThreadPoolExecutor(workers) as pool:
        return [(label, err) for label, rc, err in pool.map(one, jobs) if rc]


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('ids', nargs='?', help='module ids, comma separated; all when left out')
    p.add_argument('--build', help='a firmware build folder; the newest build*/ here when left out')
    p.add_argument('--since', metavar='REV')
    p.add_argument('--link', action='store_true', help='only the link check')
    p.add_argument('--fix', action='store_true')
    p.add_argument('--tree', default=TREE, type=Path)
    p.add_argument('-j', type=int, default=3)
    a = p.parse_args(argv)
    tree, t0 = a.tree.resolve(), time.time()
    here = tree / 'components/apps/modules'
    sys.path.insert(0, str(here))
    import build_modules as B
    import ram_lint
    db = Path(a.build) / 'compile_commands.json' if a.build else \
        max(tree.glob('build*/compile_commands.json'), key=lambda f: f.stat().st_mtime, default=None)
    if not db or not db.is_file():
        raise SystemExit('module_check: no compile_commands.json; name a firmware build folder with --build')
    build = db.parent
    home = re.search(r'^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$', (build / 'CMakeCache.txt').read_text(errors='replace'), re.M)
    old, new = slash(home[1]) if home else '', slash(tree)
    cfg = B.sdkconfig(build)
    mods = B.load_modules(here / 'modules.json', cfg)
    if a.ids:
        want = set(a.ids.split(','))
        if want - {m['id'] for m in mods}:
            raise SystemExit('module_check: no module ' + ', '.join(sorted(want - {m['id'] for m in mods})))
        mods = [m for m in mods if m['id'] in want]
    wrong = 0

    for m in mods:
        found = list(B.lint_module(tree, m['id'], B.module_sources(m)))
        for s in B.module_sources(m):
            text = (tree / s).read_text(encoding='utf-8', errors='replace')
            found += ram_lint.lint_ram(tree / s, s, m['id'], text.splitlines(), tree)
        for f in found:
            print('lint     ', f)
        wrong += len(found)

    flags = {k: [moved(x, old, new) for x in [v[0], *v[1]]] for k, v in B.ref_flags(build).items()}
    where = {k: v[2] for k, v in B.ref_flags(build).items()}
    try:
        listing = json.loads((build / 'project_description.json').read_text(encoding='utf-8', errors='replace'))
    except (OSError, ValueError):
        listing = {}
    added = {k: ['-I' + moved(d, old, new) for d in v] for k, v in new_requires(tree, listing).items()}
    for k, v in added.items():
        print('requires  %s names components that build did not have for it yet; %d folders added' % (k, len(v)))
    # Without that list a missing header may be one that the next build finds.
    unsure = [] if listing else [slash(p.relative_to(tree)) + '/' for d in ('main', 'components/*') for p in tree.glob(d)
                                 if (p / 'CMakeLists.txt').is_file() and
                                 (not (Path(old) / p.relative_to(tree) / 'CMakeLists.txt').is_file() or
                                  required((p / 'CMakeLists.txt').read_text(encoding='utf-8', errors='replace')) !=
                                  required((Path(old) / p.relative_to(tree) / 'CMakeLists.txt').read_text(encoding='utf-8', errors='replace')))]

    def more(f):
        return next((v for k, v in added.items() if f.startswith(k)), [])
    srcs = [(m['id'], s) for m in mods for s in B.module_sources(m)]
    headers = subprocess.run(['git', '-C', str(tree), 'ls-files', 'components', 'app-sdk/lib'], capture_output=True,
                             text=True, check=True).stdout.split()
    apps = 'components/apps/'
    count, bad = find_includes(tree, sorted({s for _, s in srcs if s.startswith(apps)}), include_dirs(flags[apps]),
                               [h for h in headers if h.endswith('.h')])
    for f, h, to in bad:
        print('include   %s: "%s" is not on the board\'s paths%s' % (f, h, '; use "%s"' % to if to else ''))
    if a.fix:
        fix_includes(tree, bad)
        bad = [b for b in bad if not b[2]]
    wrong += len(bad)

    extra = ['-fPIC', '-fno-lto', '-mno-save-restore', '-fvisibility=hidden', '-ULS_TEXT_PACKED', '-DLS_MODULE_BUILD=1',
             '-include', slash(here / 'ls_mod_prelude.h'), '-w', '-fsyntax-only']
    jobs = []
    for mid, s in srcs:
        k = next((k for k in flags if s.startswith(k)), apps)
        jobs.append(('%s: %s' % (mid, s), [*flags[k], *more(s), *extra, new + '/' + s], where[k]))
    if a.since:
        in_module = {s for m in B.load_modules(here / 'modules.json', cfg) for s in m['srcs']}
        entry = {moved(e['file'], old, new).lower(): e for e in json.loads(db.read_text(errors='replace'))}
        def since(kind):
            return subprocess.run(['git', '-C', str(tree), 'diff', '--name-only', '--no-renames', '--diff-filter=' + kind, a.since, '--', 'components',
                                   'main', 'app-sdk'], capture_output=True, text=True, check=True).stdout.split()
        fresh = set(since('A'))
        for f in since('d'):
            e = entry.get((new + '/' + f).lower())
            if e and re.search(r'\.(c|cpp)$', f):
                cmd, skip = [], False
                for x in e.get('arguments') or B.split_command(e['command']):
                    if skip or x in ('-o', '-MF', '-MT', '-MQ'):
                        skip = not skip
                    elif x not in ('-c', '-MD', '-MMD'):
                        cmd.append(moved(x, old, new))
                jobs.append(('firmware: ' + f, cmd + [*more(f), '-w', '-fsyntax-only'], e['directory']))
            # An older file that the build folder does not know is one this board leaves out.
            elif not e and f in fresh and f.endswith('.c') and f not in in_module:     # newer than the build folder: its component's flags
                k = next((k for k in flags if f.startswith(k)), None)
                if k:
                    jobs.append(('firmware, new: ' + f, [*flags[k], *more(f), '-w', '-fsyntax-only', new + '/' + f], where[k]))
    # What the image keeps against what only the modules have. The text gives the
    # suspects, the board's compiler decides (an #if, a local of the same name).
    all_mods = B.load_modules(here / 'modules.json', cfg)
    entry = {moved(e['file'], old, new).lower(): e for e in json.loads(db.read_text(errors='replace'))}
    # A library source (app-sdk/lib) that the image lists by name stays in it as well.
    # The map's layers are modules without an entry in modules.json (build_modules.py).
    all_mods += [{'id': d, 'srcs': sorted(slash(p.relative_to(tree)) for p in (tree / apps / 'tui' / d).glob('*.c'))}
                 for d in ('geo', 'wx', 'mapkit')]
    of = {m['id']: m['srcs'] for m in all_mods if B.enabled(m, cfg) or m['id'] in ('geo', 'wx', 'mapkit')}
    in_mod = {s for srcs in of.values() for s in srcs
              if s.startswith(tuple(flags)) or (new + '/' + s).lower() not in entry}
    of = {i: [s for s in srcs if s in in_mod] for i, srcs in of.items()}
    db_dirs = {f.rsplit('/', 1)[0] for f in entry}
    try:
        was_mod = {s for m in B.load_modules(Path(old) / 'components/apps/modules/modules.json', cfg) for s in m['srcs']}
    except OSError:
        was_mod = set()
    texts = {}
    tracked = subprocess.run(['git', '-C', str(tree), 'ls-files', '*.c', '*.cpp'], capture_output=True, text=True, check=True).stdout.split()
    manifest_sources = {s for m in all_mods for s in B.module_sources(m) if s.endswith(('.c', '.cpp'))}
    for f in sorted(set(tracked) | manifest_sources):
        full = (new + '/' + f).lower()
        if f not in in_mod and full not in entry:
            # Not in that build: new since, a module's then, or left out by this board.
            if not f.startswith(tuple(flags)) or full.rsplit('/', 1)[0] not in db_dirs or \
                    ((Path(old) / f).is_file() and f not in was_mod):
                continue
        if (tree / f).is_file():
            texts[f] = (tree / f).read_text(encoding='utf-8', errors='replace')
    given = {s for m in all_mods if B.enabled(m, cfg) for s in m.get('screens', [])}
    statics = static_macros([*texts.values(), *((tree / h).read_text(encoding='utf-8', errors='replace') for h in headers if h.endswith('.h'))])
    sus = {f: n - given for f, n in only_in_modules(texts, of, statics, tuple(flags)).items() if n - given}
    with tempfile.TemporaryDirectory() as tmp:
        def obj(f):
            e = entry.get((new + '/' + f).lower())
            if e:
                cmd, skip = [], False
                for x in e.get('arguments') or B.split_command(e['command']):
                    if skip or x in ('-o', '-MF', '-MT', '-MQ'):
                        skip = not skip
                    elif x not in ('-c', '-MD', '-MMD'):
                        cmd.append(moved(x, old, new))
                cwd = e['directory']
            else:
                k = next((k for k in flags if f.startswith(k)), apps)
                cmd, cwd = [*flags[k], new + '/' + f], where[k]
            o = Path(tmp) / (f.replace('/', '_') + '.o')
            if f in in_mod:
                cmd[-1:-1] = extra[:-1]
            r = subprocess.run([*cmd, *more(f), '-w', '-fno-lto', '-c', '-o', str(o)], cwd=cwd, capture_output=True, text=True, errors='replace')
            return f, o if not r.returncode else None
        nm = re.sub(r'gcc(\.exe)?$', r'nm\1', flags[apps][0])
        stub = apps + 'tui/ls_mod_stubs.c'
        got = obj(stub)[1] if stub in texts else None
        if got:
            given |= undefined([got], nm)[1]
        sus = {f: n - given for f, n in sus.items() if n - given}
        with cf.ThreadPoolExecutor(a.j) as pool:
            objs = dict(pool.map(obj, sorted(sus)))
        code = {f: bare(t) for f, t in texts.items()} if sus else {}
        defs = {f: defined(c, statics) for f, c in code.items()}
        words = {f: set(re.findall(r'\b[A-Za-z_]\w*', c)) for f, c in code.items()}
        asks = {}

        def needs(g):
            if g not in asks:
                o = None if g in in_mod or g.endswith('.cpp') else obj(g)[1]
                asks[g] = undefined([o], nm)[0] if o else words[g]
            return asks[g]
        has = {}

        def gives_it(s, n):
            """defined() reads both sides of every #if; the object says which side this board has."""
            if s not in has:
                o = obj(s)[1]
                has[s] = undefined([o], nm)[1] if o else None
            return has[s] is None or n in has[s]
        for f, names in sorted(sus.items()):
            if objs[f]:
                names &= undefined([objs[f]], nm)[0]
            elif names:
                print('link      %s does not compile with that build folder; going by its text' % f)
            if names and f not in in_mod and not taken(f, defs, words, tuple(flags), needs):
                continue
            for n in sorted(names):
                home = [m['id'] + ': ' + s for m in all_mods for s in m['srcs'] if s in texts and re.search(r'\b%s\b' % n, texts[s]) and
                        n in defined(bare(texts[s]), statics)[0]]
                if home and not any(gives_it(h.split(': ', 1)[1], n) for h in home):
                    continue
                print('link      %s uses %s, which only %s has' % (f, n, home[0] if home else 'a module'))
                wrong += 1
        # What no module of that build asked for: is it there at all?
        known = exported(build)
        gives = image_gives(build, flags[apps][0]) if known else None
        if gives is None:
            print('link      that build folder has not linked yet: names a module asks for and this board has not are not looked for')
        else:
            macros = {n for t in [*texts.values(), *((tree / h).read_text(encoding='utf-8', errors='replace') for h in headers if h.endswith('.h'))]
                      for d in re.findall(r'^[ \t]*#[ \t]*define[ \t]+(\w+)(?:[ \t]+([A-Za-z_]\w*)[ \t]*$)?', t, re.M) for n in d}      # and the new name of a renamed one
            parts = {}
            for f in subprocess.run(['git', '-C', str(tree), 'ls-files', '*.c', '*.inc'], capture_output=True, text=True, check=True).stdout.split():
                if (tree / f).is_file():
                    name = f.rsplit('/', 1)[-1]
                    parts[name] = parts.get(name, '') + '\n' + (texts.get(f) or (tree / f).read_text(encoding='utf-8', errors='replace'))
            # A library source that a CMakeLists.txt names since that build, and what the image's own files bring along.
            lib = [f for p in (tree / 'main', *(tree / 'components').glob('*')) if (p / 'CMakeLists.txt').is_file()
                   for f in re.findall(r'(app-sdk/lib/[\w/]+\.c)\b', (p / 'CMakeLists.txt').read_text(encoding='utf-8', errors='replace'))]
            image_text = [texts[f] for f in texts if f not in in_mod] + [t for n, t in parts.items() if n.endswith('.inc')] + \
                [(tree / f).read_text(encoding='utf-8', errors='replace') for f in lib if f not in texts and (tree / f).is_file()]
            home = set().union(*[defined(bare(t), statics)[0] for t in image_text], set())
            look = {f: n - gives - home - macros for f, n in new_names(of, texts, statics, known, parts).items()}
            look = {f: n for f, n in look.items() if n and f in texts}
            ids = {s: i for i, srcs in of.items() for s in srcs}
            with cf.ThreadPoolExecutor(a.j) as pool:
                made = dict(pool.map(obj, sorted(look)))
            for f, names in sorted(look.items()):
                if made[f]:
                    for n in sorted(names & undefined([made[f]], nm)[0]):
                        print('link      %s: %s asks for %s, which nothing on this board has' % (ids[f], f, n))
                        wrong += 1
    if a.link:
        jobs = []
    for label, err in compile_all(jobs, a.j):
        if err and re.search(r': fatal error: \S+: No such file', err[0]) and label.split(': ', 1)[1].startswith(tuple(unsure) or ('/',)):
            print('unsure    %s: what its component requires has changed since that build; %s' % (label, err[0].split('error: ')[-1]))
            continue
        # The ids of packed texts come from the last build; the next one writes them before it compiles.
        text = re.compile(r"LS_TXT_(\w+?)\W* undeclared")
        new = [text.search(re.sub(r'\x1b\[[0-9;]*[mK]', '', l)) for l in err]
        if err and all(new) and all(m[1] in ''.join(texts.values()) for m in new):
            print('unsure    %s: a packed text that build did not have: %s' % (label, new[0][1]))
            continue
        wrong += 1
        print('compile  ', label)
        for l in err:
            print('           ' + l[:230])
    print('module_check: %d modules, %d files, %d compiled, %d problems, %d s' %
          (len(mods), count, len(jobs), wrong, time.time() - t0))
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
