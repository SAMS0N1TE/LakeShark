#!/usr/bin/env python3
"""Release images for the LakeShark Node on the T-Beam 1W2 (UF2.md).

    python uf2/node_images.py build --build-dir build --version 0.12.0
        after `idf.py build` (the node's CMakeLists runs this): writes, next to
        the app .bin,
          lakeshark-node-tbeam1w2-<v>.bin       the app (ota_0, 0x10000)
          lakeshark-node-tbeam1w2-<v>.uf2       the app for a TinyUF2 drive
          lakeshark-node-tbeam1w2-<v>-full.bin  bootloader + table + otadata + app, from 0x0
          otadata_ota0.bin                      otadata that boots ota_0
        and checks the .uf2 back against the .bin.
    python uf2/node_images.py check FILE.uf2 [--bin APP.bin]
    python uf2/node_images.py install --zip tinyuf2-lilygo_ttgo_tbeam_1w-0.36.0.zip --app APP.bin -o OUT.bin
        one image with TinyUF2 (bootloader, table, its drive app at 0x810000)
        and the node in ota_0, for one `esptool write-flash 0x0 OUT.bin`.
    python uf2/node_images.py install --download 0.36.0 --app APP.bin -o OUT.bin
        the same, fetching TinyUF2's release zip from GitHub first.
    python uf2/node_images.py nvs OLD_NVS.bin -o NEW_NVS.bin
        settings across the layout change: the 24 KB NVS of fw 0.11.0 and older
        (read from 0x9000, 0x6000 bytes; or a whole flash dump) as the 20 KB
        NVS of TinyUF2's table, every key checked; write it at 0x9000 after
        the full image. Needs IDF's python (esp_idf_nvs_partition_gen).

The .uf2 is made by Microsoft's uf2conv.py (MIT, vendored here with its
families list); the check below is this file's own parser, so the two agree
only when the file is right.
"""
import argparse, hashlib, io, json, struct, subprocess, sys, urllib.request, zipfile, zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
FAMILY_ESP32S3 = 0xC47E5767
UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30
UF2_FLAG_FAMILY = 0x2000
NAME = "lakeshark-node-tbeam1w2"
# partitions.csv: TinyUF2's partitions-16MB-ota4MB.csv
LAYOUT = {"nvs": (1, 0x02, 0x9000, 0x5000), "otadata": (1, 0x00, 0xE000, 0x2000),
          "ota_0": (0, 0x10, 0x10000, 0x400000), "ota_1": (0, 0x11, 0x410000, 0x400000),
          "uf2": (0, 0x00, 0x810000, 0x40000), "ffat": (1, 0x81, 0x850000, 0x7B0000)}
APP_OFFSET, UF2_APP_OFFSET, OTADATA_OFFSET, PTABLE_OFFSET = 0x10000, 0x810000, 0xE000, 0x8000
TINYUF2_ZIP = "https://github.com/adafruit/tinyuf2/releases/download/{v}/tinyuf2-lilygo_ttgo_tbeam_1w-{v}.zip"
# sha256 of the release zips this was made against (GitHub's asset digest); another version is
# taken with a warning, a known version with another hash is refused
TINYUF2_SHA256 = {"0.36.0": "823d5e38bf446d67a48050c6d138c403c994b4e58f7a69402255bf7da78f94f7"}


def otadata_ota0():
    """Both otadata sectors: the first holds ota_seq 1 (ota_0), the second is
    blank. CRC as IDF's otatool.py: crc32 of the 4 seq bytes, start 0xFFFFFFFF."""
    seq = struct.pack("<I", 1)
    entry = seq + b"\xff" * 20 + struct.pack("<I", 0xFFFFFFFF) + struct.pack("<I", zlib.crc32(seq, 0xFFFFFFFF) & 0xFFFFFFFF)
    return entry + b"\xff" * (0x2000 - len(entry))


def parse_ptable(b):
    """The binary partition table: 32-byte entries, magic 0x50AA."""
    out = []
    for i in range(0, min(len(b), 0xC00), 32):
        e = b[i:i + 32]
        if len(e) < 32 or e[:2] != b"\xaa\x50":
            break
        ptype, sub, off, size = e[2], e[3], *struct.unpack_from("<II", e, 4)
        out.append((e[12:28].split(b"\0")[0].decode(errors="replace"), ptype, sub, off, size))
    return out


