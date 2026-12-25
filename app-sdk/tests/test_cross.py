"""lap_cross on made-up places. No radio, no recording."""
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


class Cross(unittest.TestCase):
    def test_cross(self):
        self.run_c('test_cross.c', 'lap_cross.c')

    def run_c(self, test, *libs):
        env = lsdk.host_env()
        gcc = shutil.which('gcc', path=env.get('PATH')) or 'gcc'
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / ('test.exe' if os.name == 'nt' else 'test')
            subprocess.run([gcc, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-format-extra-args', '-I' + str(SDK / 'lib'),
                            str(SDK / 'tests' / test), *(str(SDK / 'lib' / lib) for lib in libs), '-lm', '-o', str(exe)], env=env, check=True)
            run = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=300)
        print(run.stdout)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
