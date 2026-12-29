"""Generate a small CartoCore card for LSSIM_WD_SYNTHETIC."""
import math
from pathlib import Path
import struct
import sys

import zstandard as zstd


def tile():
    features = [
        (1, 3, 196, 64, "Feature 00", [(152, 0), (256, 0), (256, 124), (218, 142), (152, 92), (152, 0)]),
        (11, 2, 76, 66, "Feature 01", [(-8, 60), (49, 66), (148, 92), (264, 110)]),
        (13, 2, 96, 136, "Feature 02", [(-8, 142), (96, 136), (176, 166), (264, 150)]),
        (15, 2, 95, 215, "Feature 03", [(-8, 200), (95, 215), (264, 204)]),
        (16, 2, 104, 122, "Feature 04", [(87, -8), (104, 122), (78, 200), (76, 264)]),
        (17, 2, 185, 214, "Feature 05", [(172, 159), (185, 214), (210, 264)]),
        (21, 1, 67, 111, "Feature 06", [(67, 111)]),
    ]
    strings = b''
    rows = b''
    runs = b''
    xs, ys = [], []
    for i, (cls, kind, lx, ly, name, points) in enumerate(features):
        x, y = zip(*points)
        rows += struct.pack('<BBBBIIIii4hII', cls, kind, 1 if kind == 1 else 4, 0, i + 1, i, 1,
                            lx, ly, min(x), min(y), max(x), max(y), 0, 0)
        runs += struct.pack('<II', len(xs), len(x))
        xs.extend(x)
        ys.extend(y)
        strings += name.encode('ascii') + b'\0'
    # CT3 has one offset/length pair per string, followed by features and paths.
    paths = 200 + 8 * len(features) + len(rows)
    coords = struct.pack(f'<{len(xs) * 2}h', *xs, *ys)
    start = paths + len(runs) + len(coords)
    directory = bytearray()
    for _, _, _, _, name, _ in features:
        directory += struct.pack('<II', start, len(name))
        start += len(name) + 1
    head = bytearray(200)
    head[:4] = b'CT3\0'
    struct.pack_into('<7I', head, 4, len(features), len(features), len(features), len(xs),
                     200, 200 + len(directory), paths)
    for cls in range(1, 22):
        struct.pack_into('<II', head, 32 + (cls - 1) * 8,
                         sum(f[0] < cls for f in features), sum(f[0] == cls for f in features))
    raw = head + directory + rows + runs + coords + strings
    shade = b'SH1\0\10\10\0\0' + bytes((0x98, 0xba))
    wrap = b'CT6\0' + struct.pack('<III', len(raw), 0, len(shade)) + raw + shade
    opts = zstd.ZstdCompressionParameters.from_level(3, window_log=16, write_checksum=1)
    return b'CZ7\0' + struct.pack('<I', len(wrap)) + zstd.ZstdCompressor(compression_params=opts).compress(wrap)


def write(path, distant=False):
    blob = tile()
    header = bytearray(64)
    header[:8] = b'CTILE1\0\0'
    struct.pack_into('<I4i', header, 8, 7, -10000000, -10000000, 10000000, 10000000)
    header[28:30] = bytes((11, 16))
    struct.pack_into('<I', header, 36, 21)
    keys = []
    for z in range(11, 17):
        scale = 1 << z
        x = int((-1/50 + 180) * scale / 360)
        y = int((1 - math.asinh(math.tan(math.radians(1/50))) / math.pi) * scale / 2)
        if distant:
            x -= 12
        keys.extend((z, col, row) for col in range(x - 4, x + 5) for row in range(y - 4, y + 5))
    offset = 64 + len(keys) * 24
    struct.pack_into('<I', header, 32, len(keys))
    struct.pack_into('<Q', header, 48, offset + len(keys) * len(blob))
    directory = bytearray()
    for z, x, y in keys:
        directory += struct.pack('<B3xIIQI', z, x, y, offset, len(blob))
        offset += len(blob)
    Path(path).write_bytes(header + directory + blob * len(keys))


if __name__ == '__main__':
    write(sys.argv[1], distant='--uncovered' in sys.argv[2:])
