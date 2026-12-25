#!/usr/bin/env python3
"""Pack an LSOUT1 outlines file small enough to sit in a firmware image.

  pack_outlines.py IN.lso OUT.lsp [--country-tol 0.12] [--state-tol 0.04]

The rings are simplified once more and written as steps (ls_globe.c, unpack):

  header   8s magic "LSOUTP1\\0", u32 regions, u32 rings, u32 points
  regions  code, zero; u8 level; i16 west,south,east,north; u16 rings; name, zero
  rings    u16 points each
  points   lon, lat steps from the point before (from 0,0 at a ring's start),
           zigzag, seven bits a byte, low bits first
"""
import argparse
import struct
import sys

from make_outlines import dp_ring


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--country-tol', type=float, default=0.12)
    ap.add_argument('--state-tol', type=float, default=0.04)
    a = ap.parse_args()
    d = open(a.src, 'rb').read()
    magic, nr, ng, np = struct.unpack_from('<8sIII', d)
    if magic != b'LSOUT1\0\0':
        sys.exit('%s: not an LSOUT1 file' % a.src)
    rings_at = 20 + 58 * nr
    pts_at = rings_at + 8 * ng
    pt = struct.unpack_from('<%dh' % (2 * np), d, pts_at)

    regs, counts, steps, total = bytearray(), bytearray(), bytearray(), 0
    nrings = 0

    def put(v):
        v = (v << 1) ^ (v >> 31)
        while v > 127:
            steps.append(v & 127 | 128)
            v >>= 7
        steps.append(v)

    for i in range(nr):
        code, level, _, w, s, e, n, first, count, _, name = struct.unpack_from('<8sBB4hIHH32s', d, 20 + 58 * i)
        tol = 100 * (a.state_tol if level else a.country_tol)
        kept = 0
        for r in range(first, first + count):
            p0, pn = struct.unpack_from('<II', d, rings_at + 8 * r)
            ring = dp_ring([(pt[2 * k], pt[2 * k + 1]) for k in range(p0, p0 + pn)], tol)
            if len(ring) < 4:
                if kept or r + 1 < first + count:
                    continue
                ring = [(pt[2 * k], pt[2 * k + 1]) for k in range(p0, p0 + pn)]   # a region keeps one ring
            x = y = 0
            for px, py in ring:
                put(px - x)
                put(py - y)
                x, y = px, py
            counts += struct.pack('<H', len(ring))
            total += len(ring)
            kept += 1
        regs += code.rstrip(b'\0') + b'\0' + struct.pack('<B4hH', level, w, s, e, n, kept) + name.split(b'\0')[0] + b'\0'
        nrings += kept
    out = struct.pack('<8sIII', b'LSOUTP1\0', nr, nrings, total) + regs + counts + steps
    open(a.out, 'wb').write(out)
    print('%d regions, %d rings, %d of %d points, %d bytes' % (nr, nrings, total, np, len(out)))


if __name__ == '__main__':
    main()
