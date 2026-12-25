"""lib/lap_crypt: published vectors, random round trips, and Python's own hashes."""
import base64
import hashlib
import hmac
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest
SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk


class Crypt(unittest.TestCase):
    def test_vectors_and_python(self):
        env = lsdk.host_env()
        gcc = shutil.which("gcc", path=env.get("PATH"))
        if not gcc:
            self.skipTest("no host compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe, data = Path(tmp) / "t.exe", Path(tmp) / "data"
            made = subprocess.run([gcc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(SDK / "lib"),
                                   str(SDK / "tests/test_lap_crypt.c"), str(SDK / "lib/lap_crypt.c"), "-o", str(exe)],
                                  env=env, capture_output=True, text=True)
            self.assertEqual(made.returncode, 0, made.stderr)
            ran = subprocess.run([str(exe)], env=env, capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout)
            print(ran.stdout.strip())
            rnd = random.Random(4)
            say = lambda *a: subprocess.run([str(exe), *a], env=env, capture_output=True, text=True).stdout.strip()
            for n in (0, 1, 55, 56, 63, 64, 65, 119, 120, 128, 1000, 65000):
                blob = rnd.randbytes(n)
                data.write_bytes(blob)
                key = "k" * (n % 90 + 1)
                self.assertEqual(say("sha", str(data)), hashlib.sha256(blob).hexdigest())
                self.assertEqual(say("hmac", str(data), key), hmac.new(key.encode(), blob, "sha256").hexdigest())
                want = base64.b64encode(blob).decode()
                self.assertEqual(say("b64", str(data)).split(" ")[-1], want or "0")


if __name__ == "__main__":
    unittest.main()
