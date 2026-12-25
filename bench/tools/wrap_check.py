#!/usr/bin/env python3
"""wrap_check.py BUILD [ELF]   is every function we put in front of another one really there?
wrap_check.py --sources BUILD   can the optimizer take one away? Before the link, in seconds.

The linker option --wrap=f sends calls of f() to __wrap_f(). It reaches only a call that is still
open when the linker looks: when caller and f() are both in the shared optimizer (LTO), or in one
file, the call is closed before that, and __wrap_f() is thrown away as unused without a word. Two
Bluetooth guards were missing that way from 2.20.0 on.

For every --wrap in the link of the build folder:
  yes    __wrap_f is in the image, and nothing else calls f()
  no     f is in the image and __wrap_f is not, or somebody still calls f() past it (named)
         or neither is, although __wrap_f is in our source: f was joined into its caller
  -      neither is, and the guard is not ours: nobody calls f()

Whether a call is closed depends on how the optimizer cuts the program up, so any change anywhere can
lose a guard that the last image still had. --sources looks for that: f() is defined in a file with
-flto, and another file with -flto calls it by its own name. The build runs it before it links.

Exit 1 when there is a no. Two ways out, in CMakeLists.txt: the file that defines f gets -fno-lto, or
each file that calls it gets COMPILE_DEFINITIONS f=__wrap_f."""
import glob
import json
import os
import re
import subprocess
import sys

# f called past its guard on purpose: (f, caller): why
KNOWN = {
    ('esp_console_cmd_register', 'esp_console_register_help_command'): 'in the same file; registers only "help"',
    ('transport_drv_reconfigure', 'esp_hosted_reconfigure'): 'the restart timer it guards against is off in our settings (no CONFIG_ESP_HOSTED_HOST_RESTART_NO_COMMUNICATION_WITH_SLAVE)',
    ('ble_hs_hci_cmd_tx', 'ble_gap_conn_rssi'): 'only scan and connect commands are translated',
    ('ble_hs_hci_cmd_tx', 'ble_hs_hci_util_rand'): 'only scan and connect commands are translated',
    ('ble_hs_hci_cmd_tx', 'ble_hs_pvcy_add_entry'): 'only scan and connect commands are translated',
    ('heap_caps_get_info', 'heap_caps_print_heap_info'): 'in the same file; prints a table for the console',
    ('esp_random', 'esp_fill_random'): "the chip's own source, which __wrap_esp_fill_random mixes",
    ('esp_fill_random', 'ls_random_boot'): 'ls_random.c takes the first seed from the chip itself',
    ('__cxa_allocate_exception', '_ZN9__gnu_cxx7__mutex6unlockEv'): 'C++ exceptions are off, all of these only stop the board',
}


def wraps(ninja):
    """The names in the link of the image, in order."""
    m = re.search(r'^build (?!cmake_)[^\n:]+\.elf: .*?(?=\n\n|\Z)', ninja, re.S | re.M)
    return list(dict.fromkeys(re.findall(r'--wrap[=,](\w+)', m[0]))) if m else []


def plain(name):
    """Without what the optimizer adds: f.lto_priv.0, f.part.1, f.constprop.0"""
    return re.sub(r'\.(?:lto_priv|part|constprop|isra|cold|localalias|\d).*$', '', name)


def callers(lines, names):
    """{f: who jumps to it or takes its address} from objdump -d"""
    out, now = {}, ''
    want = re.compile(r'<(%s)(?:\.[\w.]+)?>' % '|'.join(map(re.escape, names)))
    for l in lines:
        if l.endswith('>:\n'):
            now = plain(l[l.index('<') + 1:-3])
            continue
        m = want.search(l) if '<' in l else None
        if m and now != m[1]:
            out.setdefault(m[1], set()).add(now)
    return out


def judge(names, have, calls, ours=()):
    """[(f, yes/no/-, why)]"""
    out = []
    for f in names:
        past = sorted(c for c in calls.get(f, ()) if c != '__wrap_' + f and (f, c) not in KNOWN)
        if '__wrap_' + f not in have:
            out.append((f, 'no', '__wrap_%s is not in the image' % f) if f in have or f in ours else (f, '-', 'nobody calls it'))
        elif past:
            out.append((f, 'no', 'still called past it by ' + ', '.join(past[:4])))
        else:
            out.append((f, 'yes', ''))
    return out


