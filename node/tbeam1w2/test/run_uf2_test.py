"""UF2 and image checks for the node (uf2/node_images.py, UF2.md).

    python node/tbeam1w2/test/run_uf2_test.py

- a made-up app .bin through the vendored uf2conv.py: the checker passes it
  (family 0xc47e5767, 256-byte blocks, targets from 0, payload == .bin) and
  catches a wrong family, a block out of order, a changed byte, a short file;
- otadata_ota0.bin: the CRC IDF's bootloader checks, sequence 1 = ota_0;
- partitions.csv through IDF's gen_esp32part.py equals TinyUF2's
  partitions-16MB-ota4MB.csv (copied below), and passes check_layout;
- install: a stand-in TinyUF2 zip plus the app makes one image with the
  app at 0x10000, otadata on ota_0 and TinyUF2's drive app kept at 0x810000;
- the real build's .uf2 against its .bin, when build/ has them.
Needs Python only (gen_esp32part.py from IDF_PATH or C:/Espressif when there)."""
import glob
import io
import os
import random
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
NODE = HERE.parent
sys.path.insert(0, str(NODE / "uf2"))
import node_images as ni  # noqa: E402

# Adafruit TinyUF2 ports/espressif/partitions-16MB-ota4MB.csv (board lilygo_ttgo_tbeam_1w, release 0.36.0)
TINYUF2_CSV = """nvs,      data, nvs,      0x9000,  20K,
otadata,  data, ota,      0xe000,  8K,
ota_0,    app,  ota_0,   0x10000,  4096K,
ota_1,    app,  ota_1,  0x410000,  4096K,
uf2,      app,  factory,0x810000,  256K,
ffat,     data, fat,    0x850000,  7872K,
"""

checks = fails = 0


def check(cond, what):
    global checks, fails
    checks += 1
    if not cond:
        fails += 1
        print("FAIL " + what)


def gen_part():
    for root in [os.environ.get("IDF_PATH", "")] + sorted(glob.glob("C:/Espressif/frameworks/esp-idf-v*"), reverse=True):
        p = Path(root) / "components" / "partition_table" / "gen_esp32part.py"
        if root and p.exists():
            return p
    return None


