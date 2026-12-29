"""Check socket ownership on network changes without opening a socket."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest


class LanScan(unittest.TestCase):
    def test_network_change(self):
        sdk = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "lan.exe"
            subprocess.run([os.environ.get("CC", "gcc"), "-std=gnu11", "-O2",
                            "-Iinclude", "-Ilib", "tests/test_lan_scan.c", "-o", exe],
                           cwd=sdk, check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
