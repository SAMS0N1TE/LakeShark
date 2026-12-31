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

    PLACE = '~6,@down,@down,@enter,~3'

    def test_presets_and_direct_entry(self):
        # Rejecting an oversized cycle used to leave the entire options tray closed.
        for args in ((), ('-l',), ('--corep4x',)):
            with self.subTest(args=args):
                text = self.render(*args)
                self.assertIn('PLACE', text)
                self.assertIn('FREQUENCY', text)
                self.assertIn('MORSE OPTIONS', text)
                self.assertNotIn('BACK', text)              # nothing is above the first sheet
                under = self.render(*args, '-x', self.PLACE)
                self.assertIn('MORSE > PLACE', under)
                self.assertRegex(under, r'\| +BACK +\|')
                closed = self.render(*args, '-x', '~6,@esc,~4')
                self.assertNotIn('MORSE OPTIONS', closed)
                self.assertIn('BAND', closed)

    def test_every_place_is_there_and_can_be_chosen(self):
        first = self.render('-x', self.PLACE)
        self.assertIn('MORSE > PLACE', first)
        frame = first.rsplit('layout-frame ', 1)[1]
        self.assertEqual([int(s.split()[1]) for s in frame.splitlines() if s.startswith('layout-hit ')], list(range(8)))
        for name in ('40 M', '20 M', '15 M', '10 M', '6 M', '2 M', '70 CM', r'433\.9'):
            self.assertRegex(first, r'\| +' + name + r' +\|')
        for down, where in ((0, '7.0300 MHz'), (1, '14.0600 MHz'), (7, '433.9000 MHz')):
            self.assertIn(where, self.render('-x', self.PLACE + ',@down' * down + ',@enter,~3'))


if __name__ == '__main__':
    unittest.main()
