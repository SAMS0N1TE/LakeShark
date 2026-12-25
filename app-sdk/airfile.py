"""Recordings an app can be developed against: what a file of I/Q is, and which
one is on the air in the simulator (bench/shims/ls_lap_air.c plays it).

They live in APP/air beside the code; APP/air/air.json says what each one is and
which is on:

    {"on": "roof.cu8", "files": {"roof.cu8": {"format": "u8", "rate": 2400000,
     "center": 162550000}}, "follow": false}

What a file does not say (raw samples say nothing) is read from its name, as
rtl_433, gqrx, SDR#, HDSDR and SDR++ write it, or from a .sigmf-meta or HackRF
.TXT beside it; what is still missing is asked for. follow: the recording is
wherever the app listens, not where it was made. The store does not get air/.
"""
import json
import re
import struct
from pathlib import Path

SIZES = {"u8": 2, "s8": 2, "s16": 4, "f32": 8}
SUFFIX = {".cu8": "u8", ".cs8": "s8", ".cs16": "s16", ".cf32": "f32", ".cfile": "f32", ".fc32": "f32", ".c16": "s16", ".c8": "s8",
          ".u8": "u8", ".s8": "s8", ".s16": "s16", ".iq": "s16", ".raw": "f32", ".bin": "u8", ".sigmf-data": "f32", ".wav": "s16"}
SIGMF = {"cu8": "u8", "ci8": "s8", "ci16_le": "s16", "cf32_le": "f32"}


class AirError(ValueError):
    pass


def folder(app):
    return Path(app) / "air"


def _number(text, unit):
    return round(float(text) * {"": 1, "k": 1e3, "m": 1e6, "g": 1e9}[(unit or "").lower()])


def from_name(name):
    """(centre, rate) as the usual programs put them in a file's name; None where it does not say."""
    center = rate = None
    m = re.search(r"(\d+(?:\.\d+)?)([kMG])(?:Hz)?[_ -].*?(\d+(?:\.\d+)?)([kM])(?:s?ps|Hz|\b)", name)          # g001_433.92M_250k.cu8
    if m:
        return _number(m[1], m[2]), _number(m[3], m[4])
    m = re.search(r"_(\d{6,10})_(\d{4,8})_fc", name)                                                      # gqrx_20200101_101500_433920000_2400000_fc.raw
    if m:
        return int(m[1]), int(m[2])
    m = re.search(r"(?<!\d)(\d{5,10})\s*Hz", name)                                                        # SDR# and SDR++: ..._433920000Hz_IQ.wav
    if m:
        center = int(m[1])
    else:
        m = re.search(r"(?<!\d)(\d{3,7})\s*kHz", name)                                                    # HDSDR_20200101_101500Z_162550kHz_RF.wav
        if m:
            center = int(m[1]) * 1000
    m = re.search(r"(\d+(?:\.\d+)?)([kM])(?:sps|S/s|SPS)", name)
    if m:
        rate = _number(m[1], m[2])
    return center, rate


def _wav(path):
    with path.open("rb") as f:
        head = f.read(12)
        if head[:4] not in (b"RIFF", b"RF64") or head[8:12] != b"WAVE":
            raise AirError("%s is not a WAV file" % path.name)
        fmt, center = None, None
        while True:
            h = f.read(8)
            if len(h) < 8:
                raise AirError("%s has no samples in it" % path.name)
            kind, n = h[:4], struct.unpack("<I", h[4:])[0]
            if kind == b"fmt ":
                fmt = struct.unpack("<HHIIHH", f.read(n)[:16])
            elif kind == b"auxi":                                    # SpectraVue, HDSDR, SDR Console: two times, then the centre
                aux = f.read(n)
                if len(aux) >= 36:
                    center = struct.unpack("<I", aux[32:36])[0] or None
            elif kind == b"data":
                if not fmt or fmt[1] != 2:
                    raise AirError("%s is sound, not I/Q: it has %s channel" % (path.name, fmt[1] if fmt else "no"))
                kinds = {(1, 8): "u8", (1, 16): "s16", (3, 32): "f32"}
                code = 3 if fmt[0] == 3 or (fmt[0] == 0xFFFE and fmt[5] == 32) else 1
                if (code, fmt[5]) not in kinds:
                    raise AirError("%s has %d-bit samples: 8, 16 and 32-bit float play" % (path.name, fmt[5]))
                left = path.stat().st_size - f.tell()
                return {"format": kinds[code, fmt[5]], "rate": fmt[2], "center": center, "offset": f.tell(), "bytes": left if n in (0, 0xFFFFFFFF) else min(n, left)}
            else:
                f.seek(n, 1)
            if n & 1:
                f.seek(1, 1)


