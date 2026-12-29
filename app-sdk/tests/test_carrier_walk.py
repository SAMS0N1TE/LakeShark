"""CARRIER on foot: every room can be walked through, for every size of hull."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk

TUI = SDK.parent / 'components/apps/tui'


class Walk(unittest.TestCase):
    def test_walk(self):
        env = lsdk.host_env()
        gcc = shutil.which('gcc', path=env.get('PATH')) or 'gcc'
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / ('test.exe' if os.name == 'nt' else 'test')
            subprocess.run([gcc, '-std=gnu11', '-O1', '-Wall', '-I' + str(SDK / 'include'), '-I' + str(TUI),
                            str(SDK / 'tests/test_carrier_walk.c'), str(SDK / 'apps/carrier/walk.c'),
                            str(TUI / 'lap3d/l3_math.c'), '-lm', '-o', str(exe)], env=env, check=True)
            run = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=60)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
