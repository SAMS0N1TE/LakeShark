#!/usr/bin/env python3
"""Every buffer our C code hands to the board's hardware engines: where it comes
from, how it is aligned, how long it is.

    python bench/tools/align_check.py [--elf ELF] [--after ELF] [--nm NM] [--hosted DIR] [--all] [folders]

The engines (DMA, JPEG, PPA) and the cache work on whole cache lines: 64 bytes
of internal RAM, 128 of PSRAM on this chip. A buffer that shares a line with
something else loses what the other side wrote there.

  look   the call needs a boundary and the source does not say that the buffer is on one
  ok     it does, or the driver copies such a buffer itself
--elf    a linked image: the real address of each static buffer, and that every
         static declared aligned(N) is on N. --after: a second image (built with
         another optimizer setting); statics that lost alignment are named.
--hosted the esp_hosted component's host folder, read as well
Exits 1 when something is to be looked at. Folders: main and components."""
import argparse
from pathlib import Path
import re
import subprocess
import sys

TREE = Path(__file__).resolve().parents[2]
LINE, BIG = 64, 128
# call: (argument with the buffer, argument with its length, boundary, None or why the call takes any other as well)
CALLS = {
    'esp_cache_msync': [(0, 1, BIG, None)],
    'esp_async_memcpy': [(1, 3, BIG, None)],
    'jpeg_decoder_process': [(4, 5, BIG, None)],
    'jpeg_encoder_process': [(4, 5, BIG, None)],
    'sdmmc_read_sectors': [(1, None, LINE, 'sdmmc copies one that is not')],
    'sdmmc_write_sectors': [(1, None, LINE, 'sdmmc copies one that is not')],
    'xTaskCreateStatic': [(5, 2, 16, 'the port rounds it up')],
    'xTaskCreateStaticPinnedToCore': [(5, 2, 16, 'the port rounds it up')],
}
# designated initializers: field: (boundary, why any other is taken)
FIELDS = {'rx_buffer': (LINE, 'the SPI driver copies one that is not'), 'out.buffer': (BIG, None)}
ALLOC = re.compile(r'\b((?:heap_caps_|esp_dma_|esp_cache_|jpeg_|spi_bus_dma_memory_|usb_host_transfer_|_h_|ls_jpeg_)?\w*(?:[mc]alloc|alloc\w*))\s*\(')


# Looked at by hand; what the text alone does not show. (file, the buffer as the call names it)
SEEN = {
    ('components/apps/tui/ls_slide_big.c', '(void *)a'): 'rounded to 128 on both ends two lines above',
    ('components/apps/tui/ls_slide_big.c', 'dst'): "a frame of the panel driver's; PPA refuses one that is not on a line",
    ('components/lakeshark/board/ls_panel_ws.c', 's_frames[!s_back]'): "a frame of the panel driver's; PPA refuses one that is not on a line",
    ('components/lakeshark/board/tv_av.inc', 'av_rgb'): 'frames[].pixels, on 128 (tv_frames.inc)',
    ('components/lakeshark/board/tv_tiles.inc', 'tv_rgb'): 'jpeg_alloc_decoder_mem (tv_video.inc)',
    ('components/lakeshark/board/lr2021_tv.inc', 'out'): 'jpeg_alloc_encoder_mem (tv_snapshot.inc)',
    ('components/lakeshark/radio/w16_tv.c', 'out'): 'jpeg_alloc_encoder_mem (tv_snapshot.inc)',
    ('main/ls_cast.c', 'jpg'): 'jpeg_alloc_encoder_mem, and steps of CAST_PAD, 128',
}


def blank(text):
    """Without comments and with the strings empty; every line keeps its number."""
    return re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"', lambda m: '""' if m[0][0] == '"' else '\n' * m[0].count('\n') or ' ', text, flags=re.S)


