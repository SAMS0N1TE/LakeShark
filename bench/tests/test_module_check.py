"""bench/tools/module_check.py: the include paths and the moved build folder,
on a made-up tree and with the PC's own compiler."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import module_check as mc


class ModuleCheck(unittest.TestCase):
    def tree(self, files):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        for name, text in files.items():
            p = Path(tmp.name) / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(text.encode())
        return mc.slash(Path(tmp.name).resolve())

    def look(self, t, sources, dirs):
        heads = [mc.slash(p.relative_to(t)) for p in Path(t).rglob('*.h')]
        return mc.find_includes(t, sources, [t + '/' + d for d in dirs], heads)

    def test_a_path_only_the_pc_knows_is_found_and_fixed(self):
        t = self.tree({'components/apps/tui/a.c': '#include "ls_x.h"\r\n#include "core.h"\r\n/*\n#include "gone.h"\n*/\n',
                       'components/apps/tui/deep/ls_x.h': '#include "ls_y.h"\n', 'components/apps/lib/ls_y.h': '',
                       'components/lakeshark/core/core.h': ''})
        dirs = ['components/lakeshark']
        n, bad = self.look(t, ['components/apps/tui/a.c'], dirs)
        self.assertEqual(bad, [('components/apps/tui/a.c', 'ls_x.h', 'deep/ls_x.h'), ('components/apps/tui/a.c', 'core.h', 'core/core.h')])
        mc.fix_includes(t, bad)
        n, bad = self.look(t, ['components/apps/tui/a.c'], dirs)
        self.assertEqual((n, bad), (2, [('components/apps/tui/deep/ls_x.h', 'ls_y.h', '../../lib/ls_y.h')]))
        self.assertIn(b'"deep/ls_x.h"\r\n', Path(t, 'components/apps/tui/a.c').read_bytes())

    def test_a_borrowed_build_folder_keeps_its_own_paths(self):
        self.assertEqual(mc.moved('-IC:/a/one/main -IC:/a/one/build_x/config -IC:/a/one', 'C:/a/one', 'C:/b/two'),
                         '-IC:/b/two/main -IC:/a/one/build_x/config -IC:/b/two')

    def test_good_generated_and_ambiguous_names(self):
        t = self.tree({'components/apps/a.c': '#include "b.h"\n#include "sdkconfig.h"\n#include "two.h"\n', 'components/apps/b.h': '',
                       'components/apps/x/two.h': '', 'components/apps/y/two.h': ''})
        _, bad = self.look(t, ['components/apps/a.c'], [])
        self.assertEqual(bad, [('components/apps/a.c', 'two.h', None)])    # which one is meant is not ours to guess

    def test_the_build_folder_of_another_worktree(self):
        self.assertEqual(mc.moved('-ID:\\a\\old/components', 'D:/a/old', 'E:/new'), '-IE:/new/components')
        self.assertEqual(mc.moved('-ID:/a/older/x', 'D:/a/old', 'E:/new'), '-ID:/a/older/x')
        self.assertEqual(mc.include_dirs(['-Ia', '-I', 'b', '-isystem', 'c', '-DX', '-iquoted']), ['a', 'b', 'c', 'd'])

    def test_a_file_that_does_not_compile(self):
        t = self.tree({'good.c': 'int x;\n', 'bad.c': 'int x = y;\n'})
        out = mc.compile_all([(n, ['gcc', '-fsyntax-only', n], t) for n in ('good.c', 'bad.c')], 2)
        self.assertEqual([label for label, _ in out], ['bad.c'])
        self.assertIn('error', out[0][1][0])


if __name__ == '__main__':
    unittest.main()