def main():
    rnd = random.Random(12)
    app = b"\xe9" + bytes(rnd.randrange(256) for _ in range(70000 + 77))
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        (t / "app.bin").write_bytes(app)
        ni.to_uf2(t / "app.bin", t / "app.uf2")
        u = (t / "app.uf2").read_bytes()
        errs, info = ni.check_uf2(u, app)
        check(not errs, f"good uf2 passes: {errs}")
        check(info["blocks"] == (len(app) + 255) // 256 and len(u) == info["blocks"] * 512, "block count")
        check(struct.unpack_from("<I", u, 28)[0] == 0xC47E5767, "family in block 0")
        # the reverse: uf2conv.py back to .bin gives the app (zero tail)
        subprocess.run([sys.executable, str(NODE / "uf2" / "uf2conv.py"), str(t / "app.uf2"), "-o", str(t / "back.bin")],
                       capture_output=True, check=True)
        back = (t / "back.bin").read_bytes()
        check(back[:len(app)] == app and not any(back[len(app):]), "uf2conv.py reads its .uf2 back to the app")

        bad = bytearray(u); struct.pack_into("<I", bad, 512 * 3 + 28, 0x1C5F21B0)   # ESP32-S2's family
        check(any("family" in e for e in ni.check_uf2(bytes(bad), app)[0]), "wrong family caught")
        bad = bytearray(u); bad[512 * 2:512 * 3], bad[512 * 5:512 * 6] = u[512 * 5:512 * 6], u[512 * 2:512 * 3]
        check(ni.check_uf2(bytes(bad), app)[0] != [], "blocks out of order caught")
        bad = bytearray(u); bad[512 * 7 + 40] ^= 1
        check(any("differs" in e for e in ni.check_uf2(bytes(bad), app)[0]), "changed payload byte caught")
        check(ni.check_uf2(u[:-512], app)[0] != [], "missing last block caught")
        check(ni.check_uf2(u[:-3], app)[0] != [], "torn file caught")
        bad = bytearray(u); struct.pack_into("<I", bad, 512 * 4 + 12, 0x2000 + 4 * 256)   # base 0x2000, uf2conv's default
        check(any("target" in e for e in ni.check_uf2(bytes(bad), app)[0]), "wrong base address caught")

        # otadata: IDF's ota select entry, CRC as bootloader_common_ota_select_crc
        od = ni.otadata_ota0()
        seq, = struct.unpack_from("<I", od, 0)
        crc, = struct.unpack_from("<I", od, 28)
        check(len(od) == 0x2000 and seq == 1 and crc == (zlib.crc32(b"\x01\0\0\0", 0xFFFFFFFF) & 0xFFFFFFFF), "otadata seq 1 + crc")
        check(crc == 0x4743989A, "otadata crc is IDF's known value for seq 1")
        check(od[32:] == b"\xff" * (0x2000 - 32), "otadata rest blank")

        # the partition table
        gp = gen_part()
        if gp:
            (t / "tinyuf2.csv").write_text(TINYUF2_CSV)
            for name, src in (("ours", NODE / "partitions.csv"), ("tinyuf2", t / "tinyuf2.csv")):
                subprocess.run([sys.executable, str(gp), "--flash-size", "16MB", str(src), str(t / f"{name}.bin")],
                               capture_output=True, check=True)
            ours, theirs = (t / "ours.bin").read_bytes(), (t / "tinyuf2.bin").read_bytes()
            check(ni.parse_ptable(ours) == ni.parse_ptable(theirs), "partitions.csv == TinyUF2's layout")
            check(ours == theirs, "partitions.csv makes the same binary table as TinyUF2's")
            check(ni.check_layout(ni.parse_ptable(ours), len(app)) == [], "layout check passes")
            check(ni.check_layout(ni.parse_ptable(ours), 0x400001) != [], "an app over 4 MB is caught")
            pt = ni.parse_ptable(ours)
            check([p[0] for p in pt] == ["nvs", "otadata", "ota_0", "ota_1", "uf2", "ffat"], "partition order")
        else:
            print("note: no gen_esp32part.py (IDF_PATH): partition table checks skipped")
            ours = None

        # install image from a stand-in TinyUF2 release zip
        if ours:
            comb = bytearray(b"\xff" * (0x810000 + 0x1000))
            comb[0:16] = b"\xe9" + b"BOOTLOADER-----"
            comb[0x8000:0x8000 + len(ours)] = ours
            comb[0x810000:0x810010] = b"\xe9" + b"TINYUF2-APP----"
            zb = io.BytesIO()
            with zipfile.ZipFile(zb, "w") as z:
                z.writestr("tinyuf2-lilygo_ttgo_tbeam_1w-0.36.0/combined.bin", bytes(comb))
            (t / "tu.zip").write_bytes(zb.getvalue())
            r = subprocess.run([sys.executable, str(NODE / "uf2" / "node_images.py"), "install", "--zip", str(t / "tu.zip"),
                                "--app", str(t / "app.bin"), "-o", str(t / "install.bin")], capture_output=True, text=True)
            check(r.returncode == 0, "install runs: " + r.stdout + r.stderr)
            img = (t / "install.bin").read_bytes() if (t / "install.bin").exists() else b""
            check(img[:16] == bytes(comb[:16]), "install: TinyUF2's bootloader at 0x0")
            check(img[0x8000:0x8000 + len(ours)] == ours, "install: table at 0x8000")
            check(img[0xE000:0x10000] == od, "install: otadata boots ota_0")
            check(img[0x10000:0x10000 + len(app)] == app, "install: app at 0x10000")
            check(img[0x810000:0x810010] == bytes(comb[0x810000:0x810010]), "install: TinyUF2's drive app kept at 0x810000")
            # a TinyUF2 for another layout is refused
            comb2 = bytearray(comb); comb2[0x8000:0x8000 + 0xC00] = b"\xff" * 0xC00
            zb = io.BytesIO()
            with zipfile.ZipFile(zb, "w") as z:
                z.writestr("combined.bin", bytes(comb2))
            (t / "tu2.zip").write_bytes(zb.getvalue())
            r = subprocess.run([sys.executable, str(NODE / "uf2" / "node_images.py"), "install", "--zip", str(t / "tu2.zip"),
                                "--app", str(t / "app.bin"), "-o", str(t / "install2.bin")], capture_output=True, text=True)
            check(r.returncode != 0, "install refuses a TinyUF2 with another table")

    # settings across the layout change: a 24 KB NVS with ints, strings and a
    # blob over two pages, moved to 20 KB by `node_images.py nvs`
    idf_py = next(iter(sorted(glob.glob("C:/Espressif/python_env/idf5.5_py3.11_env/Scripts/python.exe"))), None)
    if idf_py and subprocess.run([idf_py, "-c", "import esp_idf_nvs_partition_gen"], capture_output=True).returncode == 0:
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            blob = bytes(rnd.randrange(256) for _ in range(5000))
            rows = ["key,type,encoding,value", "node,namespace,,", "fan,data,u8,2", "pw_port,data,u16,47011",
                    "pw_dest,data,u32,4294967295", "temp,data,i32,-40", "name,data,string,LakeShark, node 1",
                    "big,data,base64," + __import__("base64").b64encode(blob).decode(), "nodeui,namespace,,",
                    "cfg,data,hex2bin,0501000100", "nvs.net80211,namespace,,", "opmode,data,u8,1"]
            (t / "old.csv").write_text("\n".join(rows[:6]) + '\n"name",data,string,"LakeShark, node 1"\n' + "\n".join(rows[7:]) + "\n")
            r = subprocess.run([idf_py, "-m", "esp_idf_nvs_partition_gen", "generate", str(t / "old.csv"), str(t / "old.bin"), "0x6000"],
                               capture_output=True, text=True)
            check(r.returncode == 0, "old 24 KB NVS made: " + r.stdout[-300:] + r.stderr[-300:])
            old = ni.nvs_read((t / "old.bin").read_bytes())
            check(old.get(("node", "big")) == ("blob", blob), "parser reads a multi-page blob")
            check(old.get(("node", "name")) == ("str", "LakeShark, node 1"), "parser reads a string")
            check(old.get(("node", "temp")) == ("i32", -40), "parser reads an i32")
            r = subprocess.run([idf_py, str(NODE / "uf2" / "node_images.py"), "nvs", str(t / "old.bin"), "-o", str(t / "new.bin")],
                               capture_output=True, text=True)
            check(r.returncode == 0, "nvs move runs: " + r.stdout + r.stderr)
            new = ni.nvs_read((t / "new.bin").read_bytes()) if (t / "new.bin").exists() else {}
            want = {k: v for k, v in old.items() if k[0] != "nvs.net80211"}
            check(new == want and (t / "new.bin").stat().st_size == 0x5000, "20 KB NVS holds every key but the Wi-Fi cache")
    else:
        print("note: no IDF python with esp_idf_nvs_partition_gen: NVS move checks skipped")

    # the real build
    for u2 in sorted((NODE / "build").glob("lakeshark-node-tbeam1w2-*.uf2")):
        b = u2.with_suffix(".bin")
        if not b.exists():
            continue
        errs, info = ni.check_uf2(u2.read_bytes(), b.read_bytes())
        check(not errs, f"{u2.name}: {errs}")
        print(f"{u2.name}: {info['blocks']} blocks for {b.stat().st_size} bytes")
        full = u2.with_name(u2.stem + "-full.bin")
        if full.exists():
            f = full.read_bytes()
            check(f[0x10000:0x10000 + b.stat().st_size] == b.read_bytes(), f"{full.name}: app at 0x10000")
            check(f[0xE000:0x10000] == ni.otadata_ota0(), f"{full.name}: otadata on ota_0")
            check(ni.check_layout(ni.parse_ptable(f[0x8000:0x8C00]), b.stat().st_size) == [], f"{full.name}: layout")

    print(f"{checks} checks, {fails} failed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
