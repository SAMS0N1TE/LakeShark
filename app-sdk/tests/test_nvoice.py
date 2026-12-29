"""The small neural voice's engine (audio/nvoice) on the PC, with a voice made of random numbers: the same sound every time
and however the weights are read, right lengths, stopping, damaged files. Also whether nv_dot_words.h fits nv_dot.h, when the
app compiler is there. Needs gcc (CC)."""
import array
import os
import random
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
NV = os.path.join(HERE, '../../components/lakeshark/audio/nvoice')
R = random.Random(3)


def f32(n, size=0.1, plus=0.0):
    b = array.array('f', (R.gauss(plus, size) for _ in range(n))).tobytes()
    return b + bytes(-len(b) % 16)


def mat(rows, cols, taps, size=0.5):
    pad = (cols + 15) // 16 * 16
    w = b''.join(bytes(R.randrange(-127, 128) & 255 for _ in range(cols)) + bytes(pad - cols) for _ in range(rows * taps))
    return w + f32(rows, 1e-6, size / 127 / (cols * taps) ** 0.5) + f32(rows)


def voice(voc=20, dh=24, dk=5, dn=2, ah=40, ak=3, atn=2, afn=3, c=32, blocks=2, local=0):
    def res(n, h, k):
        return b''.join(mat(h, h, k) + mat(h, h, k) + f32(1, 0.01, 0.3) for _ in range(n))
    b = f32(voc * dh, 0.5) + mat(dh, dh + 3, 1) + res(dn, dh, dk) + mat(1, dh, 1) + f32(voc * ah, 0.5) + mat(ah, ah + 2, 1) + res(atn, ah, ak)
    b += mat(ah, ah + 3, 1) + res(afn, ah, ak) + mat(100, ah, 1) + mat(c, 100, 3)
    for _ in range(blocks):
        b += f32(5 * c, 0.3) + f32(c) + f32(c, 0.1, 1) + f32(c) + mat(2 * c, c, 1) + mat(c, 2 * c, 1) + f32(c, 0.01, 0.2)
    b += f32(c, 0.1, 1) + f32(c) + mat(66, c, 1) + f32(80, 1)
    return struct.pack('<20I', 0x564E534C, 1, 80 + len(b), local, voc, dh, dk, dn, 160, 40, ah, ak, atn, afn, c, blocks, 0, 0, 0, 0) + b


with tempfile.TemporaryDirectory() as d:
    exe = os.path.join(d, 'nvoice.exe')
    subprocess.run([os.environ.get('CC', 'gcc'), '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', '-I' + NV, os.path.join(HERE, 'test_nvoice.c'), os.path.join(NV, 'nvoice.c'),
                    '-o', exe, '-lm'], check=True)
    for kind in ({}, {'local': 1, 'dh': 16, 'ah': 24, 'c': 48, 'blocks': 1}):
        with open(os.path.join(d, 'v.nv'), 'wb') as f:
            f.write(voice(**kind))
        if subprocess.run([exe, os.path.join(d, 'v.nv')]).returncode:
            sys.exit('FAILED')
r = subprocess.run([sys.executable, os.path.join(HERE, '../voice/make_words_pie.py'), '--check'], capture_output=True, text=True)
print('vector words:', 'fit' if not r.returncode else 'NOT CHECKED, no app compiler' if 'CompilerMissing' in r.stderr else sys.exit(r.stderr[-300:]))
