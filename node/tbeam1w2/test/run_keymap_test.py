"""Build and run the BUTTONS page host test (test/keymap_test.c) with the UI
sources and ui_host.c's stubs, warnings as errors.

    python node/tbeam1w2/test/run_keymap_test.py

Uses the host gcc. The build goes to a temporary folder."""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
MAIN = HERE.parent / "main"
HOST = HERE.parent / "ui_host"
COMPONENTS = HERE.parents[2] / "components"
PMTILES = COMPONENTS / "pmtiles"


def compiler():
    for name in ("gcc", "x86_64-w64-mingw32-gcc", "cc"):
        p = shutil.which(name)
        if p:
            return p
    return None


def main():
    cc = compiler()
    if not cc:
        print("no host C compiler found")
        return 2
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("keymap_test.exe" if os.name == "nt" else "keymap_test")
        rid = HERE.parent / "components" / "rid"
        flags = ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wshadow", "-Werror", "-I" + str(MAIN), "-I" + str(rid / "include")]
        stubs = Path(tmp) / "ui_host.o"
        r = subprocess.run([cc, *flags, "-Dmain=ui_host_main", "-c", str(HOST / "ui_host.c"), "-o", str(stubs)],
                           capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        args = [cc, *flags, "-I" + str(COMPONENTS / "ls_textpack" / "include"),
                str(COMPONENTS / "apps" / "tui" / "ls_meters.c"),
                str(COMPONENTS / "apps" / "tui" / "experiments" / "lr433_dec.c"),
                str(MAIN / "node_ui_receive.c"), str(MAIN / "node_ui.c"), str(MAIN / "node_ui_draw.c"), str(MAIN / "node_ui_apps.c"),
                str(MAIN / "node_ui_watch.c"), str(MAIN / "node_classify.c"), str(MAIN / "watch_core.c"),
                str(MAIN / "node_map.c"), str(MAIN / "node_ui_map.c"), str(MAIN / "node_sound.c"),
                str(MAIN / "node_map_tiles.c"), str(MAIN / "node_map_mvt.c"),
                "-I" + str(PMTILES / "compat"), "-I" + str(PMTILES / "upstream"),
                str(PMTILES / "upstream" / "zeromesh_pmtiles.c"),
                str(MAIN / "node_ui_dr.c"), str(rid / "ls_rid.c"),
                str(MAIN / "node_cfg.c"), str(MAIN / "pins_core.c"), str(stubs), str(HERE / "keymap_test.c"), "-lm", "-pthread", "-o", str(exe)]
        r = subprocess.run(args, capture_output=True, text=True)
        if r.returncode:
            sys.stdout.write(r.stdout + r.stderr)
            return r.returncode
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stdout.write("".join(l for l in r.stdout.splitlines(True) if not l.startswith(("nv save", "ui_run", "emit"))))
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
