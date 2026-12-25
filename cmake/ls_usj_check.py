"""ls_usj_check.py OBJDUMP ELF [BASE]: fails the build when a finished image fills the USB
Serial/JTAG send buffer by read-modify-write. The data register (BASE + 0) gives out a received
character on every read, so such a write loses input; see cmake/ls_usj_txfifo.h. An SDK update
that brings the old code back is caught here. BASE is 0x500d2000, the ESP32-P4."""
import re
import subprocess
import sys

FUNC = re.compile(r'^[0-9a-f]+ <(.+)>:$')
INSN = re.compile(r'^\s*([0-9a-f]+):\t(\S+)(?:\t([^#<]*))?')
MEM = re.compile(r'^(\w+),(-?\d+)\((\w+)\)$')
NO_RESULT = re.compile(r'^(s[bhw]|fs[wd]|c\.sw|b\w+|j|jr|ret|nop|fence|ecall|ebreak|mret)$')


def scan(lines, base):
    hi = '0x%x' % (base >> 12)
    seen, bad, writers = False, [], []
    fn, regs, loads = '', set(), []
    for line in lines:
        m = FUNC.match(line)
        if m:
            fn, regs, loads, seen = m[1], set(), [], True
            continue
        m = INSN.match(line)
        if not m:
            continue
        at, op, args = int(m[1], 16), m[2], (m[3] or '').strip().replace(' ', '')
        k = MEM.match(args)
        if k and int(k[2]) == 0 and k[3] in regs:
            if op in ('lw', 'lbu', 'lb', 'lhu', 'lh'):
                loads.append((at, k[1]))
            elif op in ('sw', 'sb', 'sh'):
                writers.append(fn)
                # a character received goes to a buffer first; one read just to be written back does not
                if loads and at - loads[-1][0] <= 40:
                    bad.append('%s at 0x%x (read at 0x%x)' % (fn, at, loads[-1][0]))
        if k and int(k[2]) == 0 and op == 'sb' and k[3] not in regs:
            loads = []
        if NO_RESULT.match(op):
            continue
        p = args.split(',')
        if op == 'lui' and len(p) == 2 and p[1] == hi:
            regs.add(p[0])
        elif op == 'mv' and len(p) == 2 and p[1] in regs:
            regs.add(p[0])
        elif op in ('jal', 'jalr') or op.startswith('cm.'):
            regs = {r for r in regs if r[0] == 's'}      # a call keeps only the saved registers
        elif p[0] in regs and not (k and k[3] in regs and k[1] not in regs):
            regs.discard(p[0])
    return seen, bad, writers


def main():
    objdump, elf = sys.argv[1:3]
    base = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x500d2000
    p = subprocess.Popen([objdump, '-d', '--no-show-raw-insn', elf], stdout=subprocess.PIPE, text=True, errors='replace')
    seen, bad, writers = scan((x.rstrip('\r\n') for x in p.stdout), base)
    if p.wait() or not seen:
        print('USB console check: %s could not be read' % elf)
        return 1
    if bad:
        print('USB console check: these read the USB data register to write it, which loses received characters:')
        for b in bad:
            print('   ' + b)
        return 1
    print('USB console check: %d writers, none reads the register first (%s)' % (len(writers), ', '.join(sorted(set(writers))) or 'no USB console'))
    return 0


if __name__ == '__main__':
    sys.exit(main())
