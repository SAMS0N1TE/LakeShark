#!/usr/bin/env python3
"""Every app module out of memory and back, in the simulator (lssim_unload.c).

    python bench/tools/mod_unload_check.py BUILD_DIR [--rounds N] [--only ID]

Reads lssim.map in BUILD_DIR (the link writes it), says which bytes of lssim.exe
belong to which module of modules.json, runs lssim and prints per module how
often it went, what it freed, and who held it, by name. Exits 1 when a module
that may go never went, or on a crash."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

FW = Path(__file__).resolve().parents[2]
SCREEN = 80         # sizeof(ls_tui_screen_t) on a 64-bit PC: nine pointers, four flags


def read_map(text):
    """[(section, address, size, object)], {symbol: address}, image base"""
    base = int(re.search(r'__image_base__ = (0x[0-9a-f]+)', text).group(1), 16)
    text = text[text.index('Linker script and memory map'):]
    parts, last = [], None
    for m in re.finditer(r'^ (\.(?:text|data|bss|rdata)\S*|COMMON)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+) (.+)$', text, re.M):
        parts.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4).strip()))
    return base, parts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('build')
    ap.add_argument('--rounds', default='3')
    ap.add_argument('--only')
    ap.add_argument('--empty', action='store_true', help='without the simulator\'s made-up traffic: no drive, no drones')
    a = ap.parse_args()
    build = Path(a.build).resolve()
    exe = build / 'lssim.exe'
    base, parts = read_map((build / 'lssim.map').read_text(errors='replace'))
    nm = subprocess.run(['nm', '-n', str(exe)], capture_output=True, text=True, errors='replace').stdout
    syms = sorted((int(l[:16], 16), l[19:].strip()) for l in nm.splitlines() if len(l) > 19 and l[17] in 'tTdDbBrR')
    at = {n: v for v, n in syms}
    head = subprocess.run(['objdump', '-h', str(exe)], capture_output=True, text=True).stdout
    sect = {m.group(1): (int(m.group(3), 16), int(m.group(2), 16))
            for m in re.finditer(r'^\s*\d+ (\.\w+)\s+([0-9a-f]+)\s+([0-9a-f]+)', head, re.M)}
    mods = json.loads((FW / 'components/apps/modules/modules.json').read_text(encoding='utf-8'))['modules']
    uses = {}
    for m in mods:
        for s in m['srcs']:
            uses[s] = uses.get(s, 0) + 1
    out = ['all %x %x' % (sect[s][0] - base, sect[s][1]) for s in ('.data', '.bss') if s in sect]
    missing = {}
    for m in mods:
        rel = m['unload'] if isinstance(m.get('unload'), str) else None
        rows, seen = [], set()
        for s in m['srcs']:
            if uses[s] > 1:         # in two modules on the board, once in the simulator
                continue
            for sec, addr, size, obj in parts:
                if size and obj.replace('\\', '/').endswith(s + '.obj'):
                    seen.add(s)
                    rows.append((addr - base, size, 'd' if sec.startswith(('.data', '.bss', 'COMMON')) else 'c'))
        missing[m['id']] = [s for s in m['srcs'] if s not in seen]
        if not rows:
            print('unload: %-12s not in the simulator' % m['id'])
            continue
        fn = lambda n: at.get(n, base) - base
        out.append('mod %s %s %x %x' % (m['id'], '-' if m.get('unload') else 's', fn(rel) if rel else 0,
                                        fn(m['init']) if m.get('init') else 0))
        out += ['scr %x' % fn(s) for s in m.get('screens', []) if s in at]
        # The screens' descriptors are the firmware's proxies on the board: not part of the module here.
        # So are the calls the firmware makes by name (ls_mod_stubs.c): no holder when kept as an address.
        cut = {fn(s): SCREEN for s in m.get('screens', []) if s in at}
        cut.update({fn(s): 1 for s in m.get('syms', []) if s in at})
        for x, n, k in sorted(set(rows)):
            for c in [c for c in sorted(cut) if x <= c < x + n]:
                if c > x:
                    out.append('rng %s %x %x' % (k, x, c - x))
                x, n = c + cut[c], x + n - c - cut[c]
            if n > 0:
                out.append('rng %s %x %x' % (k, x, n))
    plan = build / 'mod_unload.txt'
    plan.write_text('\n'.join(out) + '\n')
    env = dict(os.environ, LSSIM_UNLOAD=str(plan), LSSIM_UNLOAD_ROUNDS=a.rounds)
    if a.only:
        env['LSSIM_UNLOAD_ONLY'] = a.only
    r = subprocess.run([str(exe), 'home', *(['-e'] if a.empty else [])], cwd=FW / 'bench', env=env, capture_output=True, text=True, errors='replace')

    def name(rva):
        v, best = rva + base, None
        for addr, n in syms:
            if addr > v:
                break
            best = (addr, n)
        return '%s+0x%x' % (best[1], v - best[0]) if best else hex(rva)
    bad = 0
    for l in r.stdout.splitlines():
        if not l.startswith('unload:'):
            continue
        l = re.sub(r'static ([0-9a-f]+)', lambda m: name(int(m.group(1), 16)), l)
        print(re.sub(r'value ([0-9a-f]+)', lambda m: '-> ' + name(int(m.group(1), 16)), l))
        bad |= ' gone 0 ' in l and 'stays by' not in l and (not a.only or a.only in l)
    if 'unload: done' not in r.stdout:
        print('unload: lssim ended with %#x in %s' % (r.returncode & 0xffffffff, (r.stderr.splitlines() or ['?'])[-1]))
        bad = 1
    return int(bad)


if __name__ == '__main__':
    sys.exit(main())
