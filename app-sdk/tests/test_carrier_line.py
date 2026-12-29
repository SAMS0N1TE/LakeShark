"""A galaxy made from a GPS fix is sent under a general name."""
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
CORE = 'admin arcade combat combat_fit config cruise encounters flight game jump lore poi save ships shipyard systems trade traffic universe ui_net'.split()


class Line(unittest.TestCase):
    def test_line(self):
        env = lsdk.host_env()
        gcc = shutil.which('gcc', path=env.get('PATH')) or 'gcc'
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / ('test.exe' if os.name == 'nt' else 'test')
            subprocess.run([gcc, '-std=gnu11', '-O1', '-I' + str(SDK / 'include'), '-I' + str(SDK / 'lib'), str(SDK / 'tests/test_carrier_line.c'),
                            *[str(SDK / 'apps/carrier' / (n + '.c')) for n in CORE],
                            '-I' + str(TUI), str(TUI / 'lap3d/l3_math.c'), '-lm', '-o', str(exe)], env=env, check=True)
            run = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=300)
        print(run.stdout)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