def arguments(text, at):
    """The arguments of the call whose '(' is at `at`."""
    out, depth, start = [], 0, at + 1
    for i in range(at, min(len(text), at + 4000)):
        c = text[i]
        depth += c in '([{'
        depth -= c in ')]}'
        if (c == ',' and depth == 1) or not depth:
            out.append(' '.join(text[start:i].split()))
            start = i + 1
            if not depth:
                return out
    return []


def number(s):
    m = re.fullmatch(r'\(?\s*(\d+)[uUlL]*\s*\)?', s)
    return int(m[1]) if m else {'HOSTED_MEM_ALIGNMENT_64': 128, 'MEMPOOL_ALIGNMENT_BYTES': 64, 'LINE': LINE}.get(s.strip(), 0)


def allocated(expr):
    """(boundary, how) of an expression that allocates, or None"""
    m = ALLOC.search(expr)
    if not m:
        return None
    a = arguments(expr, m.end() - 1)
    f = m[1]
    if re.search(r'aligned_(?:alloc|calloc)$|_malloc_align$', f):
        return (max([number(x) for x in (a[1:2] if f.endswith('_malloc_align') else a[:1])] + [0]), f)
    if f.startswith(('jpeg_alloc', 'ls_jpeg_alloc')):
        return BIG, f
    if f.startswith(('spi_bus_dma', 'esp_dma_', 'esp_cache_', 'usb_host_transfer')):
        return LINE, f
    if f.endswith(('malloc', 'calloc', 'realloc')) or f == 'heap_caps_malloc_prefer':
        return 4, f
    return None


def base_of(expr):
    """(name, plus) of '(uint8_t *)&buf[n]', 's_buf + off', 'frames[i].turned'"""
    e = re.sub(r'^\(\s*(?:const\s+|volatile\s+)*(?:void|u?int\w*|char|struct\s+\w+|\w+_t)\s*(?:const)?\s*\**\s*\)', '', expr.strip()).strip()
    while e.startswith('(') and e.endswith(')') and arguments(e, 0) and len(arguments(e, 0)[0]) >= len(e) - 2 - e.count('  '):
        e = e[1:-1].strip()
        e = re.sub(r'^\(\s*(?:const\s+)?\w+\s*\**\s*\)', '', e).strip()
    m = re.match(r'&?\s*((?:\w+(?:\[[^\]]*\])?(?:->|\.))*\w+)(.*)$', e, re.S)
    if not m:
        return e, ''
    return re.sub(r'\[[^\]]*\]', '', m[1]), m[2].strip()


def declared(name, text):
    """(boundary, declaration) of a static or global array of that name"""
    m = re.search(r'^[ \t]*((?:static|EXT_RAM_BSS_ATTR|RTC_NOINIT_ATTR|DMA_ATTR|DRAM_ATTR|__NOINIT_ATTR|uint8_t|StackType_t)\b[^;=(){}]*?[\s*,]' +
                  re.escape(name) + r'\s*\[[^;{}]*?(?:;|=))', re.sub(r'__attribute__\s*\(\(\s*aligned\s*\(\s*(\w+)\s*\)\s*\)\)', r' ALIGNED_\1 ', text), re.M | re.S)
    if not m:
        return None
    a = [int(x) for x in re.findall(r'ALIGNED_(\d+)', m[1])]
    if 'WORD_ALIGNED_ATTR' in m[1] or 'DMA_ATTR' in m[1]:
        a.append(4)
    return max(a + [0]), ' '.join(m[1].split())[:90]


