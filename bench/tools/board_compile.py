#!/usr/bin/env python3
"""Compile every firmware source for the boards nobody has on the desk, with the
board compiler and each board's own settings, without building an image.

    python bench/tools/board_compile.py [configs] [--out DIR] [-j N]

configs: names from bench/configs.json, p4-nano,p4-nano-nobt,p4-wifi6 when left
out. Each is configured the way build.ps1 does it, into DIR/<config> (kept, so
the next run configures faster), then every C and C++ file of main/ and
components/ goes through the compiler, syntax and warnings-as-errors only.

A T-Display build does not compile what sits behind another board's #if: three
such errors were first seen by GitHub after a public push. What this does not
see: the link (a missing function), and an image too big for its slot.
Exits 1 on any error."""
import argparse
import concurrent.futures as cf
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

TREE = Path(__file__).resolve().parents[2]
BOARDS = 'p4-nano,p4-nano-nobt,p4-wifi6'
LOW = getattr(subprocess, 'BELOW_NORMAL_PRIORITY_CLASS', 0)

IDF = r"""
$ErrorActionPreference='Stop'
$idfPy = Get-ChildItem 'C:/Espressif/tools/idf-python' -Directory -ErrorAction SilentlyContinue |
         Sort-Object Name -Descending | Select-Object -First 1
if ($idfPy) { $env:PATH = "$($idfPy.FullName);$env:PATH" }
. '@EXPORT@' | Out-Null
Set-Location '@TREE@'
$py = if ($env:IDF_PYTHON_ENV_PATH) { Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe' } else { 'python' }
@RUN@
"""
CONFIGURE = r"""& $py "$env:IDF_PATH/tools/idf.py" -B '@DIR@' -D SDKCONFIG='@DIR@/sdkconfig' -D SDKCONFIG_DEFAULTS='@DEFAULTS@' -D IDF_TARGET='@TARGET@' reconfigure
if ($LASTEXITCODE) { exit $LASTEXITCODE }
"""


def slash(p):
    return str(p).replace('\\', '/')


def pwsh(tree, export, run):
    env = {k: v for k, v in os.environ.items() if not k.startswith('MSYS')}
    text = IDF.replace('@EXPORT@', slash(export)).replace('@TREE@', slash(tree)).replace('@RUN@', run)
    return subprocess.run(['pwsh', '-NoProfile', '-Command', text], env=env, capture_output=True, text=True,
                          errors='replace', creationflags=LOW)


def ours(tree, path):
    rel = slash(os.path.relpath(path, tree))
    return rel if rel.startswith(('main/', 'components/', 'cmake/', 'app-sdk/')) and rel.endswith(('.c', '.cpp')) else None


def command(split, entry):
    """The build's own command for one file, checking only."""
    out, skip = [], False
    for x in entry.get('arguments') or split(entry['command']):
        if skip or x in ('-o', '-MF', '-MT', '-MQ'):
            skip = not skip
        elif x not in ('-c', '-MD', '-MMD'):
            out.append(x)
    return out + ['-fsyntax-only']


def compile_one(job):
    rel, cmd, cwd = job
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, errors='replace', creationflags=LOW)
    return rel, [] if not r.returncode else [l for l in r.stderr.splitlines() if 'error' in l][:6] or r.stderr.splitlines()[:4]


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('configs', nargs='?', default=BOARDS)
    p.add_argument('--out', type=Path, default=TREE / 'build_boards')
    p.add_argument('--tree', type=Path, default=TREE)
    p.add_argument('-j', type=int, default=4)
    a = p.parse_args(argv)
    tree = a.tree.resolve()
    sys.path.insert(0, str(tree / 'components/apps/modules'))
    from build_modules import split_command
    known = json.loads((tree / 'bench/configs.json').read_text(encoding='utf-8'))
    wrong = 0
    for name in a.configs.split(','):
        c = next((c for c in known['configs'] if c['name'] == name), None)
        if not c:
            raise SystemExit('board_compile: no config %s in bench/configs.json' % name)
        t0, out = time.time(), (a.out / name).resolve()
        export = Path(os.environ['IDF_PATH']) / 'export.ps1' if os.environ.get('IDF_PATH') else \
            c.get('idf_export') or known['idf_export']
        cache = out / 'CMakeCache.txt'
        home = re.search(r'^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$', cache.read_text(errors='replace'), re.M) if cache.is_file() else None
        if home and slash(home[1]).lower() != slash(tree).lower():      # configured from another worktree
            shutil.rmtree(out)
        out.mkdir(parents=True, exist_ok=True)
        r = pwsh(tree, export, CONFIGURE.replace('@DIR@', slash(out)).replace('@DEFAULTS@', c['defaults'])
                 .replace('@TARGET@', c.get('target') or known['target']))
        if r.returncode:
            wrong += 1
            print('%s: does not configure' % name)
            print('\n'.join((r.stdout + r.stderr).splitlines()[-15:]))
            continue
        key = out / 'ls_official/ls_build_key.h'        # made by a build only: this one says community build
        if not key.is_file():
            key.parent.mkdir(parents=True, exist_ok=True)
            key.write_text('#pragma once\n#include <stdint.h>\n#define LS_BUILD_KEY_PRESENT 0\n')
        jobs = {}
        for e in json.loads((out / 'compile_commands.json').read_text(errors='replace')):
            rel = ours(tree, e['file'])
            if rel:
                jobs[rel] = (rel, command(split_command, e), e['directory'])
        t1, bad = time.time(), 0
        with cf.ThreadPoolExecutor(a.j) as pool:
            for rel, err in pool.map(compile_one, jobs.values()):
                if err:
                    bad += 1
                    print('%s: %s' % (name, rel))
                    for l in err:
                        print('    ' + l[:230])
        if not jobs:
            bad = 1
            print('%s: found nothing to compile' % name)
        wrong += bad
        print('%s: %d files, %d with errors, %d s (%d s of it configuring)' %
              (name, len(jobs), bad, time.time() - t0, t1 - t0), flush=True)
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
