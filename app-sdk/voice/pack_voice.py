"""Build a standalone card voice from existing local model and pronunciation data."""
import argparse
from pathlib import Path
import struct
import zlib

STYLES = {
    "cockpit": "pitch=1",
    "robot": "melody=0.25 even=0.50 effect=3",
    "emergency": "pitch=0.97 melody=0.45 even=0.15 slower=1.08 effect=5",
    "male": "pitch=0.58 melody=0.9 size=1.16",
}


def build(model, names, words, style):
    """LSV1 uses a 16-byte header, aligned sections, terminated style and CRC32."""
    for data, magic in ((model, b"LSNV"), (names, b"LSGS"), (words, b"LSWD")):
        if not data.startswith(magic):
            raise ValueError(f"Expected {magic!r}")
    if len(model) % 16 or len(names) % 4:
        raise ValueError("Unaligned model")
    header = struct.pack("<4sIII", b"LSV1", len(model), len(names), len(words))
    body = header + model + names + words + b"voice=embedded " + style.encode("ascii") + b"\0"
    if len(body) + 4 > 4 * 1024 * 1024:
        raise ValueError("Voice exceeds 4 MiB")
    return body + struct.pack("<I", zlib.crc32(body))


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ("model", "names", "words", "out"):
        cli.add_argument(name, type=Path)
    args = cli.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    data = [p.read_bytes() for p in (args.model, args.names, args.words)]
    for name, style in STYLES.items():
        path = args.out / (name + ".lsv")
        print(path, path.write_bytes(build(*data, style)))


if __name__ == "__main__":
    main()