def origin(expr, text, at, deep=0):
    """(boundary the source promises, words) for the buffer of a call at `at`"""
    got = allocated(expr)
    if got:
        return got
    name, plus = base_of(expr)
    last = re.split(r'->|\.', name)[-1]
    if not re.fullmatch(r'\w+', last):
        return 0, 'an expression'
    best = None
    for m in re.finditer(r'(?:^|[^\w])' + re.escape(last) + r'(?:\[[^\]\n]*\])?\s*=(?!=)\s*([^;]{1,300}?)[;]', text):
        g = allocated(m[1])
        if g and (best is None or g[0] < best[0]):
            best = g
    if best is None:
        d = declared(last, text)
        if d:
            best = d[0], d[1]
    if best is None and deep < 2:
        # Another name for a buffer (uint8_t *jpg = buf + off), or a parameter: who calls this function with what?
        before = [m for m in re.finditer(r'\*\s*(?:const\s+)?' + re.escape(last) + r'\s*=(?!=)\s*([^;,]{1,200})[;,]', text[:at])]
        if before and base_of(before[-1][1])[0] != name:
            b, how = origin(before[-1][1], text, before[-1].start(), deep + 1)
            best = (0 if base_of(before[-1][1])[1] else b), '%s = %s: %s' % (last, before[-1][1].strip()[:50], how)
        else:
            f = None
            for m in re.finditer(r'^[A-Za-z_][\w\s*]*?\b(\w+)\s*(\([^;{}]*\))\s*\{', text[:at], re.M):
                f = m
            params = arguments(f[2], 0) if f else []
            n = next((i for i, p in enumerate(params) if re.search(r'\b%s\b\s*(?:\[\w*\])?$' % re.escape(last), p)), None)
            if n is not None:
                calls = [arguments(text, m.end() - 1) for m in re.finditer(r'\b%s\s*\(' % f[1], text) if m.start() != f.start(1)]
                from_ = [(c[n], origin(c[n], text, len(text), deep + 1)) for c in calls if len(c) == len(params)]
                if from_:
                    low = min(from_, key=lambda x: x[1][0])
                    return (low[1][0] if not plus else 0), 'parameter of %s(), which gets %s: %s' % (f[1], low[0][:40], low[1][1])
                return 0, 'parameter of %s(), called from elsewhere' % f[1]
    if best is None:
        return 0, 'not found in this file'
    if plus and not re.fullmatch(r'\+\s*(\d+)', plus):
        return 0, '%s, but %s further in' % (best[1], plus[:40].lstrip('+ '))
    if plus and int(plus.lstrip('+ ')) % max(best[0], 1):
        return int(plus.lstrip('+ ')) & -int(plus.lstrip('+ ')), best[1]
    return best


def calls(text):
    """(place in the text, call, buffer, length, boundary, why any other is taken as well)"""
    for m in re.finditer(r'\b(%s)\s*\(' % '|'.join(CALLS), text):
        a = arguments(text, m.end() - 1)
        for buf, n, need, else_ in CALLS[m[1]]:
            if buf < len(a) and not re.match(r'(?:const\s+)?\w+(?:_t)?\s*\*+\s*\w*$', a[buf]):
                if 'MSYNC_FLAG_UNALIGNED' in ' '.join(a):
                    else_ = 'the call asks for whole lines itself'
                yield m.start(), m[1], a[buf], a[n] if n is not None and n < len(a) else '', need, else_
    for m in re.finditer(r'\.(rx_buffer|out)\s*=\s*', text):
        if m[1] == 'out':
            b = re.match(r'\{\s*\.buffer\s*=\s*([^,]+),\s*\.buffer_size\s*=\s*([^,]+),', text[m.end():m.end() + 300])
            if b:
                yield m.start(), 'PPA out', b[1].strip(), b[2].strip(), *FIELDS['out.buffer']
        else:
            v = re.match(r'[^,;}]+', text[m.end():])[0].strip()
            if v not in ('NULL', '0'):
                yield m.start(), 'SPI in', v, '', *FIELDS['rx_buffer']


