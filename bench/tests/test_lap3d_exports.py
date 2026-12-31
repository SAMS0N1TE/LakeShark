"""Check every non-inline lap3d declaration reaches the grouped ELF ABI."""
from pathlib import Path
import json
import re
import sys
import unittest
ROOT = Path(__file__).resolve().parents[2]
class Lap3dExports(unittest.TestCase):
    def test_all_public_functions(self):
        header = (ROOT/'app-sdk/include/lap3d.h').read_text()
        clean = re.sub(r'/\*.*?\*/', '', header, flags=re.S)
        functions = set(re.findall(r'\b(l3_\w+)\s*\([^;{}]*\)\s*;', clean))
        functions -= {'l3_add', 'l3_sub', 'l3_scale', 'l3_dot', 'l3_cross'}
        exports = [line.strip() for line in (ROOT/'app-sdk/exports.txt').read_text().splitlines()
                   if line.strip() and not line.lstrip().startswith('#')]
        table = re.findall(r'EXPORT\("([^"]+)",\s*(\w+)\)', (ROOT/'components/apps/tui/ls_lap_exports.inc').read_text())
        self.assertEqual(len(exports), len(set(exports)))
        self.assertEqual(exports, [name for name, _ in table])
        self.assertEqual(functions, {name for name in exports if name.startswith('l3_')})
        self.assertTrue(all(dict(table)[name] == name for name in functions))
    def test_module_has_every_export(self):
        """The T-Display keeps lap3d as a firmware module: an app's l3_ import is looked up in
        its syms (ls_lap_resolve), so a name missing there is a missing symbol on the board."""
        spec = json.loads((ROOT/'components/apps/modules/modules.json').read_text())
        mod = next(m for m in spec['modules'] if m['id'] == 'lap3d')
        exports = [line.strip() for line in (ROOT/'app-sdk/exports.txt').read_text().splitlines()
                   if line.strip() and not line.lstrip().startswith('#')]
        self.assertEqual(sorted(mod['syms']), sorted(n for n in exports if n.startswith('l3_')))
        sources = sorted(p.relative_to(ROOT).as_posix() for p in (ROOT/'components/apps/tui/lap3d').glob('*.c'))
        self.assertEqual(sorted(mod['srcs']), sources)
    def test_lapkit_names(self):
        """lapkit brings the lap_ calls its sources define: the firmware's own table leaves out
        exactly those, and what is left still holds every other name an app may import."""
        sys.path.insert(0, str(ROOT/'components/apps/modules'))
        import build_modules
        spec = json.loads((ROOT/'components/apps/modules/modules.json').read_text())
        mod = next(m for m in spec['modules'] if m['id'] == 'lapkit')
        table = (ROOT/'components/apps/tui/ls_lap_exports.inc').read_text()
        names = re.findall(r'EXPORT\("([^"]+)",\s*(\w+)\)', table)
        self.assertEqual(len(mod['syms']), len(set(mod['syms'])))
        brought = {n for n, _ in names if n in mod['syms']}
        self.assertTrue(all(n.startswith('lap_') and dict(names)[n] == n for n in brought))
        text = '\n'.join((ROOT/f).read_text(encoding='utf-8') for f in mod['srcs'])
        for n in mod['syms']:
            self.assertRegex(text, r'(?m)^[a-z][\w \*]*\b%s\(' % n)
        left = re.findall(r'EXPORT\("([^"]+)",\s*\w+\)', build_modules.app_exports(table, set(mod['syms'])))
        self.assertEqual(left, [n for n, _ in names if n not in brought])
        self.assertGreater(len(brought), 100)
    def test_api_version(self):
        minor = re.search(r'LAP_API_MINOR\s+(\d+)\b', (ROOT/'app-sdk/include/lakeshark_app.h').read_text())
        self.assertIsNotNone(minor)
        self.assertGreaterEqual(int(minor[1]), 2)
        self.assertIn('API 1.2', (ROOT/'app-sdk/README.md').read_text())
if __name__ == '__main__':
    unittest.main()
