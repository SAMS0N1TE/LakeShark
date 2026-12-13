#!/usr/bin/env python3
"""Build, check and install LakeShark Node apps (SDK.md).

    python sdk/napp.py build sdk/apps/rfwatch              -> sdk/apps/rfwatch/build/RFWATCH.elf
    python sdk/napp.py build DIR -o OUT.elf --name NAME
    python sdk/napp.py check OUT.elf                       names it calls that the node does not export
    python sdk/napp.py put OUT.elf --port COMx [--name N]  over USB into /apps on the node's card
    python sdk/napp.py put OUT.elf --port COMx --open      and open it

An app folder may hold napp.json, its manifest:

    {"pins": ["led", "button"]}

"pins" lists the pin roles the app uses (napp_pin, napp_gpio_*, napp_pwm,
napp_i2c, napp_uart_*). The build checks them against the firmware's roles
(main/pins_core.c) and puts them in the .elf's ".napp_pins" section; the
node says which of them are not mapped when it opens the app.

An app is every .c file in DIR, built for the ESP32-S3 as a position
independent shared object with no libc of its own: its calls resolve on the
node against main/node_napp_syms.c and the ELF loader's libc table. The
compiler is xtensa-esp32s3-elf-gcc from ESP-IDF's tools (NAPP_CC, PATH, or
C:/Espressif/tools/xtensa-esp-elf/*). `check` runs after every build.
"""
import argparse, glob, json, os, re, shutil, subprocess, sys, time
from pathlib import Path

SDK = Path(__file__).resolve().parent
NODE = SDK.parent
CFLAGS = ["-mlongcalls", "-Os", "-std=gnu11", "-Wall", "-Wextra", "-Werror=implicit-function-declaration",
          "-fPIC", "-fno-common", "-fdata-sections", "-ffunction-sections", "-fvisibility=hidden",
          "-fno-builtin-printf", "-DNAPP_BUILD=1", "-fno-jump-tables", "-fno-tree-switch-conversion"]
LDFLAGS = ["-shared", "-nostdlib", "-nostartfiles", "-e", "napp_main", "-Wl,--gc-sections",
           "-Wl,--strip-all", "-Wl,--strip-discarded"]
STRIP = ["--strip-unneeded", "--remove-section=.comment", "--remove-section=.got.loc", "--remove-section=.dynamic",
         "--remove-section=.xt.lit", "--remove-section=.xt.prop", "--remove-section=.xtensa.info"]


def tool(name):
    cc = os.environ.get("NAPP_CC")
    if cc:
        p = Path(cc)
        return str(p.with_name(p.name.replace("gcc", name))) if name != "gcc" else cc
    exe = "xtensa-esp32s3-elf-" + name
    found = shutil.which(exe)
    if found:
        return found
    for root in sorted(glob.glob("C:/Espressif/tools/xtensa-esp-elf/*"), reverse=True) + \
            sorted(glob.glob(os.path.expanduser("~/.espressif/tools/xtensa-esp-elf/*")), reverse=True):
        hit = glob.glob(f"{root}/**/bin/{exe}*", recursive=True)
        if hit:
            return hit[0]
    sys.exit(f"napp: no {exe}; install ESP-IDF's tools or set NAPP_CC")


def exports():
    """Every name an app may use: the node's table and the loader's libc one."""
    names = set(re.findall(r"^\s*S\((\w+)\)", (NODE / "main" / "node_napp_syms.c").read_text(), re.M))
    lib = NODE / "components" / "elf_loader" / "src" / "esp_elf_symbol.c"
    names |= set(re.findall(r"ESP_ELFSYM_EXPORT\((\w+)\)", lib.read_text()))
    return names


def undefined(elf):
    out = subprocess.run([tool("readelf"), "--dyn-syms", "-W", str(elf)], capture_output=True, text=True, check=True).stdout
    names = set()
    for l in out.splitlines():
        f = l.split()
        if len(f) >= 8 and f[6] == "UND" and f[7]:
            names.add(f[7].split("@")[0])
    return names


def check(elf):
    missing = sorted(undefined(elf) - exports())
    for m in missing:
        print(f"napp: {elf.name} calls {m}, which the node does not export (sdk/include/napp.h lists what it does)")
    return not missing


def roles():
    """The firmware's pin roles: the {"name", PK_ lines of main/pins_core.c."""
    return re.findall(r'^\s*\[PR_\w+\]\s*=\s*\{"(\w+)",\s*PK_', (NODE / "main" / "pins_core.c").read_text(), re.M)


def manifest(src):
    """napp.json in the app folder, checked; {} when there is none."""
    p = Path(src) / "napp.json"
    if not p.exists():
        return {}
    m = json.loads(p.read_text())
    pins = m.get("pins", [])
    if not isinstance(pins, list) or not all(isinstance(x, str) for x in pins):
        sys.exit(f"napp: {p}: \"pins\" is a list of role names")
    known = roles()
    bad = [x for x in pins if x not in known]
    if bad:
        sys.exit(f"napp: {p}: no pin role {', '.join(bad)} (the roles: {' '.join(known)})")
    return m


