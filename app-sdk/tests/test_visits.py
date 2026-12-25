"""lap_visits: visits, what changed since the last one, and the saved lines."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk


class Visits(unittest.TestCase):
    def test_visits(self):
        env = lsdk.host_env()
        gcc = shutil.which('gcc', path=env.get('PATH')) or 'gcc'
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / ('test.exe' if os.name == 'nt' else 'test')
            subprocess.run([gcc, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(SDK / 'lib'), str(SDK / 'tests' / 'test_visits.c'),
                            str(SDK / 'lib' / 'lap_visits.c'), '-lm', '-o', str(exe)], env=env, check=True)
            run = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
