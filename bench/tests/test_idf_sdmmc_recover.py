"""A card transfer that never ends: the IDF's own SDMMC transaction code against a made-up controller and card.

    python test_idf_sdmmc_recover.py [--idf C:/esp/v5.5.4/esp-idf]

The IDF's files are taken as they are; where our patches are not in them yet they are applied to a copy.
Then the same steps run without the patches and have to show the fault, or the test proves nothing.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
PATCHES = [HERE.parent / "patches" / f"esp-idf-v5.5.4-sdmmc-timeout-{n}.patch" for n in ("recover", "short")]
SRC = "components/esp_driver_sdmmc/src/"
FILES = ("sdmmc_transaction.c", "sdmmc_host.c", "sdmmc_internal.h")
STUBS = ("esp_err.h esp_log.h esp_check.h esp_pm.h esp_cache.h freertos/FreeRTOS.h freertos/queue.h freertos/semphr.h freertos/task.h "
         "soc/sdmmc_periph.h soc/soc_caps.h driver/sdmmc_types.h driver/sdmmc_defs.h driver/sdmmc_host.h "
         "esp_private/esp_cache_private.h hal/sdmmc_ll.h").split()


def function(text, name):
    """One function of sdmmc_host.c, whole."""
    m = re.search(r"^[\w ]+\b%s\([^;{]*\)\n\{.*?^\}\n" % name, text, re.S | re.M)
    return m.group(0) if m else ""


def tree(idf, root, patched):
    """The three files, with or without the patch, whatever the IDF has."""
    (root / SRC).mkdir(parents=True)
    for f in FILES:
        text = (idf / SRC / f).read_bytes().replace(b"\r\n", b"\n")
        (root / SRC / f).write_bytes(text)
    text = (root / SRC / FILES[0]).read_text()
    has = ["sdmmc_host_recover" in text, "after_error_ms" in text]
    for p, there in (list(zip(PATCHES, has)) if patched else list(zip(PATCHES, has))[::-1]):
        if there != patched:
            subprocess.run(["git", "apply"] + ([] if patched else ["-R"]) + [str(p)], cwd=root, check=True,
                           env={**os.environ, "GIT_CEILING_DIRECTORIES": str(root.parent), "GIT_DIR": str(root / "none")})


def build(root, patched):
    for s in STUBS:
        p = root / "stub" / s
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text('#include "sdmmc_model.h"\n')
    host = (root / SRC / "sdmmc_host.c").read_text()
    names = ("s_module_reset", "s_is_module_reset_done", "sdmmc_host_reset", "sdmmc_host_recover", "sdmmc_host_start_command", "sdmmc_host_wait_for_event")
    parts = [function(host, n) for n in names]
    if not all(parts[i] for i in (0, 1, 2, 4, 5)) or bool(parts[3]) != patched:
        raise SystemExit("FAIL sdmmc_host.c no longer has the functions this test takes from it")
    (root / "host_part.h").write_text("\n".join(parts))
    exe = root / "test.exe"
    subprocess.run([shutil.which("gcc") or "gcc", "-std=gnu11", "-Wall", "-Wno-unused", "-Wno-format", "-I", str(root / "stub"), "-I", str(root),
                    "-I", str(root / SRC), "-I", str(HERE), "-DPATCHED=%d" % patched, str(HERE / "test_idf_sdmmc_recover.c"), "-o", str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--idf", default="C:/esp/v5.5.4/esp-idf")
    idf = Path(ap.parse_args().idf)
    if not (idf / SRC / FILES[0]).exists():
        print(f"SKIP: no ESP-IDF sources at {idf}")
        return 77
    with tempfile.TemporaryDirectory(prefix="ls-sdmmc-") as d:
        for patched in (True, False):
            root = Path(d) / ("new" if patched else "old")
            tree(idf, root, patched)
            r = build(root, patched)
            print(r.stdout, end="")
            if r.returncode:
                print(r.stderr)
                return 1
    print("PASS a transfer that never ends costs that transfer, nothing else")
    return 0


if __name__ == "__main__":
    sys.exit(main())