def pins_of(elf):
    """The roles in an .elf's .napp_pins section, or None."""
    tmp = Path(elf).with_suffix(".pins")
    r = subprocess.run([tool("objcopy"), "--dump-section", f".napp_pins={tmp}", str(elf), str(tmp) + ".elf"], capture_output=True)
    Path(str(tmp) + ".elf").unlink(missing_ok=True)
    data = tmp.read_bytes() if tmp.exists() else b""
    tmp.unlink(missing_ok=True)
    if r.returncode or not data:
        return None
    return data.replace(b"\0", b" ").decode().split()


def build(src, out, name):
    srcs = sorted(Path(src).glob("*.c"))
    if not srcs:
        sys.exit(f"napp: no .c files in {src}")
    out.parent.mkdir(parents=True, exist_ok=True)
    inc = ["-I" + str(SDK / "include"), "-I" + str(NODE / "components" / "rid" / "include"), "-I" + str(src)]
    cmd = [tool("gcc"), *CFLAGS, *inc, f'-DNAPP_FILE="{name}"', *map(str, srcs), *LDFLAGS, "-o", str(out)]
    r = subprocess.run(cmd)
    if r.returncode:
        sys.exit(r.returncode)
    subprocess.run([tool("strip"), *STRIP, str(out)], check=True)
    pins = manifest(src).get("pins", [])
    if pins:   # a section the loader does not load: the node reads it from the file
        sec = out.with_suffix(".pins")
        sec.write_bytes(" ".join(pins).encode() + b"\0")
        subprocess.run([tool("objcopy"), "--add-section", f".napp_pins={sec}", "--set-section-flags", ".napp_pins=contents,readonly",
                        str(out)], check=True)
        sec.unlink()
    ok = check(out)
    print(f"napp: {out} {out.stat().st_size} bytes{'' if ok else ', NOT LOADABLE'}" + (f", pins {' '.join(pins)}" if pins else ""))
    return ok


def put(elf, port, name, do_open):
    import serial
    data = elf.read_bytes()
    s = serial.Serial(port, 115200, timeout=0.02)
    time.sleep(0.3)
    s.reset_input_buffer()

    pending = [""]

    def wait(pat, secs):
        t0 = time.time()
        while True:
            lines = pending[0].split("\n")
            pending[0] = lines.pop()   # an unfinished line waits for the rest
            for i, l in enumerate(lines):
                if re.search(pat, l.strip()):
                    pending[0] = "\n".join(lines[i + 1:] + [pending[0]])
                    return l.strip()
            if time.time() - t0 > secs:
                return None
            pending[0] += s.read(4096).decode(errors="replace")

    s.write(f"app putb {name}\n".encode())
    if not wait(r"app putb", 3):
        sys.exit("napp: the node did not answer app putb (is it a node with fw 0.9.0 or later?)")
    for i in range(0, len(data), 100):   # one line in flight: the node's USB input holds 512 bytes
        s.write((data[i:i + 100].hex() + "\n").encode())
        if not wait(rf"^AK {min(i + 100, len(data))}$", 3):
            s.write(b".\n")
            sys.exit(f"napp: no AK for byte {i} of {len(data)}")
    s.write(b".\n")
    got = wait(rf"(OK|ER) app putb {name}", 30)
    print(got or "napp: no answer after the upload")
    if not got or not got.startswith("OK") or f" {len(data)} bytes" not in got:
        sys.exit(1)
    if do_open:
        s.write(f"app open {name}\n".encode())
        print(wait(rf"app open", 10) or "napp: no answer to app open")
    s.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build"); b.add_argument("dir"); b.add_argument("-o"); b.add_argument("--name")
    c = sub.add_parser("check"); c.add_argument("elf")
    p = sub.add_parser("put"); p.add_argument("elf"); p.add_argument("--port", required=True); p.add_argument("--name")
    p.add_argument("--open", action="store_true")
    a = ap.parse_args()
    if a.cmd == "build":
        src = Path(a.dir)
        name = (a.name or src.resolve().name).upper()[:15]
        out = Path(a.o) if a.o else src / "build" / f"{name}.elf"
        sys.exit(0 if build(src, out, name) else 1)
    if a.cmd == "check":
        pins = pins_of(Path(a.elf))
        if pins:
            print(f"napp: {a.elf} needs pins {' '.join(pins)}")
        sys.exit(0 if check(Path(a.elf)) else 1)
    elf = Path(a.elf)
    put(elf, a.port, (a.name or elf.stem).upper()[:15], a.open)


if __name__ == "__main__":
    main()