def risky(names, files, read):
    """[(f, who defines it, who calls it)] for files = {path: compiler command}, both sides with LTO and the name open"""
    lto = {p: c for p, c in files.items() if (re.findall(r'\s-f(no-)?lto\b', c) or ['no-'])[-1] == ''}
    word = re.compile(r'\b(%s)\b' % '|'.join(map(re.escape, names)))
    defs, calls = {}, {}
    for p, c in lto.items():
        text = read(p)
        if not any(f in text for f in names):
            continue
        text = re.sub(r'/\*.*?\*/|//[^\n]*', '', text.replace('\r', ''), flags=re.S)
        for f in set(word.findall(text)):
            if re.search(r'^(?!static\b)(?:[A-Za-z_][\w \t*]*[\s*])?%s\s*\([^;{}]*\)\s*\{' % f, text, re.M):
                defs.setdefault(f, []).append(p)
            elif re.search(r'(?:[^\w\s*]|\b(?:return|else|do)\b|^)\s*%s\s*\(|[=,(&]\s*%s\s*[,;)}]' % (f, f), text, re.M) and not re.search(r'-D"?%s=__wrap_%s\b' % (f, f), c):
                calls.setdefault(f, []).append(p)
    return [(f, defs[f], calls[f]) for f in names if f in defs and f in calls]


def sources(build):
    ninja = open(build + '/build.ninja', encoding='utf-8', errors='replace').read()
    names = wraps(ninja)
    files = {e['file']: e['command'] for e in json.load(open(build + '/compile_commands.json', encoding='utf-8', errors='replace'))}
    if not names or not files:
        print('wrap_check: cannot read ' + build)
        return 2
    bad = risky(names, files, lambda p: open(p, encoding='utf-8', errors='replace').read() if os.path.isfile(p) else '')
    for f, d, c in bad:
        print('wrap_check: the optimizer can join %s (%s) with %s' % (f, os.path.basename(d[0]), ', '.join(map(os.path.basename, c))))
    if bad:
        print('wrap_check: %d guards can get lost. -fno-lto for the file that defines the function, or -Df=__wrap_f for its callers.' % len(bad))
        return 1
    print('wrap_check: the sources of %d guards, ok' % len(names))
    return 0


def tool(name):
    some = sorted(glob.glob('C:/Espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-%s.exe' % name) +
                  glob.glob(os.path.expanduser('~/.espressif/tools/riscv32-esp-elf/*/riscv32-esp-elf/bin/riscv32-esp-elf-' + name)))
    return some[-1] if some else 'riscv32-esp-elf-' + name


def main(argv):
    if argv[:1] == ['--sources'] and len(argv) == 2 and os.path.isfile(argv[1] + '/build.ninja'):
        return sources(argv[1])
    if not argv or not os.path.isfile(argv[0] + '/build.ninja'):
        print(__doc__)
        return 2
    names = wraps(open(argv[0] + '/build.ninja', encoding='utf-8', errors='replace').read())
    elf = argv[1] if len(argv) > 1 else argv[0] + '/lakeshark.elf'
    nm = subprocess.run([tool('nm'), elf], capture_output=True, text=True, errors='replace').stdout
    have = {plain(p[2]) for p in map(str.split, nm.splitlines()) if len(p) == 3 and p[1] in 'tTwW'}
    if not names or not have:
        print('wrap_check: %s' % ('no --wrap in that link' if have else 'cannot read ' + elf))
        return 2
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    g = subprocess.run(['git', '-C', root, 'grep', '-hoE', r'__wrap_\w+ *\(', '--', 'main', 'components'], capture_output=True, text=True).stdout
    ours = {l[7:].rstrip(' (') for l in g.splitlines()}
    if not ours:
        print('wrap_check: cannot read our source')
        return 2
    d = subprocess.Popen([tool('objdump'), '-d', '--no-show-raw-insn', elf], stdout=subprocess.PIPE, text=True, errors='replace')
    rows = judge(names, have, callers(d.stdout, names), ours)
    if d.wait():
        print('wrap_check: objdump failed')
        return 2
    for f, is_in, why in rows:
        print('%-4s%s%s' % (is_in, f, ': ' + why if why else ''))
    bad = sum(r[1] == 'no' for r in rows)
    print('wrap_check: %d guards, %s' % (len(rows), '%d RED' % bad if bad else 'ok'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
