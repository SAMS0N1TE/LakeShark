"""The four-bit I/Q tapes of lib/lap_tape.h on the PC.

    python app-sdk/tests/tape.py info  one.iq4
    python app-sdk/tests/tape.py cu8   one.iq4 one.cu8       lost samples become silence
    python app-sdk/tests/tape.py make  one.cu8 one.iq4 --hz 739e6 --tag 44 [--name NAME] [--note NOTE] [--simulated]
"""
import argparse
import struct

import numpy as np

HEAD = struct.Struct('<8sIIIiQqII24s40s16x')
BLOCK = np.dtype([('first', '<u8'), ('step', '<f4'), ('pairs', '<u2'), ('spare', '<u2'), ('iq', 'u1', 2048)])
assert HEAD.size == 128 and BLOCK.itemsize == 2064


def write(path, iq, hz, rate=1920000, tag=0, gain=0, unix=0, flags=0, name='', note=''):
    """iq: complex, any scale; a trailing part of a block is left out."""
    n = len(iq) // 2048
    v = np.empty((n, 4096), np.float32)
    x = np.asarray(iq[:n * 2048]).reshape(n, 2048)
    v[:, 0::2], v[:, 1::2] = x.real, x.imag
    step = np.maximum(np.sqrt((v ** 2).mean(1)) * 3.5 / 7.5, 1e-9)
    code = np.clip(np.floor(v / step[:, None]) + 8, 0, 15).astype(np.uint8)
    b = np.zeros(n, BLOCK)
    b['first'], b['step'], b['pairs'] = np.arange(n) * 2048, step, 2048
    b['iq'] = code[:, 0::2] << 4 | code[:, 1::2]
    with open(path, 'wb') as f:
        f.write(HEAD.pack(b'LSTAPE4\0', 128, 2064, rate, gain, int(hz), unix, tag, flags, name.encode()[:23], note.encode()[:39]))
        b.tofile(f)


def read(path):
    raw = open(path, 'rb').read()
    f = HEAD.unpack(raw[:128])
    if f[0] != b'LSTAPE4\0':
        raise ValueError('not a tape')
    info = dict(zip(('rate', 'gain', 'hz', 'unix', 'tag', 'flags'), f[3:9]), name=f[9].split(b'\0')[0].decode(), note=f[10].split(b'\0')[0].decode())
    b = np.frombuffer(raw[128:128 + (len(raw) - 128) // 2064 * 2064], BLOCK)
    at = (b['first'] - b['first'][0]).astype(np.int64)
    out = np.zeros(int(at[-1]) + 2048, np.complex64)
    for a, k in zip(at, b):
        n = int(k['pairs'])
        out[a:a + n] = ((k['iq'][:n] >> 4) - 7.5 + 1j * ((k['iq'][:n] & 15) - 7.5)) * k['step']
    info['lost'] = 1 - int(b['pairs'].sum()) / len(out)
    return info, out


if __name__ == '__main__':
    a = argparse.ArgumentParser()
    a.add_argument('what', choices=('info', 'cu8', 'make'))
    a.add_argument('source')
    a.add_argument('out', nargs='?')
    a.add_argument('--hz', type=float, default=0)
    a.add_argument('--tag', type=int, default=0)
    a.add_argument('--name', default='')
    a.add_argument('--note', default='')
    a.add_argument('--simulated', action='store_true')
    a = a.parse_args()
    if a.what == 'make':
        raw = np.fromfile(a.source, np.uint8).astype(np.float32) - 127.5
        write(a.out, (raw[0::2] + 1j * raw[1::2]) * 256, a.hz, tag=a.tag, flags=int(a.simulated), name=a.name, note=a.note)
    else:
        info, x = read(a.source)
        print({**info, 'seconds': round(len(x) / info['rate'], 2), 'lost': round(info['lost'], 4)})
        if a.what == 'cu8':
            k = 40 / float(np.sqrt(np.mean(np.abs(x) ** 2) / 2))
            y = np.empty(2 * len(x), np.float32)
            y[0::2], y[1::2] = x.real, x.imag
            np.clip(np.round(y * k + 127.5), 0, 255).astype(np.uint8).tofile(a.out)
