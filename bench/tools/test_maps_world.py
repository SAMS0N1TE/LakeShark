"""Run the board's world worker and TILES picker against a local catalog."""
import hashlib
import json
import os
import re
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def run(exe, env, output, *keys):
    result = subprocess.run([str(exe), "tiles", "-f", "8", "-A", "100",
                             "-d", "-o", str(output), *keys], env=env,
                            text=True, capture_output=True, timeout=60)
    assert result.returncode == 0, result.stdout + result.stderr
    return result.stdout


def main():
    exe, fixture = map(lambda s: Path(s).resolve(), sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="maps-world-", dir=exe.parent) as tmp:
        root = Path(tmp)
        sd = root / "maps"
        server = root / "server"
        (sd / "world/cells").mkdir(parents=True)
        (server / "cells/8/75").mkdir(parents=True)
        overview = (fixture / "overview.ctile").read_bytes()
        cell = (fixture / "8-75-96.ctile").read_bytes()
        record = dict(name="Grevenmacher", code="LU-G", country="LU", complete=True,
                      bbox=[6.1, 49.4, 6.5, 49.8], cells=[[75, 96]], partial=[[75, 96]],
                      base_bytes=len(cell), detail_bytes=0, bytes=len(cell))
        manifest = dict(version=2, free_max_zoom=12,
                        countries={"BR": {"regions": ["BR-AC"]},
                                   "LU": {"regions": ["LU-G", "LU-L"]}},
                        regions={"LU-G": record,
                                 "LU-L": dict(record, code="LU-L", name="Luxembourg", partial=[]),
                                 "BR-AC": dict(record, code="BR-AC", name="Acre", country="BR")})
        catalog = bytearray(128)
        catalog[:8] = b"CCMAPS2\0"
        struct.pack_into("<I", catalog, 8, 3)
        struct.pack_into("<I", catalog, 48, 128)
        cid = 1 + 75 * 256 + 96
        for cell_id, data in [(0, overview), (cid, cell), (cid + 65536, cell)]:
            catalog.extend(struct.pack("<II32sII", cell_id, len(data), hashlib.sha256(data).digest(), 0, 1))
        for target in (sd / "world", server):
            (target / "cells/regions.json").write_text(json.dumps(manifest), encoding="utf8")
            (target / "cells/catalog.ccm").write_bytes(catalog)
            (target / "build-pod.json").write_text(json.dumps(
                {"status": "building", "now": [{"cc": "CA", "step": "build", "built": 12, "need": 48,
                                                "regions": {"CA-ON": [4, 10]}}],
                 "next": [{"cc": "DE"}], "queued": "DEES", "eta_hours": 12}), encoding="utf8")
            (target / "build.json").write_text(json.dumps(
                {"status": "paused", "now": [{"cc": "DE", "step": "build"}]}), encoding="utf8")
        (sd / "bad-world.json").write_text('{"version":2,"countries":{}}', encoding="utf8")
        (server / "cells/overview.ctile").write_bytes(overview)
        (server / "cells/8/75/96.ctile").write_bytes(cell)
        (server / "cells/8/75/96.detail.ctile").write_bytes(cell)
        env = dict(os.environ, LSSIM_CARTO_DIR=str(sd), LSSIM_WORLD_SERVER="file://" + server.as_posix() + "/")
        output = root / "screen.bmp"
        result = run(exe, dict(env, LSSIM_WORLD_TEST="1", LSSIM_MAPS_TOKEN="fixture"), output)
        assert "PASS: world manifest" in result, result
        result = run(exe, env, output, "-k", "m4")
        assert "NORTH AMERICA" in result and "Canada" in result and "BUILDING" in result, result
        result = run(exe, env, output, "-x", "+mfCanada,@enter,~14")
        assert "12 / 48 cells built" in result and "CA-ON" in result and "4/10 built" in result, result
        result = run(exe, env, output, "-x", "+mfGermany,@enter,~14")
        assert "Queue position 1" in result and "About 6.0 h" in result, result
        result = run(exe, env, output, "-x", "+mfLuxembourg,@enter,~14")
        assert "Grevenmacher" in result and "LU-G" in result, result
        second_row = next(int(m[1]) for line in result.splitlines()
                          if (m := re.match(r"\s*(\d+) .*LU-L", line)))
        result = run(exe, env, output, "-x", f"+mfLuxembourg,@enter,~14,9:{second_row}")
        assert "LU-L" in result and "FREE MAPS" in result and "REGION CELLS / Z8" in result, result
        result = run(exe, env, output, "-x", "+mh,~12")
        assert "United States" in result and "New Hampshire" in result, result
        os.utime(sd / "world/cells/regions.json", (1709164800, 1709164800))
        offline = dict(env, LSSIM_WORLD_SERVER="file://" + (root / "missing").as_posix() + "/")
        result = run(exe, offline, output, "-x", "+mfLuxembourg,~14")
        assert "Luxembourg" in result and "AVAILABLE" in result, result
        assert "Offline, card copy from 2024-02-29" in result, result
        result = run(exe, offline, output, "-x", "+mfCanada,~14")
        assert any("Canada" in line and "PLANNED" in line for line in result.splitlines()), result


if __name__ == "__main__":
    main()
