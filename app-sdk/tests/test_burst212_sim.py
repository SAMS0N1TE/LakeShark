"""Check tagged captures of raw-bit and I/Q transmissions in headless lssim."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lsdk


class DualBurst(unittest.TestCase):
    def test_capture_edit_replay(self):
        build = Path(os.environ.get('LS_BENCH_BUILD', SDK.parent / 'bench/build')).resolve()
        fixture = (SDK.parent / 'bench/fixtures/burst212_sim').as_posix()
        env = lsdk.host_env()
        cache = (build / 'CMakeCache.txt').read_text(encoding='utf-8')
        match = re.search(r'^LAPSIM_EXTRA_APPS:STRING=(.*)$', cache, re.M)
        apps = match[1].split(';') if match and match[1] else []
        if fixture not in apps:
            apps.append(fixture)
            subprocess.run(['cmake', '-S', str(SDK.parent / 'bench'), '-B', str(build),
                            '-DLAPSIM_EXTRA_APPS=' + ';'.join(apps)], env=env,
                           check=True, stdout=subprocess.DEVNULL)
        subprocess.run(['cmake', '--build', str(build), '--target', 'lssim', '-j', '3'],
                       env=env, check=True, stdout=subprocess.DEVNULL)
        env = dict(env, LAPSIM='burst212_sim', LAPSIM_DUAL='1', LAPSIM_CONSENT='grant',
                   LAPSIM_SCRIPT='4:burst=fsk,915,1000,5000,DEAD;8:key=t')
        for name in ('LAPSIM_DLL', 'LAPSIM_RADIO', 'LAPSIM_BURST', 'LSSIM_FRAMES'):
            env.pop(name, None)
        exe = build / ('lssim.exe' if os.name == 'nt' else 'lssim')
        with tempfile.TemporaryDirectory(dir=build) as tmp:
            result = subprocess.run([str(exe), 'lap', '-A', '40', '-f', '35'], cwd=tmp, env=env,
                                    timeout=60, capture_output=True, text=True, errors='replace',
                                    creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0)
        text = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, text)
        got = re.findall(r'burst212 stage (\d) decoded ([0-9a-f]{4}) tx (\d+)', text)
        self.assertEqual([(s, bits) for s, bits, _ in got],
                         [('0', 'a5c3'), ('1', 'a5ff'), ('2', 'a5ff')], text)
        self.assertEqual(len({tx for _, _, tx in got}), 3, text)


if __name__ == '__main__':
    unittest.main()