def check_layout(pt, app_len=None):
    errs, have = [], {p[0]: p[1:] for p in pt}
    for name, want in LAYOUT.items():
        if have.get(name) != want:
            errs.append(f"partition {name}: {have.get(name)} where TinyUF2's layout has {want}")
    if app_len is not None and app_len > LAYOUT["ota_0"][3]:
        errs.append(f"app {app_len} bytes does not fit ota_0 ({LAYOUT['ota_0'][3]})")
    return errs


def check_uf2(u, app=None, family=FAMILY_ESP32S3):
    """Every block: magics, family flag and ID, 256-byte payload, numbering,
    target = offset in ota_0 (base 0). With app: payload == app byte for
    byte, and the last block's tail is zeros. Returns (errors, info)."""
    errs = []
    if len(u) % 512 or not u:
        return [f"size {len(u)} is not a whole number of 512-byte blocks"], {}
    n = len(u) // 512
    data = bytearray()
    for i in range(n):
        b = u[i * 512:(i + 1) * 512]
        m0, m1, flags, addr, size, no, total, fam = struct.unpack_from("<8I", b)
        (me,) = struct.unpack_from("<I", b, 508)
        where = f"block {i}"
        if (m0, m1, me) != (UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END):
            errs.append(f"{where}: bad magic")
        if not flags & UF2_FLAG_FAMILY or fam != family:
            errs.append(f"{where}: family {fam:#010x} flags {flags:#x}, want {family:#010x}")
        if flags & 1:
            errs.append(f"{where}: not-main-flash flag set")
        if size != 256:
            errs.append(f"{where}: payload {size} bytes, want 256")
        if no != i or total != n:
            errs.append(f"{where}: numbered {no}/{total}, want {i}/{n}")
        if addr != i * 256:
            errs.append(f"{where}: target {addr:#x}, want {i * 256:#x} (base 0 = start of ota_0)")
        data += b[32:32 + 256]
        if len(errs) > 8:
            break
    info = {"blocks": n, "family": family, "payload": len(data)}
    if app is not None:
        if (len(app) + 255) // 256 != n:
            errs.append(f"{n} blocks for a {len(app)}-byte app, want {(len(app) + 255) // 256}")
        if bytes(data[:len(app)]) != app:
            errs.append("payload differs from the app .bin")
        if any(data[len(app):]):
            errs.append("tail of the last block is not zero")
    if n * 256 > LAYOUT["ota_0"][3]:
        errs.append(f"{n * 256} bytes do not fit ota_0")
    return errs, info


def to_uf2(app_path, out_path):
    r = subprocess.run([sys.executable, str(HERE / "uf2conv.py"), str(app_path), "-c", "-b", "0x0",
                        "-f", f"{FAMILY_ESP32S3:#x}", "-o", str(out_path)], capture_output=True, text=True)
    if r.returncode:
        sys.exit("node_images: uf2conv.py failed\n" + r.stdout + r.stderr)


def merge(parts):
    """parts: [(offset, bytes)] -> one image from 0x0, gaps 0xFF."""
    end = max(o + len(b) for o, b in parts)
    img = bytearray(b"\xff" * end)
    for o, b in sorted(parts):
        img[o:o + len(b)] = b
    return bytes(img)


def cmd_build(a):
    bd = Path(a.build_dir)
    fa = json.loads((bd / "flasher_args.json").read_text())
    files = {int(k, 0): bd / v for k, v in fa["flash_files"].items()}
    app_path = bd / fa["app"]["file"]
    app = app_path.read_bytes()
    if int(fa["app"]["offset"], 0) != APP_OFFSET:
        sys.exit(f"node_images: the app is set to flash at {fa['app']['offset']}, not ota_0 {APP_OFFSET:#x} (CMakeLists.txt)")
    pt = (bd / fa["partition-table"]["file"]).read_bytes()
    errs = check_layout(parse_ptable(pt), len(app))
    od = otadata_ota0()
    (bd / "otadata_ota0.bin").write_bytes(od)
    files[OTADATA_OFFSET] = bd / "otadata_ota0.bin"
    v = a.version
    out_bin, out_uf2, out_full = bd / f"{NAME}-{v}.bin", bd / f"{NAME}-{v}.uf2", bd / f"{NAME}-{v}-full.bin"
    out_bin.write_bytes(app)
    to_uf2(app_path, out_uf2)
    e2, info = check_uf2(out_uf2.read_bytes(), app)
    errs += e2
    parts = [(o, p.read_bytes()) for o, p in files.items()]
    if APP_OFFSET not in files:
        parts.append((APP_OFFSET, app))
    out_full.write_bytes(merge(parts))
    for e in errs:
        print("node_images: " + e)
    if errs:
        return 1
    print(f"node_images: {out_uf2.name} {info['blocks']} blocks, family {FAMILY_ESP32S3:#010x}, payload == app "
          f"({len(app)} bytes, sha256 {hashlib.sha256(app).hexdigest()[:16]}); {out_full.name} {len(out_full.read_bytes())} bytes")
    return 0


