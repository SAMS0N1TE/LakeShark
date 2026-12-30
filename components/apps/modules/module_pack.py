"""Encode an ELF as raw DEFLATE: the P4's ROM carries the decoder."""
import zlib


def pack(data):
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    return c.compress(bytes(data)) + c.flush()
