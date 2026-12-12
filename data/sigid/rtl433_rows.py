import os
import re
import sys

ISM = "300-320,433.05-434.79,868-869,902-928"

CATEGORIES = [
    ("tpms", ("tpms", "tire", "tyre")),
    ("key", ("keeloq", "hcs200", "hcs300", "car key", "keyfob", "key fob")),
    ("doorbell", ("doorbell", "door bell", "chime")),
    ("meter", ("meter", "energy", "electricity", "power", "gas ", "ert", "scm", "current cost", "efergy", "kwh")),
    ("alarm", ("smoke", "security", "motion", "pir", "alarm", "leak", "contact", "door sensor", "window", "intrusion")),
    ("weather", ("weather", "temperature", "thermo", "humidity", "hygro", "rain", "wind", "lightning", "soil", "pool",
                 "bbq", "meat", "station", "barometer", "uv ", "sensor")),
    ("remote", ("remote", "button", "switch", "garage", "gate", "outlet", "socket", "dimmer", "light", "fan",
                "blind", "shutter", "awning", "transmitter", "controller", "car")),
]

RATE_KIND = {
    "OOK_PULSE_PCM": "pcm", "OOK_PULSE_RZ": "pcm", "OOK_PULSE_NRZS": "pcm", "FSK_PULSE_PCM": "pcm",
    "OOK_PULSE_MANCHESTER_ZEROBIT": "half", "FSK_PULSE_MANCHESTER_ZEROBIT": "half",
    "OOK_PULSE_PWM": "pwm", "FSK_PULSE_PWM": "pwm", "OOK_PULSE_PPM": "pwm", "OOK_PULSE_DMC": "pwm",
    "OOK_PULSE_PIWM_RAW": "pwm", "OOK_PULSE_PIWM_DC": "pwm",
}

BLOCK = re.compile(r"r_device\s+const\s+(\w+)\s*=\s*\{(.*?)\n\};", re.S)
FIELD = re.compile(r"\.(\w+)\s*=\s*([^,\n]+)")


def number(v):
    v = v.strip().rstrip(",")
    try:
        return float(eval(v, {"__builtins__": {}}, {}))
    except Exception:
        return 0.0


def category(name):
    low = name.lower()
    for cat, words in CATEGORIES:
        if any(re.search(r"\b" + re.escape(w.strip()) + r"\b", low) for w in words):
            return cat
    return "ism"


def band(name):
    low = name.lower()
    if "868" in low:
        return "868-869"
    if "915" in low or "902" in low:
        return "902-928"
    if "315" in low:
        return "300-320"
    if "433" in low:
        return "433.05-434.79"
    return ISM


def rates(kind, short, long_):
    if short <= 0:
        return None
    if kind == "pcm":
        period = long_ if long_ > 0 else short
        hi = 1e6 / period
        lo = hi
    elif kind == "half":
        hi = 1e6 / short
        lo = hi / 2
    else:
        hi = 1e6 / short
        lo = 1e6 / (short + (long_ if long_ > 0 else short))
    lo, hi = int(round(lo)), int(round(hi))
    if hi < 50 or lo < 1:
        return None
    return "%d" % lo if lo == hi else "%d-%d" % (lo, hi)


def slug(s):
    s = re.sub(r"[^a-z0-9]+", "-", s.lower()).strip("-")
    return s


def main():
    src = os.path.join(sys.argv[1], "src", "devices")
    seen = set()
    out = []
    skipped = []
    for fn in sorted(os.listdir(src)):
        if not fn.endswith(".c"):
            continue
        text = open(os.path.join(src, fn), encoding="utf-8", errors="replace").read()
        if "any later version" not in text:
            skipped.append(fn)
            continue
        for var, body in BLOCK.findall(text):
            f = dict((k, v.strip()) for k, v in FIELD.findall(body))
            if number(f.get("disabled", "0")) >= 1:
                continue
            mod = f.get("modulation", "").strip()
            kind = RATE_KIND.get(mod)
            if not kind:
                continue
            name = re.sub(r'^"|"$', "", f.get("name", "").strip())
            name = re.sub(r"[^ -~]", "", name).replace("|", "/")
            if not name:
                continue
            r = rates(kind, number(f.get("short_width", "0")), number(f.get("long_width", "0")))
            if not r:
                continue
            cat = category(name)
            rid = (cat + "-" + slug(var))[:31].rstrip("-")
            if rid in seen:
                continue
            seen.add(rid)
            fsk = mod.startswith("FSK")
            label = name[:63]
            ext = "fam=ism"
            out.append("%s|%s|%s|%s|%s|%s|burst|%s|rtl_433 src/devices/%s (GPL-2.0-or-later)" % (
                rid, label, band(name), "8000-250000" if fsk else "800-200000", "2FSK" if fsk else "OOK",
                r, ext, fn))
    sys.stdout.write("\n".join(out) + "\n")
    sys.stderr.write("%d rows, %d files skipped without an or-later grant: %s\n" % (len(out), len(skipped), " ".join(skipped)))


if __name__ == "__main__":
    main()
