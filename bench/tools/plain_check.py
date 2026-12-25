#!/usr/bin/env python3
"""plain_check.py ELF [--list]   does every buffer say whether it can hold an address?

Before a closed app leaves memory, all of it is searched for addresses into the app. A buffer of
numbers holds some by chance, and one is enough to keep the app, so whoever allocates it says
ls_mem_plain() (lakeshark/core/ls_mem_plain.h). The other way round, a buffer that is marked and does
hold an address lets an app go that is still in use, and the board crashes. The heap cannot know;
the compiler does. For every x = heap_caps_malloc(...) in PSRAM this asks gdb for the type of x in the
debug data of a linked firmware of this tree, looks through its structs, and is red (exit 1) when

  - the type can hold no address and the buffer is not marked, or
  - the type can hold one (or is void) and the buffer is marked, unless MARKED says why.

The same for variables: LS_PLAIN_STATIC() puts address and length in a table of the firmware. Red is one
whose type can hold an address, a task's stack, and an entry no mark in the source accounts for. Not red,
only listed: variables of LARGE bytes and more without a mark whose type holds no address (--statics: all).

Exit 2: the check itself did not work. It cannot judge bytes (data, or memory carved up later),
allocators that return void *, and files that are only in app modules, which have no debug data:
--list shows them. There `mod why all` on the board tells."""
import glob
import itertools
import json
import os
import re
import shutil
import struct
import subprocess
import sys

try:
    import gdb
except ImportError:
    gdb = None

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))).replace('\\', '/')
LARGE = 32768           # an unmarked variable of numbers or text from here on is worth a look
SMALL = 1024            # one struct below this is not worth a place in the table

# marked although the type is void or has an address: (file, what is allocated): why that is right
ENGINE = ('the map engine puts features, paths and names there: addresses inside its own arenas and caches, or of the map '
          'file they came from, which ls_cartocore.c holds itself. No function, and no app hands it data')
MARKED = {
    ('components/apps/tui/ls_cartocore.c', 'next->directory'): 'bytes of the map file, read_dir() only',
    ('components/apps/tui/ls_cartocore.c', 'next->staging'): 'bytes of the map file, one packed tile',
    ('components/apps/tui/ls_cartocore_render.h', 's->decoded_memory'): 'unpacked tiles; the address of their source is a key that is only compared',
    ('components/apps/tui/ls_cartocore_render.h', 's->memory'): ENGINE,
    ('components/apps/tui/ls_cartocore_render.h', 's->hot_memory'): ENGINE,
    ('components/apps/tui/ls_cartocore_render.h', 's->cell_memory'): ENGINE,
    ('components/apps/tui/ls_cartocore_render.h', 's->idle_memory'): ENGINE,
    ('components/apps/tui/ls_slide_ui.c', 'S.lent[got]'): 'pixels of the pictures',
    ('components/apps/tui/ls_mod.c', 's'): "the search's own notes, which must not find themselves",
    ('components/apps/tui/ls_mod.c', 'l'): "the search's own notes, which must not find themselves",
}
# variables, the same: (file, variable)
MARKED_VARIABLES = {
    ('components/apps/tui/ls_lap.c', 'catalog'): "an app's file is read up to its icon, the functions in the type stay empty",
    ('components/apps/tui/ls_tui.c', 's_inval_by'): "who asked for a new picture last: 'tui cost' prints the number, nobody goes there",
}
# not marked although the type holds no address: why
UNMARKED = {
    ('components/apps/tui/ls_mod_world.c', 'w->todo'): "the search's own list, which ls_mod_world_forget() clears",
}


