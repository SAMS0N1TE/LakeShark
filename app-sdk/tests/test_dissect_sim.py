"""Exercise the DISSECT app on headless dual SIM radios only."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
BENCH = SDK.parent / "bench"
sys.path.insert(0, str(SDK))
import lsdk


class DissectSim(unittest.TestCase):
    def test_group_edit_send_and_check(self):
        build = Path(os.environ.get("LS_BENCH_BUILD", BENCH / "build-lsdk")).resolve()
        host = lsdk.host_env()
        cache_path = build / "CMakeCache.txt"
        cache = cache_path.read_text(encoding="utf-8") if cache_path.exists() else ""
        flags = re.search(r"^CMAKE_C_FLAGS:STRING=(.*)$", cache, re.M)
        original = flags[1] if flags else ""
        configure = ["cmake", "-S", str(BENCH), "-B", str(build)]
        if not cache:
            configure += ["-G", "Ninja", "-DLS_SANITIZE=OFF"]
        subprocess.run(configure + ["-DCMAKE_C_FLAGS=" + (original + " -DDISSECT_SIM_TEST").strip()],
                       env=host, check=True, stdout=subprocess.DEVNULL)
        try:
            subprocess.run(["cmake", "--build", str(build), "--target", "lssim", "-j", "3"],
                           env=host, check=True, stdout=subprocess.DEVNULL)
            exe = build / ("lssim.exe" if os.name == "nt" else "lssim")
            ook = "burst=ook,433.92,1200,0,AAAAD5B35AD7"
            fsk = "burst=fsk,433.92,2400,10000,AAAAD5B35AD7"
            env = dict(host, LAPSIM="dissect", LAPSIM_DUAL="1", LAPSIM_CONSENT="grant",
                       LAPSIM_SCRIPT=f"6:{ook};20:{fsk};38:{ook}")
            for name in ("LAPSIM_DLL", "LAPSIM_RADIO", "LAPSIM_BURST", "LSSIM_FRAMES"):
                env.pop(name, None)
            options = dict(timeout=60, capture_output=True, text=True, errors="replace",
                           creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0)
            with tempfile.TemporaryDirectory(dir=build) as tmp:
                result = subprocess.run([str(exe), "lap", "-A", "40", "-f", "120"],
                                        cwd=tmp, env=env, **options)
                stored = Path(tmp) / "sdcard/apps_data/dissect/files"
                sidecars = list((stored / "caps").glob("*.txt"))
                iq_files = list((stored / "caps").glob("*.iq"))
                exports = list(stored.glob("protocol-*.txt"))
                tables = [path.read_text(encoding="utf-8") for path in exports]
                env.pop("LAPSIM_SCRIPT")
                restored = subprocess.run([str(exe), "lap", "-A", "40", "-f", "70"],
                                          cwd=tmp, env=env, **options)
        finally:
            subprocess.run(configure + ["-DCMAKE_C_FLAGS=" + original], env=host,
                           check=True, stdout=subprocess.DEVNULL)

        log = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, log)
        groups = re.search(r"dissect group captures 2 protocols 2 ook (\d+) fsk (\d+)", log)
        self.assertIsNotNone(groups, log)
        self.assertNotEqual(groups[1], groups[2], log)
        rows = re.search(r"dissect rows 2 align (\d+) (\d+) diff 0", log)
        self.assertIsNotNone(rows, log)
        self.assertEqual(rows[1], rows[2], log)
        self.assertIn("dissect edit/send 0 dirty 1 radio 1", log)
        self.assertRegex(log, r"dissect check 1 state 4 verdict 1 errors 0 bits [1-9]\d* heard 1")
        self.assertIn("dissect check 2 state 4 verdict 4 errors 0 bits 0 heard 0", log)
        self.assertRegex(log, r"dissect blocked longer than SIM[^\n]* sends \(4080 bits\)")
        self.assertEqual(len(sidecars), 1, log)
        self.assertEqual(len(iq_files), 1, log)
        self.assertEqual(len(tables), 1, log)
        self.assertIn("Aligned at", tables[0])
        self.assertIn("edited data", tables[0])
        reopened = restored.stdout + restored.stderr
        self.assertEqual(restored.returncode, 0, reopened)
        self.assertIn("dissect restored saved OOK rows 1 field edited data", reopened)


if __name__ == "__main__":
    unittest.main()
