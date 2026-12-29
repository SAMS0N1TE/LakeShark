"""Prepare 256 px baseline JPEG tiles on a card. No provider is configured."""
import argparse
import io
from pathlib import Path
import sqlite3
import time
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, build_opener
from PIL import Image


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def save(root, z, x, y, payload):
    if not (0 <= z <= 22 and 0 <= x < 1 << z and 0 <= y < 1 << z):
        raise ValueError("tile outside the XYZ grid")
    dest = root / str(z) / str(x) / f"{y}.jpg"
    if dest.exists():
        return False
    with Image.open(io.BytesIO(payload)) as img:
        if img.size != (256, 256):
            raise ValueError(f"{z}/{x}/{y} needs a 256 by 256 pixel image")
        img.load()
        if img.format != "JPEG" or img.info.get("progressive") or len(payload) > 192*1024:
            buf = io.BytesIO()
            img.convert("RGB").save(buf, "JPEG", quality=96, subsampling=0)
            payload = buf.getvalue()
    dest.parent.mkdir(parents=True, exist_ok=True)
    with dest.open("xb") as out:
        out.write(payload)
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("maps", type=Path, help="the maps folder on the card")
    ap.add_argument("layer", choices=["street", "satellite", "topo"])
    source = ap.add_mutually_exclusive_group(required=True)
    source.add_argument("--mbtiles", type=Path, help="local raster file, including a tiles view")
    source.add_argument("--url", help="your permitted HTTPS template with {z}, {x} and {y}")
    ap.add_argument("--xyz", type=int, nargs=5, metavar=("Z", "X0", "Y0", "X1", "Y1"))
    a = ap.parse_args()
    root = a.maps / a.layer
    written = 0
    if a.mbtiles:
        with sqlite3.connect(a.mbtiles.resolve().as_uri()+"?mode=ro", uri=True) as db:
            db.execute("pragma trusted_schema=off")
            db.setlimit(sqlite3.SQLITE_LIMIT_LENGTH, 4 << 20)
            for z, x, row, blob in db.execute("select zoom_level,tile_column,tile_row,tile_data from tiles"):
                if not 0 <= z <= 22:
                    raise ValueError("invalid zoom")
                written += save(root, z, x, (1 << z)-1-row, blob)
    else:
        parsed = urlsplit(a.url)
        if parsed.scheme != "https" or not parsed.hostname or not all(p in a.url for p in ("{x}", "{y}", "{z}")):
            ap.error("supply an HTTPS tile URL with all three fields")
        if not a.xyz:
            ap.error("--url needs --xyz")
        z, x0, y0, x1, y1 = a.xyz
        if not (0 <= z <= 22 and 0 <= x0 <= x1 < 1 << z and 0 <= y0 <= y1 < 1 << z
                and (x1-x0+1)*(y1-y0+1) <= 256):
            ap.error("choose a valid XYZ rectangle of up to 256 tiles")
        client = build_opener(NoRedirect())
        for x in range(x0, x1+1):
            for y in range(y0, y1+1):
                if (root / str(z) / str(x) / f"{y}.jpg").exists():
                    continue
                url = a.url.replace("{z}",str(z)).replace("{x}",str(x)).replace("{y}",str(y))
                with client.open(url, timeout=15) as response:
                    data = response.read(4 << 20)
                written += save(root, z, x, y, data)
                time.sleep(1)
    print(f"Wrote {written} tiles in {root}")


if __name__ == "__main__":
    main()