def cmd_check(a):
    u = Path(a.uf2).read_bytes()
    errs, info = check_uf2(u, Path(a.bin).read_bytes() if a.bin else None)
    for e in errs:
        print("node_images: " + e)
    print(f"node_images: {a.uf2}: {info.get('blocks', 0)} blocks, {'BAD' if errs else 'OK'}")
    return 1 if errs else 0


def zip_member(z, base):
    for n in z.namelist():
        if n.rsplit("/", 1)[-1] == base:
            return z.read(n)
    sys.exit(f"node_images: no {base} in the TinyUF2 zip")


def cmd_install(a):
    if a.download:
        url = TINYUF2_ZIP.format(v=a.download)
        print("node_images: fetching " + url)
        with urllib.request.urlopen(url, timeout=60) as r:
            zb = r.read()
        h = hashlib.sha256(zb).hexdigest()
        want = TINYUF2_SHA256.get(a.download)
        if want and h != want:
            sys.exit(f"node_images: {url} has sha256 {h}, not the release's {want}: not used")
        if not want:
            print(f"node_images: no known sha256 for TinyUF2 {a.download}; check it against the release page")
        zp = Path(a.out).with_name(url.rsplit("/", 1)[-1])
        zp.write_bytes(zb)
        print(f"node_images: {zp} {len(zb)} bytes sha256 {h}")
    else:
        zb = Path(a.zip).read_bytes()
    z = zipfile.ZipFile(io.BytesIO(zb))
    combined = zip_member(z, "combined.bin")
    app = Path(a.app).read_bytes()
    errs = check_layout(parse_ptable(combined[PTABLE_OFFSET:PTABLE_OFFSET + 0xC00]), len(app))
    if len(combined) < UF2_APP_OFFSET + 1 or combined[UF2_APP_OFFSET] != 0xE9:
        errs.append("combined.bin has no app image (0xE9) at 0x810000: not a TinyUF2 for this layout")
    if app[:1] != b"\xe9":
        errs.append("the app .bin does not start with an ESP image header (0xE9)")
    for e in errs:
        print("node_images: " + e)
    if errs:
        return 1
    img = merge([(0, combined), (OTADATA_OFFSET, otadata_ota0()), (APP_OFFSET, app)])
    Path(a.out).write_bytes(img)
    print(f"node_images: {a.out} {len(img)} bytes: TinyUF2 bootloader + table + drive app (0x810000), node app in "
          f"ota_0 (0x10000), otadata on ota_0. Flash with: esptool --chip esp32s3 write-flash 0x0 {Path(a.out).name}")
    return 0


# ---------------------------------------------------------------- NVS move
NVS_PAGE, NVS_ENTRIES = 0x1000, 126
NVS_INT = {0x01: "u8", 0x11: "i8", 0x02: "u16", 0x12: "i16", 0x04: "u32", 0x14: "i32", 0x08: "u64", 0x18: "i64"}
NVS_FMT = {"u8": "<B", "i8": "<b", "u16": "<H", "i16": "<h", "u32": "<I", "i32": "<i", "u64": "<Q", "i64": "<q"}


