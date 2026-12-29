"""Check the offline denial and the full option text on camera glass."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


BUILD = Path(os.environ.get('LS_BENCH_BUILD', Path(__file__).resolve().parents[2] / 'bench/build'))
SIM = BUILD.resolve() / ('lssim.exe' if os.name == 'nt' else 'lssim')


@unittest.skipUnless(SIM.exists(), 'no simulator built')
class NoticeBoard(unittest.TestCase):
    def test_camera(self):
        env = {k: v for k, v in os.environ.items() if not k.startswith(('LSSIM', 'LAPSIM'))}
        env.update(LAPSIM='notices', LAPSIM_HW='sd', LAPSIM_UDP='local', LSSIM_LAYOUT='1',
                   LAPSIM_SCRIPT='0:udpdrop=1;1:netdown=1;8:key=o')
        for flags in ([], ['-l'], ['--ccw']):
            with self.subTest(flags=flags), tempfile.TemporaryDirectory() as folder:
                run = subprocess.run([str(SIM), 'lap', '--tft', *flags, '--no-tabs',
                                      '-f', '110', '-A', '40', '-d', '-o', 'screen.bmp'],
                                     env=env, cwd=folder, capture_output=True, check=True,
                                     text=True, errors='replace', timeout=30)
                self.assertIn('Phones were not let in', run.stdout)
                self.assertIn('NOTICE BOARD OPTIONS', run.stdout)
                self.assertIn('SAVE NOTES', run.stdout)
                self.assertIn('Save all notes to the card', run.stdout)


if __name__ == '__main__':
    unittest.main()