def sites(root):
    """(file, line, target, marked, call, the type it was declared with) of every allocation in PSRAM."""
    out = subprocess.run(['git', '-C', root, 'grep', '-lE', r'heap_caps_\w*alloc\w*\s*\(', '--', 'main', 'components'],
                         capture_output=True, text=True).stdout.split('\n')
    for f in filter(re.compile(r'\.(c|cpp|h|inc)$').search, out):
        text = open(os.path.join(root, f), encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
        yield from in_file(f, text)


def in_file(f, text):
    code = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"', lambda m: re.sub(r'[^\n]', ' ', m[0]), text, flags=re.S)
    for m in re.finditer(r'\bheap_caps_(?:malloc|calloc|aligned_alloc|aligned_calloc|realloc|malloc_prefer|calloc_prefer)\s*\(', code):
        depth, i = 1, m.end()
        while depth and i < len(code):
            depth += {'(': 1, ')': -1}.get(code[i], 0)
            i += 1
        call = code[m.start():i]
        if 'SPIRAM' not in call and ('MALLOC_CAP' in call or 'INTERNAL' in call or 'DMA' in call):
            continue
        begin = max(code.rfind(c, 0, m.start()) for c in ';{}\n' if c != '\n')
        before = code[begin + 1:m.start()]
        if before.lstrip().startswith('#define'):
            continue
        t = re.search(r'([A-Za-z_][\w.\->]*(?:\[[^\]]*\][\w.\->]*)*)\s*=\s*([^=]*)$', before)
        line = code.count('\n', 0, m.start()) + 1
        if not t:
            yield f, line, None, 'ls_mem_plain' in before, call, None
            continue
        named = re.compile(r'\bls_mem_plain\s*\(\s*%s\s*\)' % re.escape(t[1]))
        said = re.findall(r'\b((?:unsigned )?[A-Za-z_]\w*)\s*\*\s*(?:[\w ,=*]*,\s*\*\s*)?%s\b\s*[=;,\[]' % re.escape(t[1]), code[:m.start()])
        yield f, line, t[1], 'ls_mem_plain' in t[2] or bool(named.search(code)), call, said[-1] if said else None


def statics(root):
    """(file, line, what) of every LS_PLAIN_STATIC in the source."""
    out = subprocess.run(['git', '-C', root, 'grep', '-nE', r'^\s*LS_PLAIN_STATIC\(', '--', 'main', 'components'],
                         capture_output=True, text=True).stdout.split('\n')
    for l in filter(None, out):
        f, line, text = l.split(':', 2)
        if not f.endswith(('.py', 'ls_mem_plain.h')):
            yield f, int(line), re.search(r'LS_PLAIN_STATIC\(([^;]*)\);', text)[1].strip()


def elf(path):
    """Variables (address, size, name) in RAM, and the table of the marked ones (address, size); None: it has no table."""
    b = open(path, 'rb').read()
    shoff, = struct.unpack_from('<I', b, 32)
    size, count, _ = struct.unpack_from('<HHH', b, 46)
    sec = [struct.unpack_from('<10I', b, shoff + i * size) for i in range(count)]
    var, edge = [], {}
    for s in sec:
        if s[1] != 2:           # .symtab
            continue
        names = sec[s[6]][4]
        for at in range(s[4], s[4] + s[5], 16):
            n, value, length, info, _, where = struct.unpack_from('<IIIBBH', b, at)
            name = b[names + n:b.index(b'\0', names + n)].decode(errors='replace')
            if name in ('_ls_plain_statics_start', '_ls_plain_statics_end'):
                edge[name[18:]] = value
            if info & 15 == 1 and length and where < count and sec[where][2] & 1:      # an object that can be written
                var.append((value, length, name))
    if len(edge) != 2:
        return var, None
    for s in sec:
        if s[1] == 1 and s[3] <= edge['start'] and edge['end'] <= s[3] + s[5]:
            at = s[4] + edge['start'] - s[3]
            return var, [struct.unpack_from('<II', b, at + i) for i in range(0, edge['end'] - edge['start'], 8)]
    return var, []


# ---------------------------------------------------------------- inside gdb

def address_in(t):
    """How the type gets to an address ('' for none), and whether it has a union."""
    name, union = str(t), False
    if re.search(r'\bu?intptr_t\b', name):
        return name, False
    t = t.strip_typedefs().unqualified()
    if t.code in (gdb.TYPE_CODE_PTR, gdb.TYPE_CODE_FUNC, gdb.TYPE_CODE_VOID, gdb.TYPE_CODE_REF):
        return name, False
    if t.code == gdb.TYPE_CODE_ARRAY:
        return address_in(t.target())
    if t.code in (gdb.TYPE_CODE_STRUCT, gdb.TYPE_CODE_UNION):
        union = t.code == gdb.TYPE_CODE_UNION
        if not t.fields():
            return name + ', not known here', union
        for f in t.fields():
            if hasattr(f, 'bitpos') and not f.is_base_class or f.is_base_class:
                at, u = address_in(f.type)
                union |= u
                if at:
                    return (f.name or '?') + ': ' + at, union
    return '', union


def stack_in(t):
    return 'StackType_t' in str(t)


def type_of(f, line, target):
    parts = re.split(r'->|\.', re.sub(r'\[[^\]]*\]', '[]', target))
    first = parts[0].replace('[]', '')
    why = 'no code at this line'
    for near in (0, 1, 2, -1, 3, 4):
        try:
            places = gdb.decode_line('%s:%d' % (f.rsplit('/', 1)[-1], line + near))[1] or ()
        except gdb.error as e:
            return None, str(e).split('.')[0]
        for s in places:
            if not s.symtab or not s.pc or not s.symtab.filename.replace('\\', '/').endswith(f):
                continue
            block, sym = gdb.block_for_pc(s.pc), None
            if block:
                sym = gdb.lookup_symbol(first, block)[0]
            if not sym:
                sym = next((y for b in (s.symtab.static_block(), s.symtab.global_block()) for y in b if y.name == first), None)
            if not sym:
                why = 'no variable ' + first
                continue
            t = sym.type
            for i, p in enumerate(parts):
                if i:
                    t = t.strip_typedefs()
                    if t.code == gdb.TYPE_CODE_PTR:
                        t = t.target().strip_typedefs()
                    t = next((x.type for x in t.fields() if x.name == p.replace('[]', '')), None)
                    if t is None:
                        return None, 'no member ' + p
                if p.endswith('[]'):
                    t = t.strip_typedefs().target()
            t = t.strip_typedefs()
            return (t.target(), '') if t.code == gdb.TYPE_CODE_PTR else (None, 'no pointer')
    return None, why


def placed(sym):
    """(address, type) of a variable with a fixed place."""
    try:
        if sym and sym.is_variable and sym.addr_class == gdb.SYMBOL_LOC_STATIC:
            return int(sym.value().address), sym.type
    except gdb.error:
        pass
    return None, None


def of_scope(name):
    for s in gdb.lookup_static_symbols(name) + [gdb.lookup_global_symbol(name)]:
        a, t = placed(s)
        if a:
            yield a, t, s.symtab.filename.replace('\\', '/') if s.symtab else ''


def bare(name):
    return re.sub(r'\.\d+$', '', re.sub(r'\.(lto_priv|constprop).*$', '', name))


def in_functions(f, line, name):
    """The same for a variable of the function around a line, wherever its code went."""
    for near in range(0, 60):
        try:
            places = gdb.decode_line('%s:%d' % (f.rsplit('/', 1)[-1], line + near))[1] or ()
        except gdb.error:
            return
        for s in places:
            block = gdb.block_for_pc(s.pc) if s.pc else None
            a, t = placed(gdb.lookup_symbol(name, block)[0]) if block else (None, None)
            if a:
                yield a, t, f


def marked_type(f, line, what, table):
    """(address, type) of what a mark names. Several of one name: the one that is in the table."""
    parts = what.split('.')
    for a, t, _ in itertools.chain(of_scope(parts[0]), in_functions(f, line, parts[0])):
        for p in parts[1:]:
            t = t.strip_typedefs()
            m = next((x for x in t.fields() if x.name == p), None) if t.code == gdb.TYPE_CODE_STRUCT else None
            if m is None:
                break
            a, t = a + m.bitpos // 8, m.type
        else:
            if (a, t.sizeof) in table:
                return a, t
    return None, None


def declared(text, line, name):
    """The type a variable was given, from the source right before its mark; None: not to be read off."""
    for l in reversed(text.split('\n')[max(0, line - 12):line]):
        m = re.search(r'\bstatic\b([\w\s]*?)\b\w+\s*[\[;,=].*', l)
        if m and re.search(r'\b%s\s*[\[;,=]' % re.escape(name), l[m.start(1):]) and '*' not in l.split('/*')[0]:
            return ' '.join(w for w in m[1].split() if not w.isupper() and w not in ('const', 'volatile'))
    return None


def of_the_source(root, mark, names, seen):
    """gdb does not know the variables of a function that was built in elsewhere: the type its source names,
    and the entry of the table with the variable's name and a size that fits."""
    t = declared(open(os.path.join(root, mark['f']), encoding='utf-8', errors='replace').read(), mark['line'], mark['what'])
    try:
        t = t and gdb.lookup_type(t)
    except gdb.error:
        return
    for a, n, name in names if t else ():
        if a not in seen and bare(name) == mark['what'] and n >= t.sizeof and n % t.sizeof == 0:
            seen.add(a)
            mark.update(address=a, type=str(t), at=address_in(t)[0], stack=stack_in(t))
            return


def statics_in_gdb(job):
    table = {tuple(e) for e in job['table']}
    marks, large = [], []
    for f, line, what in job['marks']:
        a, t = marked_type(f, line, what, table)
        row = dict(f=f, line=line, what=what, address=a)
        if a:
            row.update(type=str(t), at=address_in(t)[0], stack=stack_in(t))
            table.discard((a, t.sizeof))        # the next mark is another variable
        marks.append(row)
    seen = {m['address'] for m in marks}
    for m in marks:
        if not m['address']:
            of_the_source(job['root'], m, job['names'], seen)
    for a, n, name in job['names']:     # written by a generator (a font's tables): the entry leads to the variable itself
        if a not in seen:
            for x, t, f in of_scope(bare(name)):
                if x == a:
                    marks.append(dict(f=f.rsplit('/', 1)[-1], line=0, what=bare(name), address=a, type=str(t), at=address_in(t)[0], stack=stack_in(t)))
                    break
    known = {}
    for a, n, name in job['large']:
        base = bare(name)
        if a not in known:
            known.update({x: (t, f) for x, t, f in of_scope(base)})
        if a in known:
            t, f = known[a]
            at, union = address_in(t)
            large.append(dict(address=a, size=n, name=base, type=str(t).split('{')[0].strip(), f=f, at=at, union=union, stack=stack_in(t)))
    return dict(marks=marks, large=large)


def in_gdb():
    out = []
    if 'PLAIN_STATICS' in os.environ:
        job = json.load(open(os.environ['PLAIN_STATICS']))
        json.dump(statics_in_gdb(job), open(os.environ['PLAIN_STATICS'] + '.out', 'w'))
    for f, line, target, marked, call, said in json.load(open(os.environ['PLAIN_IN'])):
        t, why = type_of(f, line, target) if target else (None, 'returned or passed on')
        if t is None and said:          # not in this image. A struct's name says nothing: other files have one of that name
            try:
                t = gdb.lookup_type(said)
                t = t if t.strip_typedefs().code in (gdb.TYPE_CODE_INT, gdb.TYPE_CODE_FLT) else None
            except gdb.error:
                pass
        row = dict(f=f, line=line, target=target, marked=marked, call=call, why=why)
        if t is not None:
            at, union = address_in(t)
            row.update(type=str(t), size=t.sizeof, at=at, union=union)
        out.append(row)
    json.dump(out, open(os.environ['PLAIN_OUT'], 'w'))


# ---------------------------------------------------------------- the verdict

def judge(r):
    """(kind, is it red)"""
    key = (r['f'], r['target'])
    if 'type' not in r:
        return 'marked, type not known' if r['marked'] else 'not known', False
    if r['marked']:
        return ('MARKED, BUT CAN HOLD AN ADDRESS', key not in MARKED) if r['at'] else ('marked', False)
    if r['at']:
        return 'can hold an address', False
    if r['size'] == 1:
        return 'bytes', False
    if r['union']:
        return 'a union, not marked', False
    one = re.search(r'malloc\w*\(\s*sizeof\b[^,*]*(\*\s*[\w.\->]+\s*\)?)?[^,*+]*,|calloc\w*\(\s*1\s*,\s*sizeof|calloc\w*\(\s*sizeof[^,]*,\s*1\s*,', r['call'])
    if one and r['size'] < SMALL:
        return 'small', False
    return ('NOT MARKED, HOLDS NO ADDRESS', key not in UNMARKED)


def judge_statics(job, got, every=False):
    """What is wrong with the marks of variables, and what else there is to say."""
    red, say, seen = [], [], set()
    for m in got['marks']:
        if not m['address']:
            continue
        seen.add(m['address'])
        if m['stack'] or m['at'] and (m['f'], m['what']) not in MARKED_VARIABLES:
            red.append('%s:%d: MARKED, BUT %s: %s %s%s' % (m['f'], m['line'], 'A STACK' if m['stack'] else 'CAN HOLD AN ADDRESS',
                                                         m['what'], m['type'][:60], ' <- ' + m['at'] if m['at'] else ''))
    for a, n in job['table']:
        if a not in seen:
            red.append('0x%x, %d bytes: MARKED, BUT ITS TYPE IS NOT FOUND' % (a, n))
    covered = sum(n for _, n in job['table'])
    free = [v for v in got['large'] if not v['at'] and not v['stack'] and not v['union'] and
            not any(a < v['address'] + v['size'] and v['address'] < a + n for a, n in job['table'])]
    for v in sorted(free, key=lambda v: -v['size']):
        if every or v['size'] >= LARGE:
            say.append('%s: %s, %d bytes, %s: no address in it, not marked' % (v['f'].split('/components/')[-1], v['name'], v['size'], v['type'][:40]))
    absent = sum(not m['address'] for m in got['marks'])
    say.append('plain_check: %d variables marked, %d KB%s; %d of 1 KB and more could be, %d KB' % (
        len(job['table']), covered >> 10, ', %d marks are not in this image' % absent if absent else '', len(free), sum(v['size'] for v in free) >> 10))
    return red, say


def find_gdb():
    for name in ('riscv32-esp-elf-gdb',):
        if shutil.which(name):
            return shutil.which(name)
    tools = os.environ.get('IDF_TOOLS_PATH', 'C:/Espressif')
    found = sorted(glob.glob(tools + '/tools/riscv32-esp-elf-gdb/*/*/bin/riscv32-esp-elf-gdb-3.11*') +
                   glob.glob(tools + '/tools/riscv32-esp-elf-gdb/*/*/bin/riscv32-esp-elf-gdb*'), key=lambda p: ('3.11' not in p, p))
    return found[0] if found else None


def main(argv):
    if not argv or argv[0].startswith('-') or not os.path.isfile(argv[0]):
        print(__doc__)
        return 2
    prog = find_gdb()
    if not prog:
        print('plain_check: no riscv32-esp-elf-gdb')
        return 2
    import tempfile
    root = os.environ.get('PLAIN_ROOT', ROOT)
    with tempfile.TemporaryDirectory() as d:
        env = dict(os.environ, PLAIN_IN=d + '/in.json', PLAIN_OUT=d + '/out.json', PYTHONDONTWRITEBYTECODE='1')
        env.pop('PYTHONHOME', None)
        every = list(sites(root))
        json.dump(every, open(env['PLAIN_IN'], 'w'))
        var, table = elf(argv[0])
        job = dict(root=root, marks=list(statics(root)), table=table or [], large=[v for v in var if v[1] >= SMALL],
                   names=[v for v in var if v[:2] in set(table or [])])
        env['PLAIN_STATICS'] = d + '/statics.json'
        json.dump(job, open(env['PLAIN_STATICS'], 'w'))
        r = subprocess.run([prog, '-nx', '-batch', '-ex', 'set pagination off', '-x', os.path.abspath(__file__), argv[0]],
                           env=env, capture_output=True, text=True, errors='replace')
        if not os.path.isfile(env['PLAIN_OUT']):
            print('plain_check: gdb did not finish\n' + (r.stdout + r.stderr)[-2000:])
            return 2
        rows = json.load(open(env['PLAIN_OUT']))
        got = json.load(open(env['PLAIN_STATICS'] + '.out'))
    kinds, red = {}, 0
    wrong, say = judge_statics(job, got, '--statics' in argv)
    print('\n'.join(wrong + say))
    if table is None and job['marks']:
        print('plain_check: this firmware has no table of marked variables')
    red += len(wrong)
    for row in rows:
        kind, bad = judge(row)
        red += bad
        kinds.setdefault(kind, []).append((bad, row))
    for kind, some in sorted(kinds.items()):
        shown = [r for bad, r in some if bad or '--list' in argv]
        for r in shown:
            print('%s:%d: %s: %s %s%s' % (r['f'], r['line'], kind, r['target'] or r['call'][:50], r.get('type', r['why']), ' <- ' + r['at'] if r.get('at') else ''))
    known = sum('type' in r for r in rows)
    print('plain_check: %d allocations, %s' % (len(rows), ', '.join('%d %s' % (len(v), k.lower()) for k, v in sorted(kinds.items()))))
    if known < 200 or known < len(rows) // 3:
        print('plain_check: the type of only %d is known: is this ELF of this tree, with debug data?' % known)
        return 2
    print('plain_check: ' + ('%d RED' % red if red else 'ok'))
    return 1 if red else 0


if gdb and 'PLAIN_IN' in os.environ:
    in_gdb()
elif __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
