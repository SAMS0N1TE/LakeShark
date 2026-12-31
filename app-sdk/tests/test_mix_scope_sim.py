"""MIX SCOPE (API 2.15, lap_mixrf_*) in lssim, on the simulated keyboard.

    python app-sdk/tests/test_mix_scope_sim.py path/to/lssim
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

EXE = Path(sys.argv.pop(1) if len(sys.argv) > 1 else 'bench/build/lssim.exe').resolve()


def run(script='', *args, frames=120, state=''):
    env = dict(os.environ, LAPSIM='mix_scope', LAPSIM_CONSENT='grant', LAPSIM_SCRIPT=script, LSSIM_MIXRF=state)
    for name in ('LAPSIM_DLL', 'LAPSIM_RADIO', 'LAPSIM_HW', 'LSSIM_FRAMES'):
        env.pop(name, None)
    with tempfile.TemporaryDirectory() as tmp:
        r = subprocess.run([str(EXE), 'lap', '-A', '40', '-f', str(frames), '-d', *args], cwd=tmp, env=env,
                           capture_output=True, text=True, errors='replace', timeout=120)
    assert r.returncode == 0 and 'simulator contract:' not in r.stdout + r.stderr, r.stdout + r.stderr
    return r.stdout


class MixScope(unittest.TestCase):
    @staticmethod
    def live_panels(text):
        return re.findall(r'\+- (SUB-GHZ|2\.4 GHZ|NFC) -+ LIVE  -\+', text)

    def test_three_radios_at_once_in_both_shapes(self):
        for shape in ((), ('-l',)):
            text = run('', *shape)
            self.assertEqual(self.live_panels(text), ['SUB-GHZ', '2.4 GHZ', 'NFC'], text)
            self.assertRegex(text, r'loudest 433\.9 MHz +\-51 dBm')
            self.assertRegex(text, r'busiest 2431 MHz +87%')
            self.assertRegex(text, r'NO CARD +0 answers')
        self.assertEqual(text, run('', '-l'))           # the same clock, the same air

    def test_one_radio_full_screen_and_its_other_job(self):
        pulses = run('40:key=1;60:key=j', frames=260)
        self.assertRegex(pulses, r'50 pulses, \d s ago')
        self.assertIn('##', pulses)
        packets = run('10:key=2;12:key=j')
        self.assertIn('01 5A 00', packets)
        self.assertNotIn('NFC', packets)
        band = run('10:key=1;12:key=n;14:key=n')
        self.assertRegex(band, r'86[6-9]\.\d{3} MHz')
        self.assertEqual(self.live_panels(run('10:key=1;30:key=b')), ['SUB-GHZ', '2.4 GHZ', 'NFC'])

    def test_card_and_reader(self):
        self.assertIn('CARD  ATQA', run('10:mixrf=card'))
        self.assertIn('ANOTHER READER', run('10:mixrf=reader'))

    def test_says_why_a_radio_is_not_there(self):
        gone = run('30:mixrf=none')
        self.assertEqual(gone.count('NO KEYBOARD FOUND'), 1, gone)
        self.assertIn('NO FINDS KEPT YET', gone)
        self.assertEqual(self.live_panels(gone), [])
        self.assertEqual(self.live_panels(run('30:mixrf=none;60:mixrf=', frames=200)),
                         ['SUB-GHZ', '2.4 GHZ', 'NFC'])
        held = run(state='busy')
        self.assertIn('REC HAS IT', held)
        self.assertEqual(self.live_panels(held), ['2.4 GHZ', 'NFC'], held)
        self.assertIn('LOOKING FOR THE KEYBOARD', run(state='wait'))
        off = run('10:key=3;12:key=r')
        self.assertRegex(off, r'SWITCHED OFF')


if __name__ == '__main__':
    unittest.main()