def symbols(nm, elf):
    """{name: [(address, size)]} of the data of a linked image; the optimizer's endings are left out"""
    out = {}
    for l in subprocess.run([nm, '-nS', '-C', str(elf)], capture_output=True, text=True, errors='replace').stdout.splitlines():
        p = l.split(None, 3)
        if len(p) == 4 and p[2] in 'bBdDrRsSgG':
            out.setdefault(re.sub(r'(?:\.(?:lto_priv|constprop|\d+))[.\d]*$', '', p[3]).split('::')[-1], []).append((int(p[0], 16), int(p[1], 16)))
    return out


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('folders', nargs='*', default=['main', 'components'])
    p.add_argument('--elf')
    p.add_argument('--after')
    p.add_argument('--nm', default='riscv32-esp-elf-nm')
    p.add_argument('--hosted')
    p.add_argument('--all', action='store_true', help='the good ones as well')
    p.add_argument('--tree', default=TREE, type=Path)
    a = p.parse_args(argv)
    files = subprocess.run(['git', '-C', str(a.tree), 'ls-files', *a.folders], capture_output=True, text=True, check=True).stdout.split()
    files = [a.tree / f for f in files if f.endswith(('.c', '.cpp', '.inc', '.h'))]
    if a.hosted:
        files += [f for f in Path(a.hosted).rglob('*.[ch]')]
    syms = symbols(a.nm, a.elf) if a.elf else {}
    after = symbols(a.nm, a.after) if a.after else {}
    seen = wrong = 0
    fixed = {}
    for f in files:
        if not f.is_file():
            continue
        text = blank(f.read_text(encoding='utf-8', errors='replace'))
        short = str(f.relative_to(a.tree) if f.is_relative_to(a.tree) else f).replace('\\', '/')
        for m in re.finditer(r'^[ \t]*(?:static|RTC_|EXT_|DMA_|uint8_t|StackType_t)[^;(){}]*?(\w+)\s*(?:\[[^;={}]*?\])?\s*__attribute__\s*\(\(\s*aligned\s*\(\s*(\d+)', text, re.M):
            fixed.setdefault(m[1], []).append((int(m[2]), short))
        for at, call, buf, n, need, else_ in calls(text):
            seen += 1
            have, how = origin(buf, text, at)
            name = re.split(r'->|\.', base_of(buf)[0])[-1]
            real = ''
            for s, when in ((syms, ''), (after, ' after')):
                if name in s and declared(name, text):
                    low = min(x & -x if x else 1 << 20 for x, _ in s[name])
                    real += ', in the image%s on %d, %s B' % (when, min(low, 4096), '/'.join(str(z) for _, z in s[name][:3]))
                    have = max(have, low) if not when else min(have, low)
            if have < need and not else_:
                else_ = SEEN.get((short, buf))
            good = have >= need or bool(else_)
            wrong += not good
            if a.all or not good:
                print('%-5s %s:%d %s(%s%s) wants %d: %s%s%s' % (
                    'ok' if good else 'look', short, text.count('\n', 0, at) + 1, call, buf[:50], ', ' + n[:40] if n else '', need,
                    'on %d, ' % have if have else '', how, real + ('; ' + else_ if else_ and have < need else '')))
    for s, when in ((syms, a.elf), (after, a.after)):
        for name, wants in fixed.items():
            for want, where in wants:
                for x, _ in s.get(name, []) if len(wants) == len(s.get(name, [])) == 1 else []:
                    if x % want:
                        print('look  %s: %s is declared on %d and lies at 0x%x in %s' % (where, name, want, x, when))
                        wrong += 1
    lost = 0
    for name in sorted(set(syms) & set(after)):
        if len(syms[name]) == len(after[name]) == 1:
            (x, n), (y, _) = syms[name][0], after[name][0]
            was, now = min(x & -x, 128) if x else 128, min(y & -y, 128) if y else 128
            if now < 16 <= was and n >= 64:
                lost += 1
                if a.all:
                    print('moved %s: was on %d, now on %d, %d B' % (name, was, now, n))
    print('align_check: %d files, %d buffers, %d to look at%s' % (len(files), seen, wrong, ', %d statics less aligned than before' % lost if after else ''))
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