def nvs_read(img):
    """{(namespace, key): (kind, value)} of an NVS image's written entries;
    kind is an int type name, "str" or "blob" (bytes)."""
    ents = []
    for po in range(0, len(img) - NVS_PAGE + 1, NVS_PAGE):
        st, = struct.unpack_from("<I", img, po)
        if st not in (0xFFFFFFFE, 0xFFFFFFFC):   # active, full
            continue
        bm = img[po + 32:po + 64]
        i = 0
        while i < NVS_ENTRIES:
            state = bm[i // 4] >> ((i % 4) * 2) & 3
            e = img[po + 64 + 32 * i:po + 96 + 32 * i]
            span = max(e[2], 1)
            if state == 2:
                ents.append((e, img[po + 96 + 32 * i:po + 64 + 32 * (i + span)]))
            i += span if state == 2 else 1
    names = {e[24]: e[8:24].split(b"\0")[0].decode() for e, _ in ents if e[0] == 0 and e[1] == 0x01}
    out, chunks, idx = {}, {}, []
    for e, tail in ents:
        ns, ty, ci = e[0], e[1], e[3]
        if ns == 0 or ns not in names:
            continue
        key = e[8:24].split(b"\0")[0].decode()
        if ty in NVS_INT:
            k = NVS_INT[ty]
            out[(names[ns], key)] = (k, struct.unpack_from(NVS_FMT[k], e, 24)[0])
        elif ty in (0x21, 0x41, 0x42):
            size, = struct.unpack_from("<H", e, 24)
            data = bytes(tail[:size])
            if zlib.crc32(data, 0xFFFFFFFF) & 0xFFFFFFFF != struct.unpack_from("<I", e, 28)[0]:
                raise ValueError(f"NVS {names[ns]}:{key}: data CRC does not match")
            if ty == 0x21:
                out[(names[ns], key)] = ("str", data.split(b"\0")[0].decode("utf-8", "replace"))
            elif ty == 0x41:
                out[(names[ns], key)] = ("blob", data)
            else:
                chunks[(names[ns], key, ci)] = data
        elif ty == 0x48:
            size, count, start = struct.unpack_from("<IBB", e, 24)
            idx.append((names[ns], key, size, count, start))
    for ns, key, size, count, start in idx:
        parts = [chunks.get((ns, key, start + n)) for n in range(count)]
        if None in parts:
            raise ValueError(f"NVS {ns}:{key}: blob chunk missing")
        data = b"".join(parts)
        if len(data) != size:
            raise ValueError(f"NVS {ns}:{key}: blob is {len(data)} bytes, its index says {size}")
        out[(ns, key)] = ("blob", data)
    return out


def nvs_csv(vals):
    import base64, csv
    f = io.StringIO()
    w = csv.writer(f, lineterminator="\n")
    w.writerow(["key", "type", "encoding", "value"])
    for ns in sorted({n for n, _ in vals}):
        w.writerow([ns, "namespace", "", ""])
        for (n, key), (kind, v) in sorted(vals.items()):
            if n != ns:
                continue
            if kind == "str":
                w.writerow([key, "data", "string", v])
            elif kind == "blob":
                w.writerow([key, "data", "base64", base64.b64encode(v).decode()])
            else:
                w.writerow([key, "data", kind, str(v)])
    return f.getvalue()


def cmd_nvs(a):
    old = Path(a.old).read_bytes()
    if len(old) == 0x1000000:   # a whole flash: the old table's NVS
        old = old[0x9000:0xF000]
    vals = nvs_read(old)
    # nvs.net80211 is the Wi-Fi driver's own cache, rebuilt at esp_wifi_init; the generator
    # also adds STA entries of its own whenever sta.ssid is in the list, so it stays behind
    skipped = sorted(k for k in vals if k[0] == "nvs.net80211")
    for k in skipped:
        del vals[k]
    new_size = 0x5000
    csvp = Path(a.out).with_suffix(".csv")
    csvp.write_text(nvs_csv(vals), encoding="utf-8")
    r = subprocess.run([sys.executable, "-m", "esp_idf_nvs_partition_gen", "generate", str(csvp), a.out, hex(new_size)],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"node_images: nvs_partition_gen failed:\n{r.stdout}{r.stderr}")
    back = nvs_read(Path(a.out).read_bytes())
    bad = [k for k in vals if back.get(k) != vals[k]] + [k for k in back if k not in vals]
    if bad:
        sys.exit(f"node_images: the new NVS differs at {', '.join(f'{n}:{k}' for n, k in bad[:5])}")
    if not a.keep_csv:
        csvp.unlink()
    print(f"node_images: {a.out}: {len(vals)} keys in {len({n for n, _ in vals})} namespaces, each read back equal"
          f"{f' ({len(skipped)} Wi-Fi driver cache keys left out)' if skipped else ''}; "
          f"write it with: esptool --chip esp32s3 write-flash 0x9000 {Path(a.out).name}")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build"); b.add_argument("--build-dir", required=True); b.add_argument("--version", required=True)
    c = sub.add_parser("check"); c.add_argument("uf2"); c.add_argument("--bin")
    i = sub.add_parser("install"); g = i.add_mutually_exclusive_group(required=True)
    g.add_argument("--zip"); g.add_argument("--download", metavar="VERSION")
    i.add_argument("--app", required=True); i.add_argument("-o", "--out", required=True)
    n = sub.add_parser("nvs"); n.add_argument("old"); n.add_argument("-o", "--out", required=True)
    n.add_argument("--keep-csv", action="store_true")
    a = ap.parse_args()
    return {"build": cmd_build, "check": cmd_check, "install": cmd_install, "nvs": cmd_nvs}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
