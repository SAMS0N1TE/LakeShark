#!/usr/bin/env python3
"""Check the modules (.lsm) the way the board build will see them, without a
firmware build: about a minute for all of them.

    python bench/tools/module_check.py [ids] [--build DIR] [--since REV] [--fix] [-j N]

  lint       what a module may not hold (fast-memory code, driver callbacks, ...)
  includes   every "file.h" is found by the board's own search paths; the PC
             build has more of them, so a bad path can work here and fail there.
             --fix writes the path that does work
  compile    each source through the board's compiler, syntax only
  --since    the firmware's own C files changed since REV as well

DIR is any earlier firmware build folder (compile_commands.json), of this
worktree or another one. ids: "gps,fm" for just those modules. Exits 1 when
something is wrong."""
import argparse
import concurrent.futures as cf
import json
import os
from pathlib import Path
import re
import subprocess
import sys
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
    mods = json.loads((here / 'modules.json').read_text(encoding='utf-8'))['modules']
    if a.ids:
        want = set(a.ids.split(','))
        if want - {m['id'] for m in mods}:
            raise SystemExit('module_check: no module ' + ', '.join(sorted(want - {m['id'] for m in mods})))
        mods = [m for m in mods if m['id'] in want]
    wrong = 0

    for m in mods:
        found = list(B.lint_module(tree, m['id'], m['srcs']))
        for s in m['srcs']:
            text = (tree / s).read_text(encoding='utf-8', errors='replace')
            found += ram_lint.lint_ram(tree / s, s, m['id'], text.splitlines(), tree)
        for f in found:
            print('lint     ', f)
        wrong += len(found)

    flags = {k: [moved(x, old, new) for x in [v[0], *v[1]]] for k, v in B.ref_flags(build).items()}
    where = {k: v[2] for k, v in B.ref_flags(build).items()}
    srcs = [(m['id'], s) for m in mods for s in m['srcs']]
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
        jobs.append(('%s: %s' % (mid, s), [*flags[k], *extra, new + '/' + s], where[k]))
    if a.since:
        in_module = {s for m in json.loads((here / 'modules.json').read_text(encoding='utf-8'))['modules'] for s in m['srcs']}
        entry = {moved(e['file'], old, new).lower(): e for e in json.loads(db.read_text(errors='replace'))}
        for f in subprocess.run(['git', '-C', str(tree), 'diff', '--name-only', '--diff-filter=d', a.since, '--', 'components',
                                 'main', 'app-sdk'], capture_output=True, text=True, check=True).stdout.split():
            e = entry.get((new + '/' + f).lower())
            if e and re.search(r'\.(c|cpp)$', f):
                cmd, skip = [], False
                for x in e.get('arguments') or B.split_command(e['command']):
                    if skip or x in ('-o', '-MF', '-MT', '-MQ'):
                        skip = not skip
                    elif x not in ('-c', '-MD', '-MMD'):
                        cmd.append(moved(x, old, new))
                jobs.append(('firmware: ' + f, cmd + ['-w', '-fsyntax-only'], e['directory']))
            elif not e and f.endswith('.c') and f not in in_module:     # newer than the build folder: its component's flags
                k = next((k for k in flags if f.startswith(k)), None)
                if k:
                    jobs.append(('firmware, new: ' + f, [*flags[k], '-w', '-fsyntax-only', new + '/' + f], where[k]))
    for label, err in compile_all(jobs, a.j):
        wrong += 1
        print('compile  ', label)
        for l in err:
            print('           ' + l[:230])
    print('module_check: %d modules, %d files, %d compiled, %d problems, %d s' %
          (len(mods), count, len(jobs), wrong, time.time() - t0))
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
