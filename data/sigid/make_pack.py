import hashlib
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LAYERS = ["sigs.txt", "curated.txt", "rtl433.txt"]
MAX_BYTES = 262144
MAX_LINE = 511

HEADER = """#sigid 2
# LakeShark signal identification pack (DATA pack id sigid, /sdcard/lakeshark/packs/sigid.bin).
# id|label|frequency MHz|BW Hz|modulation|symbol rates Bd|pattern|ext|source
# Rows from rtl_433 (https://github.com/merbanan/rtl_433, GPL-2.0-or-later) carry its file name.
# Other rows are facts from the public specifications and regulations named in their last field.
"""


def rows(path):
    out = []
    for n, line in enumerate(open(path, encoding="ascii").read().splitlines(), 1):
        if not line or line.startswith("#"):
            continue
        if len(line) > MAX_LINE:
            raise SystemExit("%s:%d longer than %d" % (path, n, MAX_LINE))
        fields = line.split("|")
        if len(fields) < 8:
            raise SystemExit("%s:%d has %d fields" % (path, n, len(fields)))
        out.append((fields[0], line))
    return out


def main():
    dst = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "sigid_pack.txt")
    merged = {}
    order = []
    counts = []
    for name in LAYERS:
        layer = rows(os.path.join(HERE, name))
        counts.append("%s %d" % (name, len(layer)))
        for rid, line in layer:
            if rid not in merged:
                order.append(rid)
            merged[rid] = line
    text = HEADER + "\n".join(merged[r] for r in order) + "\n"
    data = text.encode("ascii")
    if len(data) > MAX_BYTES:
        raise SystemExit("pack is %d bytes, over %d" % (len(data), MAX_BYTES))
    open(dst, "wb").write(data)
    print("%s: %d rows, %d bytes, sha256 %s (%s)" % (dst, len(order), len(data), hashlib.sha256(data).hexdigest(),
                                                     ", ".join(counts)))


if __name__ == "__main__":
    main()
