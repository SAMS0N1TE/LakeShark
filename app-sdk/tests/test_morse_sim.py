"""MORSE must open its options even when there is no receiver."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk

BUILD = Path(os.environ.get('LS_BENCH_BUILD', SDK.parent / 'bench/build')).resolve()
EXE = BUILD / ('lssim.exe' if os.name == 'nt' else 'lssim')


@unittest.skipUnless(EXE.exists(), 'no simulator built')
class MorseSim(unittest.TestCase):
    def render(self, *args):
        env = {k: v for k, v in lsdk.host_env().items() if not k.startswith(('LAPSIM', 'LSSIM_'))}
        env.update(LAPSIM='morse', LAPSIM_HW='sd', LAPSIM_RADIO='none', LAPSIM_SCRIPT='4:key=o', LSSIM_LAYOUT='1')
        with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
            result = subprocess.run([str(EXE), 'lap', '-A', '40', '-f', '22', '--no-tabs', '-d', *args],
                                    cwd=tmp, env=env, timeout=90, capture_output=True, text=True, errors='replace')
        self.assertEqual(result.returncode, 0, result.stderr[-1000:])
        self.assertNotIn('simulator contract:', result.stderr)
        return result.stdout

    def test_presets_and_direct_entry(self):
        # Rejecting an oversized cycle used to leave the entire options tray closed.
        for args in ((), ('-l',), ('--corep4x',)):
            with self.subTest(args=args):
                text = self.render(*args)
                self.assertIn('PLACE', text)
                self.assertIn('FREQUENCY', text)
                self.assertIn('MORSE OPTIONS', text)
                if '--corep4x' not in args:
                    self.assertIn('BACK', text)
                closed = self.render(*args, '-x', '~6,@esc,~4')
                self.assertNotIn('MORSE OPTIONS', closed)
                self.assertIn('BAND', closed)

    def test_place_pages_and_selection(self):
        last = self.render('-x', '~6,@enter,~3' + ',@down' * 7 + ',~3')
        self.assertIn('MORSE > PLACE', last)
        first = self.render('-x', '~6,@enter,~3')
        self.assertIn('MORSE > PLACE', first)
        self.assertIn('1/2', first)
        self.assertIn('2/2', last)
        for screen, indices in ((first, range(7)), (last, [7])):
            frame = screen.rsplit('layout-frame ', 1)[1]
            self.assertEqual([int(s.split()[1]) for s in frame.splitlines() if s.startswith('layout-hit ')],
                             list(indices))
        self.assertRegex(last, r'\| +BACK +\|\| +433\.9 +\|')
        chosen = self.render('-x', '~6,@enter,~3,@down,@enter,~3')
        self.assertIn('14.0600 MHz', chosen)


if __name__ == '__main__':
    unittest.main()
