"""How deep the firmware's own calls go on the stack, read from a firmware image's machine code.

    python app-sdk/tools/fwstack.py BUILD_DIR/lakeshark.elf [ANOTHER.elf ...] [--show NAME...]

A call an app makes runs on the app's stack, and an app runs on the screen task's. This adds up the frames below
every call apps may use and above every app function the board calls, and writes app-sdk/stack.json, which
`lsdk build` counts with (stackuse.py). Run it on the images of the releases apps are meant to run on, of the board with the smallest screen
task: the deepest of them counts. Under a call the newest image does not have, an older one is asked.

Left out: what only runs to report a failure (esp_log, assert), the first creation of a C library lock, and the part
of sin() for angles past a million. Not to
be followed: a call through a pointer, a recursion, an array sized at run time; "open" lists the calls that have one.
"""
import argparse
import glob
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

SDK = Path(__file__).resolve().parents[1]
FW = SDK.parent
HEAD = re.compile(r'^([0-9a-f]+) <(.+)>:$')
LINE = re.compile(r'^\s*([0-9a-f]+):\s+(\S+)\s*(.*)$')
CALL = re.compile(r'R_RISCV_(?:CALL|CALL_PLT|JAL)\s+([\w.$]+)')
SAVE = re.compile(r'(?:<|\s)__riscv_(save|restore)_(\d+)')
TARGET = re.compile(r'([0-9a-f]+) <([^>+]+)(\+0x[0-9a-f]+)?>')
DECIMALS = {'_dtoa_r', '__cvt', '_ldtoa_r'}
PRINTF = re.compile(r"_?(sv|v)?(sn|f|s|as|asn)?i?printf(_r)?'*|_printf_(float|common|i)'*")
DECIMAL = re.compile(rb"%[-+ #0']*(\d+|\*)?(\.(\d+|\*)?)?l?[aAeEfFgG]")
FAILURE = {'esp_log', 'esp_log_va', 'esp_log_write', 'esp_log_writev', 'abort', '__assert_func', 'esp_system_abort',
           'panic_abort', '_esp_error_check_failed', 'lock_init_generic',
           '__kernel_rem_pio2'}            # sin() and cos() of angles past a million
# The board's way into an app: direct calls down from tui_task, then these, joined by a pointer.
WAY = {'draw': ('ls_tui_router_draw', 'draw'), 'key': ('ls_tui_router_key', 'key'), 'touch': ('ls_tui_router_touch', 'touch'),
       'enter': ('poll_selected',), 'leave': ('poll_selected', 'close_active'), 'tick': ('poll_selected',)}      # the service's tick is called in it


