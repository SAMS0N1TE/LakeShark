#!/usr/bin/env python3
"""Cut a Node/ZeroMesh PMTiles v3 extract from local MVT data."""
import argparse
from functools import lru_cache
import gzip
import json
import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "bench" / "tools"))
from pmtiles_extract import (Header, TILETYPE_MVT, decompress, find_entry,
                             lonlat_to_tile, parse_directory, write_archive, zxy_to_tileid)

TILE_LIMIT = 128 * 1024  # MAP_TILE_BYTES


class LocalArchive:
    def __init__(self, stream):
        self.stream = stream
        self.size = os.fstat(stream.fileno()).st_size
        raw = self.read(0, 127)
        self.header = Header(raw)
        if self.header.tile_type != TILETYPE_MVT:
            raise ValueError("source PMTiles must contain MVT")
        self.root = self.directory(self.header.root_offset, self.header.root_length)

    def read(self, offset, size):
        if offset < 0 or size < 0 or offset + size > self.size:
            raise ValueError("PMTiles range exceeds the source file")
        self.stream.seek(offset)
        data = self.stream.read(size)
        if len(data) != size:
            raise ValueError("source PMTiles ended early")
        return data

    @lru_cache(maxsize=16)
    def directory(self, offset, size):
        return parse_directory(decompress(self.read(offset, size), self.header.internal_compression))

    def tile(self, tile_id):
        h = self.header
        entry = find_entry(self.root, tile_id)
        for _ in range(4):
            if entry is None:
                return None
            _, run, offset, size = entry
            if run:
                if offset < 0 or offset + size > h.data_length:
                    raise ValueError("invalid tile data range")
                return decompress(self.read(h.data_offset + offset, size), h.tile_compression)
            if offset < 0 or offset + size > h.leaf_length:
                raise ValueError("invalid leaf directory range")
            entry = find_entry(self.directory(h.leaf_offset + offset, size), tile_id)
        raise ValueError("recursive PMTiles leaf directory")

    def metadata(self):
        h = self.header
        return json.loads(decompress(self.read(h.metadata_offset, h.metadata_length),
                                     h.internal_compression) or b"{}")


def bounds(arg):
    try:
        west, south, east, north = box = tuple(map(float, arg.split(",")))
    except ValueError as exc:
        raise argparse.ArgumentTypeError("use WEST,SOUTH,EAST,NORTH") from exc
    if not (-180 <= west < east <= 180 and -85.051129 <= south < north <= 85.051129):
        raise argparse.ArgumentTypeError("use an ordered bbox within Web Mercator")
    return box


def covering_tiles(box, lo, hi):
    west, south, east, north = box
    for z in range(lo, hi + 1):
        x0, y0 = lonlat_to_tile(west, north, z)
        x1, y1 = lonlat_to_tile(east, south, z)
        yield z, range(x0, x1 + 1), range(y0, y1 + 1)


def save(args, source=None):
    metadata = source.metadata() if source else {}
    if args.attribution:
        metadata["attribution"] = args.attribution
    lo = max(args.min_zoom, source.header.min_zoom) if source else args.min_zoom
    hi = min(args.max_zoom, source.header.max_zoom) if source else args.max_zoom
    ranges = list(covering_tiles(args.bbox, lo, hi))
    candidates = sum(len(xs) * len(ys) for _, xs, ys in ranges)
    if candidates > 100_000:
        raise ValueError(f"{candidates:,} tile positions. Use a smaller bbox or lower --max-zoom.")
    tiles, levels, largest = [], set(), 0
    size = 0
    for z, xs, ys in ranges:
        for x in xs:
            for y in ys:
                tile_id = zxy_to_tileid(z, x, y)
                if source:
                    data = source.tile(tile_id)
                else:
                    f = args.source / str(z) / str(x) / f"{y}.mvt"
                    data = f.read_bytes() if f.is_file() else None
                    if data and data.startswith(b"\x1f\x8b"):
                        data = gzip.decompress(data)
                if not data:
                    continue
                if len(data) > TILE_LIMIT:
                    raise ValueError(f"{z}/{x}/{y} is {len(data):,} bytes. Simplify the source tile "
                                     f"to {TILE_LIMIT:,} bytes or less.")
                size += len(data)
                if size > args.max_mib * 1024 * 1024:
                    raise ValueError(f"selected tiles exceed {args.max_mib} MiB before deduplication")
                tiles.append((tile_id, data))
                levels.add(z)
                largest = max(largest, len(data))
    if not tiles:
        raise ValueError("no source tiles intersect the requested bbox and zooms")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=args.output.parent, delete=False) as f:
        tmp = Path(f.name)
    try:
        stats = write_archive(tmp, sorted(tiles), min(levels), max(levels), args.bbox,
                              json.dumps(metadata, separators=(",", ":")).encode())
        tmp.replace(args.output)
    finally:
        tmp.unlink(missing_ok=True)
    print(f"{args.output}: {stats['total']:,} bytes, {len(tiles):,}/{candidates:,} tiles, "
          f"source zooms {','.join(map(str, sorted(levels)))}, largest {largest:,} bytes")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source", type=Path, help="local .pmtiles or ZeroMesh z/x/y.mvt directory")
    ap.add_argument("output", type=Path)
    ap.add_argument("--bbox", required=True, type=bounds, metavar="W,S,E,N")
    ap.add_argument("--min-zoom", type=int, choices=range(10, 17), default=10)
    ap.add_argument("--max-zoom", type=int, choices=range(10, 17), default=16)
    ap.add_argument("--max-mib", type=int, default=64)
    ap.add_argument("--attribution", help="attribution to retain in the output metadata")
    args = ap.parse_args()
    if args.min_zoom > args.max_zoom or args.max_mib < 1:
        ap.error("zoom range or size limit is invalid")
    if args.source.resolve() == args.output.resolve():
        ap.error("use a separate output path")
    try:
        if args.source.is_dir():
            save(args)
        else:
            with args.source.open("rb") as f:
                save(args, LocalArchive(f))
    except (ValueError, OSError, IndexError) as exc:
        ap.error(str(exc))


if __name__ == "__main__":
    main()
