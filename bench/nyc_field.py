"""Repack NYC cell geometry as uncompressed MVT for the FIELD reader.

Build nyc_paths.c against libcartocore_host.a. Pass the executable and
the local folder containing the two catalog-verified CTILE files.
"""
from collections import defaultdict
from pathlib import Path
import io
import struct
import subprocess
import sys
from tools.pmtiles_extract import write_archive, zxy_to_tileid, write_varint


def varints(*values):
    out = bytearray()
    for value in values:
        write_varint(out, value)
    return bytes(out)


def blob(key, data):
    return varints(8*key+2, len(data)) + data


def zz(n):
    return 2*n if n >= 0 else -2*n-1


def tile(src, read):
    layers = defaultdict(list)
    while kind := read():
        ink = read()
        name = src.read(read())
        geom = bytearray()
        x = y = 0
        for _ in range(read()):
            count = read()
            if count < kind:
                src.read(count*8)
                continue
            for i in range(count):
                a, b = struct.unpack('<ii', src.read(8))
                if not i:
                    geom.extend(varints(9))
                elif i == 1:
                    geom.extend(varints(8*(count-1)+2))
                geom.extend(varints(zz(a-x), zz(b-y)))
                x, y = a, b
            if kind == 3:
                geom.extend(varints(15))
        if not geom:
            continue
        layer, cls = ('transportation', {6:'primary',8:'rail',13:'motorway',
                      14:'secondary',15:'service'}.get(ink,'residential'))
        if kind == 1:
            layer, cls = 'place', 'city'
        elif ink == 3:
            layer, cls = 'water', 'river'
        elif kind == 3:
            if ink not in (2,9):
                continue
            layer, cls = 'landuse', 'park'
        elif ink in (7,16,17):
            continue
        layers[layer].append((kind, cls.encode(), name, bytes(geom)))
    out = bytearray()
    for layer, features in layers.items():
        data = bytearray(varints(120,2)+blob(1,layer.encode())+varints(40,256))
        values = {}
        for kind, cls, name, geom in features:
            tags = varints(0, values.setdefault(cls,len(values)))
            if name:
                tags += varints(1, values.setdefault(name,len(values)))
            data.extend(blob(2,blob(2,tags)+varints(24,kind)+blob(4,geom)))
        data.extend(blob(3,b'class')+blob(3,b'name'))
        for value in values:
            data.extend(blob(4,blob(1,value)))
        out.extend(blob(3,data))
    return bytes(out)


if __name__ == '__main__':
    root = Path(sys.argv[2])
    src = io.BytesIO(subprocess.check_output([sys.argv[1],root/'8-75-96.ctile',
                                             root/'8-75-96.detail.ctile']))
    def read():
        return struct.unpack('<I',src.read(4))[0]
    tiles = []
    while src.tell() < len(src.getbuffer()):
        tid = zxy_to_tileid(read(),read(),read())
        data = tile(src,read)
        if data:
            tiles.append((tid,data))
    write_archive(str(root/'midtown.pmtiles'),sorted(tiles),8,14,(-74.53,39.91,-73.125,40.98))
