"""The Wi-Fi chip's message tables, cut down for the image (cmake/ls_pb_strip_names.py), still pack and read the same bytes."""
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
COMMON = ROOT / 'managed_components/espressif__esp_hosted/common'


class HostedRpcTable(unittest.TestCase):
    def test_kept_messages_are_the_same_and_the_others_are_skipped(self):
        cc = shutil.which('gcc') or 'C:/mingw64/bin/gcc.exe'
        env = {**os.environ, 'PATH': str(pathlib.Path(cc).parent) + os.pathsep + os.environ['PATH']}
        lists = re.findall(r'list\(APPEND ls_pb_unused "([^"]+)"\)', (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8').replace('\\\\', '\\'))
        self.assertGreaterEqual(len(lists), 5)

        def run(*cmd):
            r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env=env)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            return r.stdout
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            src = COMMON / 'proto/esp_hosted_rpc.pb-c.c'
            run(sys.executable, ROOT / 'cmake/ls_pb_strip_names.py', src, d / 'cut.c', 'rpc_id__enum_values_by_number', '|'.join(lists))
            inc = ['-I', COMMON / 'proto', '-I', COMMON / 'protobuf-c', '-I', COMMON / 'protobuf-c/protobuf-c', '-I', COMMON / 'proto', '-w', '-O0', '-c']
            for f, o in ((src, 'full.o'), (d / 'cut.c', 'cut.o'), (COMMON / 'protobuf-c/protobuf-c/protobuf-c.c', 'lib.o'),
                         (ROOT / 'bench/tests/hosted_rpc_table.c', 't.o')):
                run(cc, *inc, '-o', d / o, f)
            nm = [l.split() for l in run(cc.replace('gcc', 'nm', 1) if shutil.which('nm') is None else 'nm', '-g', '--defined-only', d / 'full.o').splitlines()]
            (d / 'names').write_text(''.join('%s full_%s\n' % (x[-1], x[-1]) for x in nm if len(x) == 3 and x[1] in 'TDRB' and x[-1][0] != '.'))
            run(shutil.which('objcopy') or 'C:/mingw64/bin/objcopy.exe', '--redefine-syms=%s' % (d / 'names'), d / 'full.o')
            run(cc, '-o', d / 't.exe', d / 't.o', d / 'full.o', d / 'cut.o', d / 'lib.o')
            out = run(d / 't.exe')
            print(out.strip())
            same, gone = map(int, re.findall(r'\d+', out))
            self.assertGreater(gone, 50)
            self.assertGreater(same, 120)


if __name__ == '__main__':
    unittest.main()
