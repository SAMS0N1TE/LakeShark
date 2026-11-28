"""Little-endian LakeShark TAP pcapng reader."""
from fractions import Fraction
import struct


def packets(stream, link_type):
    """Read Enhanced Packet Blocks from little-endian TAP pcapng sections."""
    interfaces = []
    section = 0
    while header := stream.read(8):
        if len(header) != 8:
            raise ValueError("truncated pcapng block header")
        kind, size = struct.unpack("<II", header)
        if size < 12 or size % 4 or size > 16 * 1024 * 1024:
            raise ValueError("invalid block size or unsupported pcapng byte order")
        block = stream.read(size - 8)
        if len(block) != size - 8 or struct.unpack_from("<I", block, len(block)-4)[0] != size:
            raise ValueError("incomplete pcapng block")
        body = memoryview(block)[:-4]
        if kind == 0x0a0d0d0a:
            if len(body) < 16 or bytes(body[:4]) != b"\x4d\x3c\x2b\x1a":
                raise ValueError("expected a little-endian pcapng section")
            interfaces.clear()
            section += 1
        elif not section:
            raise ValueError("missing pcapng section header")
        elif kind == 1:
            if len(body) < 8:
                raise ValueError("short interface description")
            resolution, offset = 1_000_000, 0
            pos = 8
            while pos < len(body):
                if pos + 4 > len(body):
                    raise ValueError("short interface option")
                code, length = struct.unpack_from("<HH", body, pos)
                pos += 4
                if pos + length > len(body):
                    raise ValueError("truncated interface option")
                if code == 0:
                    if length:
                        raise ValueError("invalid end of options")
                    break
                if code == 9:
                    if length != 1:
                        raise ValueError("invalid timestamp resolution")
                    scale = body[pos]
                    resolution = 2 ** (scale & 127) if scale & 128 else 10 ** scale
                elif code == 14:
                    if length != 8:
                        raise ValueError("invalid timestamp offset")
                    offset, = struct.unpack_from("<q", body, pos)
                pos += (length + 3) // 4 * 4
            interfaces.append((struct.unpack_from("<H", body)[0], resolution, offset))
        elif kind == 6:
            if len(body) < 20:
                raise ValueError("short enhanced packet block")
            idx, hi, lo, captured, original = struct.unpack_from("<5I", body)
            if idx >= len(interfaces) or captured > original or (captured + 3) // 4 * 4 > len(body) - 20:
                raise ValueError("invalid enhanced packet dimensions")
            kind, resolution, offset = interfaces[idx]
            if kind == link_type:
                timestamp = Fraction((hi << 32) | lo, resolution) + offset
                yield (section, idx), timestamp, bytes(body[20:20 + captured])
    if not section:
        raise ValueError("empty capture")
