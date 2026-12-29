"""SUPREME T. for somebody new: the big key alone has to fly the whole round, and a clumsy
player with a finger has to land and earn money. The whole app runs, on a made-up board."""
import csv
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk

ROOT = SDK.parent
TUI = ROOT / 'components/apps/tui'


class Newcomer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.env = lsdk.host_env()
        gcc = shutil.which('gcc', path=cls.env.get('PATH')) or 'gcc'
        cls.tmp = tempfile.TemporaryDirectory()
        flags = ['-std=gnu11', '-O1', '-w', '-D_GNU_SOURCE', '-DCG_GOAL_LIGHTS',
                 *['-I' + str(p) for p in (SDK / 'include', SDK / 'lib', ROOT / 'bench/shims', TUI, ROOT / 'components/ls_textpack/include')]]
        files = [SDK / 'tests/carrier_newcomer.c', *(SDK / 'apps/carrier').glob('*.c'), *(TUI / 'lap3d').glob('*.c')]
        files.extend(SDK / 'lib' / ('lap_' + n + '.c') for n in ('glide', 'pack', 'meet', 'crypt', 'meet_udp'))
        objects = [str(Path(cls.tmp.name) / (f.stem + '.o')) for f in files]
        def compile_source(job):
            source, obj = job
            fault_flag = ['-Dcalloc=carrier_test_calloc'] if source.name == 'game.c' else []
            return subprocess.run([gcc, *flags, *fault_flag, '-c', str(source), '-o', obj], env=cls.env,
                                  capture_output=True, text=True)

        with ThreadPoolExecutor(2) as pool:
            for done in pool.map(compile_source, zip(files, objects)):
                if done.returncode:
                    raise AssertionError(done.stderr[-3000:])
        cls.exe = str(Path(cls.tmp.name) / ('newcomer.exe' if os.name == 'nt' else 'newcomer'))
        subprocess.run([gcc, *objects, '-lm', '-o', cls.exe], env=cls.env, check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def play(self, seeds, seconds, *how):
        run = subprocess.run([self.exe, str(seeds), str(seconds), *how], env=self.env, capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stdout[-2000:] + run.stderr[-2000:])
        return list(csv.DictReader(run.stdout.split('\n\n')[0].splitlines()))

    def test_low_memory_can_exit(self):
        run = subprocess.run([self.exe, 'low-memory'], env=self.env, capture_output=True, text=True, timeout=10)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn('PASS low memory', run.stdout)

    def test_one_key_flies_the_round(self):
        for row in self.play(2, 300, 'one'):
            self.assertGreaterEqual(int(row['landings']), 3, row)
            self.assertEqual(int(row['deaths']), 0, row)
            self.assertGreaterEqual(float(row['first_sale_s']), 0, row)

    def test_choosing_and_steering_pay(self):
        lazy, able = (self.play(1, 900, how)[0] for how in ('one', 'able'))
        self.assertGreater(int(able['credits_at_end']) - 10000, 1.3 * (int(lazy['credits_at_end']) - 10000), (lazy, able))

    def test_a_clumsy_finger_lands_and_earns(self):
        rows = self.play(4, 300)
        self.assertGreaterEqual(sum(float(r['first_landing_s']) >= 0 for r in rows), 3, rows)
        self.assertGreaterEqual(sum(float(r['first_sale_s']) >= 0 for r in rows), 3, rows)


if __name__ == '__main__':
    unittest.main()