class Code:
    """frame[f]; blind[f] = calls through a pointer; calls[f] = {(address or name, text): f's frame is still there}.
    text is what the call hands over to be printed: 'plain' without a decimal, 'decimal', or None, not known."""

    def __init__(self):
        self.frame, self.calls, self.blind, self.at, self.alias, self.image = {}, {}, {}, {}, {}, []

    def read(self, elf, objdump, fill=False, module=False):
        run = lambda *a: subprocess.Popen([objdump, *a, str(elf)], stdout=subprocess.PIPE, text=True, errors='replace')
        if not module:
            raw = Path(elf).read_bytes()
            at, size, n = struct.unpack_from('<I', raw, 28)[0], *struct.unpack_from('<HH', raw, 42)
            for i in range(n):
                kind, off, va, _, there = struct.unpack_from('<5I', raw, at + i * size)
                if kind == 1:
                    self.image.append((va, raw[off:off + there]))
            for line in run('-t').stdout:
                m = re.match(r'([0-9a-f]+) .{7} \S+\s+[0-9a-f]+ (?:\.hidden )?(\S+)$', line)
                if m:
                    self.alias.setdefault(m[2], int(m[1], 16))
        f, depth, regs, wait = None, 0, {}, None
        for line in run('-dr' if module else '-d', '--no-show-raw-insn').stdout:
            m = HEAD.match(line)
            if m and m[2].startswith('.L'):         # a jump's target inside f
                regs = {}
                continue
            if m:
                f, addr, depth, regs, wait = m[2], int(m[1], 16), 0, {}, None
                if fill and addr in self.at:
                    f = None
                    continue
                while f in self.frame:              # two statics of one name
                    f += "'"
                if not module:
                    self.at[addr] = f
                self.frame[f], self.calls[f], self.blind[f] = 0, {}, 0
                continue
            r = f and SAVE.search(line)              # __riscv_save_N comes back with N registers on the stack
            if r:
                if r[1] == 'save':
                    depth += 16 * (int(r[2]) // 4 + 1)
                    self.frame[f] = max(self.frame[f], depth)
                wait = 'done' if module and 'R_RISCV_CALL' in line else None
                continue
            r = f and module and CALL.search(line)
            if r:                                   # the jalr after it is this call, or the jal before it was
                self.calls[f][r[1], None] = 1
                wait = 'done' if 'JAL' in line else r[1]
                continue
            m = f and LINE.match(line)
            if not m:
                continue
            op, a = m[2].removeprefix('c.'), m[3].split('#')[0].strip()
            arg = [x.strip() for x in a.split(',')]
            grow = 0
            if op in ('addi', 'addi16sp') and arg[0] == 'sp' and (len(arg) == 2 or arg[1] == 'sp'):
                grow = -int(arg[-1], 0)
            elif op == 'cm.push':
                grow = -int(a.rsplit(',', 1)[1], 0)
            elif op in ('add', 'sub') and arg[0] == 'sp':
                n = regs.get(arg[-1])
                if n is None:
                    self.blind[f] += 1
                else:
                    grow = -n if op == 'add' else n
            elif op == 'li':
                regs[arg[0]] = int(arg[1], 0)
            elif op == 'lui':
                n = int(arg[1], 0)
                regs[arg[0]] = (n << 12) - ((n >> 19) << 32)
            elif op == 'mv' and arg[1] in regs:
                regs[arg[0]] = regs[arg[1]]
            elif op == 'addi' and '# ' in m[3]:
                regs[arg[0]] = int(m[3].split('# ')[1].split()[0], 16)
            elif op == 'addi' and arg[-2] in regs and re.fullmatch(r'-?\w+', arg[-1]):
                regs[arg[0]] = regs[arg[-2]] + int(arg[-1], 0)
            elif arg[0] in regs and op[0] not in 'bs':
                del regs[arg[0]]
            if grow > 0:
                depth += grow
                self.frame[f] = max(self.frame[f], depth)
            if op in ('jal', 'jalr', 'j', 'jr', 'tail', 'call', 'cm.jalt', 'cm.jt') or op[0] == 'b':
                if wait:
                    if op in ('jr', 'jalr') and wait != 'done' and (op == 'jr' or arg[0] == 'zero'):
                        self.calls[f][wait, None] = 0
                    wait = None
                    if op in ('jr', 'jalr'):
                        continue
                t = TARGET.search(m[3])
                away = op in ('j', 'jr', 'tail', 'cm.jt') or op[0] == 'b' or arg[0] == 'zero'
                if t and not t[3] and not module:
                    if not (away and t[2] == f):
                        to = int(t[1], 16), self.printed(regs, PRINTF.fullmatch(t[2]))
                        self.calls[f][to] = max(self.calls[f].get(to, 0), 0 if away else 1)
                elif not t and op in ('jalr', 'cm.jalt') and not away:
                    self.blind[f] += 1
                if not away and op[0] != 'b':
                    for x in [x for x in regs if x[0] in 'at']:
                        del regs[x]

    def printed(self, regs, printf):
        said = None
        for x in ('a0', 'a1', 'a2', 'a3', 'a4', 'a5'):
            for va, data in self.image if x in regs else ():
                if va <= regs[x] < va + len(data):
                    text = data[regs[x] - va:][:400].split(b'\0')[0].replace(b'%%', b'')
                    if DECIMAL.search(text):
                        return 'decimal'
                    if text.isascii() and (b'%' in text or printf and len(text) > 1):
                        said = 'plain'
        return said

    def name(self, to):
        if isinstance(to, int):
            return self.at.get(to)
        return to if to in self.frame else self.at.get(self.alias.get(to))

    def deep(self, f, skip=frozenset(), memo=None, way=(), text='decimal'):
        """(bytes, [(function, frame)], {what could not be followed}) of f and all below it; text: what it is given to print."""
        memo = {} if memo is None else memo
        if (f, text) in memo:
            return memo[f, text]
        if f in way:
            return 0, [], {'recursion ' + f}
        best, chain, notes = 0, [], {'pointer in ' + f} if self.blind[f] else set()
        inside = PRINTF.fullmatch(f)
        for (to, given), kept in self.calls[f].items():
            g = self.name(to)
            if g is None or g in skip or text == 'plain' and inside and g in DECIMALS:
                continue
            given = given or (text if inside or PRINTF.fullmatch(g) else 'decimal')
            n, c, m = self.deep(g, skip, memo, way + (f,), given)
            n -= 0 if kept else min(n, self.frame[f])       # a jump out: f's own frame is gone by then
            notes = notes | m
            if n > best:
                best, chain = n, c
        out = self.frame[f] + best, [(f, self.frame[f])] + chain, notes
        if not any(x[10:] in way for x in notes if x.startswith('recursion ')):
            memo[f, text] = out
        return out

    def called(self, name, calling=None):
        """The function of that name in the source, whatever the compiler made of the name."""
        found = [f for f in self.frame if re.fullmatch(r"(_ZL?\d+)?%s(P?v|\.[\w.]+)?'*" % re.escape(name), f)]
        if calling:
            found = [f for f in found if any((self.name(t[0]) or '').startswith(calling) for t in self.calls[f])]
        if len(found) != 1:
            raise SystemExit('%s: %s in this image, WAY needs another look' % (name, found or 'not found'))
        return found[0]

    def down(self, top, to):
        """The longest way of direct calls from top to the function `to`: [(function, frame)]."""
        up = {}
        for f, c in self.calls.items():
            for t in c:
                up.setdefault(self.name(t[0]), set()).add(f)

        def climb(f, way):
            if f == top:
                return [(f, self.frame[f])]
            ways = [w for g in up.get(f, ()) if g not in way for w in [climb(g, way | {f})] if w]
            return max(ways, key=lambda w: sum(n for _, n in w)) + [(f, self.frame[f])] if ways else None
        return climb(to, frozenset())


def objdump():
    sys.path.insert(0, str(SDK))
    import lap
    cc = lap.compiler()
    return str(cc.with_name(cc.name.replace('gcc', 'objdump')))


def measure(elf, modules, rom, dump, show):
    """What one image says, in the shape of stack.json."""
    code = Code()
    code.read(elf, dump)
    code.read(rom, dump, fill=True)
    for m in ('lap3d', 'lapkit'):           # calls the firmware keeps in modules (ls_lap_resolve)
        for o in sorted((Path(modules) if modules else Path(elf).parent / 'ls_modules').glob(m + '/*.o')):
            code.read(o, dump, module=True)
    table = (FW / 'components/apps/tui/ls_lap_exports.inc').read_text(encoding='utf-8')
    whole, calls, less, opened = {}, {}, {}, []
    for name, fn in re.findall(r'EXPORT\("(\w+)", (\w+)\)', table):
        f = code.name(fn) or next((x for x in code.frame if x.startswith(fn + '.')), None)
        if not f:
            continue
        n, chain, notes = code.deep(f, FAILURE, whole)
        calls[name] = n
        if name in ('snprintf', 'vsnprintf'):
            less[name] = code.deep(f, FAILURE, whole, (), 'plain')[0]
        if notes:
            opened.append(name)
        if show is not None and name in show:
            print('%s %d: %s' % (name, n, ' > '.join('%s %d' % c for c in chain)))
            print('    not followed: ' + (', '.join(sorted(notes)) or 'nothing'))
    entry, task = {}, code.called('tui_task')
    for kind, (first, *rest) in WAY.items():
        way = [('vPortTaskWrapper', code.frame.get('vPortTaskWrapper', 0))] + code.down(task, code.called(first))
        for r in rest:
            f = code.called(r, 'before' if r in ('draw', 'key', 'touch') else None)
            way += (code.down(way[-1][0], f) or [None, (f, code.frame[f])])[1:]      # through a pointer when no call leads there
        entry[kind] = sum(n for _, n in way)
        if show is not None:
            print('%s %d: %s' % (kind, entry[kind], ' > '.join('%s %d' % w for w in way)))
    for kind in ('enter', 'leave'):         # also from a tap on HOME or on the close key, through several pointers
        entry[kind] = max(entry[kind], entry['draw'])
    said = subprocess.run([dump, '-t', elf], capture_output=True, text=True).stdout
    stack = int(re.search(r'\s([0-9a-f]+) \S*s_tui_stack$', said, re.M)[1], 16)
    image = re.search(rb'\d+\.\d+\.\d+(?:-rc\d+)?-g[0-9a-f]{7,}', Path(elf).read_bytes())
    return {'images': [image[0].decode() if image else Path(elf).name], 'stack': stack, 'system': SYSTEM, 'entry': entry,
            'calls': calls, 'without_decimals': less, 'open': opened}


def main():
    p = argparse.ArgumentParser()
    p.add_argument('elf', nargs='+')
    p.add_argument('--rom', help='esp32p4_rev0_rom.elf; found with the other tools')
    p.add_argument('--modules', help='the ls_modules folder of that build; beside the image')
    p.add_argument('--show', nargs='*', help='print the chains of these calls, write nothing')
    a = p.parse_args()
    sys.setrecursionlimit(20000)
    rom = a.rom or next(iter(sorted(glob.glob('C:/Espressif/tools/esp-rom-elfs/*/esp32p4_rev0_rom.elf'), reverse=True)), None)
    if not rom:
        raise SystemExit('no ROM image: --rom esp32p4_rev0_rom.elf')
    all_ = [measure(e, a.modules, rom, objdump(), a.show) for e in a.elf]
    if a.show is not None:
        return
    out = all_[0]
    for b in all_[1:]:
        out['images'] += b['images']
        out['stack'] = min(out['stack'], b['stack'])
        out['open'] += b['open']
        for part in ('entry', 'calls', 'without_decimals'):
            for k, n in b[part].items():
                out[part][k] = max(n, out[part].get(k, 0))
    table = (FW / 'components/apps/tui/ls_lap_exports.inc').read_text(encoding='utf-8')
    out['absent'] = sorted(set(re.findall(r'EXPORT\("(\w+)"', table)) - set(out['calls']))
    out['calls'], out['open'] = dict(sorted(out['calls'].items())), sorted(set(out['open']))
    (SDK / 'stack.json').write_text(json.dumps(out, indent=1) + '\n', encoding='utf-8', newline='\n')
    print('%s: %d calls, %d absent; of %d B the board and its system take %d before draw()' %
          (', '.join(out['images']), len(out['calls']), len(out['absent']), out['stack'], out['entry']['draw'] + SYSTEM))


# What the system keeps of the stack: the registers of the task when it is interrupted (160), room for its float
# registers at the low end (132), alignment at the top (16), and 80 between that and the task's first function,
# which this cannot see in the code. Read on a board with a probe app: stack 4ff4c3a0, guard 4ff4c424, top 4ff4e390;
# free when draw() is called 6684, enter() 7180, touch() 7356, key() 7420, within 32 of what this adds up to.
SYSTEM = 160 + 132 + 16 + 80

if __name__ == '__main__':
    main()