def look(path):
    """What a file is, as far as it says: {format, rate, center, offset, bytes}, None for what it does not."""
    path = Path(path)
    kind = path.suffix.lower()
    if kind not in SUFFIX:
        raise AirError("%s: I/Q as .cu8 .cs8 .cs16 .cf32 .wav .raw or .sigmf-data" % path.name)
    if kind == ".wav":
        out = _wav(path)
    else:
        out = {"format": SUFFIX[kind], "rate": None, "center": None, "offset": 0, "bytes": path.stat().st_size}
    meta, text = path.with_suffix(".sigmf-meta"), path.with_suffix(".TXT")
    if kind == ".sigmf-data" and meta.is_file():
        j = json.loads(meta.read_text(encoding="utf-8"))
        g, cap = j.get("global", {}), (j.get("captures") or [{}])[0]
        if g.get("core:datatype") not in SIGMF:
            raise AirError("%s holds %s: cu8, ci8, ci16_le and cf32_le play" % (path.name, g.get("core:datatype")))
        out.update(format=SIGMF[g["core:datatype"]], rate=round(g["core:sample_rate"]) if g.get("core:sample_rate") else None,
                   center=round(cap["core:frequency"]) if cap.get("core:frequency") else None)
    elif text.is_file():                                             # PortaPack: BBD_0001.C16 with BBD_0001.TXT
        said = dict(re.findall(r"(\w+)\s*=\s*(\d+)", text.read_text(errors="replace")))
        out["rate"], out["center"] = int(said.get("sample_rate", 0)) or None, int(said.get("center_frequency", 0)) or None
    center, rate = from_name(path.stem)
    out["rate"], out["center"] = out["rate"] or rate, out["center"] or center
    return out


def read(app):
    try:
        j = json.loads((folder(app) / "air.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        j = {}
    return {"on": j.get("on"), "follow": bool(j.get("follow")), "files": j.get("files") if isinstance(j.get("files"), dict) else {}}


def write(app, j):
    folder(app).mkdir(exist_ok=True)
    (folder(app) / "air.json").write_text(json.dumps(j, indent=1) + "\n", encoding="utf-8", newline="\n")


def about(app, name):
    """One recording: what its file says, then what somebody said about it."""
    path = folder(app) / name
    if Path(name).name != name or not path.is_file():
        raise AirError("there is no air/%s" % name)
    out = look(path)
    out.update({k: v for k, v in read(app)["files"].get(name, {}).items() if v})
    out["name"] = name
    out["pairs"] = out["bytes"] // SIZES[out["format"]]
    out["seconds"] = round(out["pairs"] / out["rate"], 3) if out["rate"] else None
    return out


def every(app):
    out = []
    for p in sorted(folder(app).glob("*")) if folder(app).is_dir() else []:
        if p.suffix.lower() in SUFFIX:
            try:
                out.append(about(app, p.name))
            except (AirError, OSError, ValueError, struct.error) as e:
                out.append({"name": p.name, "error": str(e)})
    return out


def spec(app, name=None):
    """What the simulator is told (LAPSIM_AIR, or the step air=): the recording by that
    name, or the one that is on; "" for none."""
    j = read(app)
    name = name or j["on"]
    if not name:
        return ""
    a = about(app, name)
    if not a["rate"]:
        raise AirError("air/%s: say how many samples a second it has" % name)
    return "%s,%d,%d,%d,%d,%s" % (a["format"], a["rate"], 0 if j["follow"] else a["center"] or 0, a["offset"], a["pairs"], (folder(app) / name).resolve())


def rows(app, name, count, width):
    """count short stretches of width pairs, spread over the recording, as they are in the
    file: Studio's page turns them into the picture. (format, bytes)"""
    a = about(app, name)
    size = SIZES[a["format"]]
    count = max(1, min(count, a["pairs"] // width)) if a["pairs"] >= width else 0
    out = bytearray()
    with (folder(app) / name).open("rb") as f:
        for k in range(count):
            f.seek(a["offset"] + int(k * (a["pairs"] - width) / max(1, count - 1)) * size)
            out += f.read(width * size)
    return a["format"], bytes(out)
