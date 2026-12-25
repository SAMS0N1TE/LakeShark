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

    def test_a_component_required_since_that_build(self):
        t = self.tree({'components/kit/CMakeLists.txt': 'idf_component_register(\n  SRCS a.c\n  REQUIRES\n    log\n    # not_this\n'
                                                        '    noise\n  PRIV_REQUIRES deep ${MORE} gone\n  INCLUDE_DIRS .)\n',
                       'main/CMakeLists.txt': 'idf_component_register(SRCS m.c REQUIRES log)\n'})
        info = {'log': dict(dir='C:/idf/log', include_dirs=['include'], reqs=['soc']),
                'soc': dict(dir='C:/idf/soc', include_dirs=['include'], reqs=[]),
                'deep': dict(dir='C:/idf/deep', include_dirs=['include', 'C:/x/gen'], reqs=['soc', 'far']),
                'far': dict(dir='C:/idf/far', include_dirs=['.'], reqs=['deep']),
                'noise': dict(dir='C:/idf/noise', include_dirs=[], reqs=[])}
        listing = {'build_component_info': {**info, 'kit': dict(reqs=['log'], priv_reqs=[]), 'main': dict(reqs=['log'], priv_reqs=[])}}
        self.assertEqual({k: sorted(v) for k, v in mc.new_requires(t, listing).items()},
                         {'components/kit/': ['C:/idf/deep/include', 'C:/idf/far', 'C:/x/gen']})
        self.assertEqual(mc.new_requires(t, {}), {})

    def test_what_only_a_module_has(self):
        files = {'lib/kit.c': 'KEEP void kit_draw(int a, int b)\n{\n if (a) { b++; }\n}\nconst int kit_table[] = { 1, 2 };\n'
                              'static int look(void) { return 1; }\nPART st(int x) { return x; }\nint kit_level = 3;\n'
                              'void kit_twice(void) { }\n',
                 'lib/uses.c': '#include "kit.h"\nextern const int kit_table[];\nvoid uses(void) { kit_draw(1, kit_table[0]); look(); st(2); }\n',
                 'lib/says.c': '/* kit_draw */ void says(void) { puts("kit_level"); kit_twice(); }\n',
                 'lib/twice.c': 'void kit_twice(void) { }\n',
                 'lib/nobody.c': 'void nobody(void) { kit_level++; }\n',
                 'main/main.c': 'int app_main(void) { uses(); says(); }\n'}
        statics = mc.static_macros(['#define PART static __attribute__((noinline))\n#define KEEP __attribute__((used))\n'])
        self.assertEqual(statics, {'PART'})
        self.assertEqual(mc.only_in_modules(files, {'kit': ['lib/kit.c']}, statics, ('lib/',)), {'lib/uses.c': {'kit_draw', 'kit_table'}})
        self.assertEqual(mc.only_in_modules(files, {}, statics, ('lib/',)), {})
        # nobody.c would be named if anything asked for it; and by text says.c does not ask for look or st
        files['main/main.c'] = 'int app_main(void) { uses(); nobody(); }\n'
        self.assertEqual(mc.only_in_modules(files, {'kit': ['lib/kit.c']}, statics, ('lib/',))['lib/nobody.c'], {'kit_level'})

    def test_a_module_that_leans_on_another(self):
        files = {'lib/kit.c': 'int kit_draw(void) { return 1; }\n', 'lib/map.c': 'int map(void) { return kit_draw() + own(); }\n',
                 'lib/own.c': 'int own(void) { return 0; }\n'}
        self.assertEqual(mc.only_in_modules(files, {'kit': ['lib/kit.c'], 'map': ['lib/map.c', 'lib/own.c']}, (), ('lib/',)),
                         {'lib/map.c': {'kit_draw'}})
        self.assertEqual(mc.only_in_modules(files, {'map': ['lib/map.c', 'lib/own.c']}, (), ('lib/',)), {})

    def test_a_module_may_bring_a_copy_along(self):
        files = {'tui/sun.c': 'int sun(void) { return 1; }\n', 'tui/kit/card.c': 'int card(void) { return sun(); }\n',
                 'tui/kit/sky.c': '#include "../sun.c"\n'}
        mods = {'gps': ['tui/sun.c'], 'kit': ['tui/kit/card.c', 'tui/kit/sky.c']}
        self.assertEqual(mc.only_in_modules(files, mods, (), ('tui/',)), {})
        self.assertEqual(mc.only_in_modules(files, {**mods, 'kit': mods['kit'][:1]}, (), ('tui/',)), {'tui/kit/card.c': {'sun'}})

    def test_the_linker_takes_a_file_only_when_a_taken_one_asks(self):
        defs = {'lib/a.c': ({'a'}, set()), 'lib/b.c': ({'b'}, set()), 'main/m.c': ({'m'}, set())}
        words = {'lib/a.c': {'a'}, 'lib/b.c': {'a', 'b'}, 'main/m.c': {'b'}}
        for real, taken in (({'lib/b.c': {'a'}, 'main/m.c': {'b'}}, True), ({'lib/b.c': {'a'}, 'main/m.c': set()}, False),
                            ({'lib/b.c': set(), 'main/m.c': {'b'}}, False)):
            self.assertEqual(mc.taken('lib/a.c', defs, words, ('lib/',), lambda g: real.get(g, set())), taken)

    def test_a_file_that_does_not_compile(self):
        t = self.tree({'good.c': 'int x;\n', 'bad.c': 'int x = y;\n'})
        out = mc.compile_all([(n, ['gcc', '-fsyntax-only', n], t) for n in ('good.c', 'bad.c')], 2)
        self.assertEqual([label for label, _ in out], ['bad.c'])
        self.assertIn('error', out[0][1][0])

    def test_a_name_that_nothing_has(self):
        """An app asked the image for a function nobody had written. The linker said so after 47 minutes."""
        texts = {'app/a.c': 'static int own(void) { return 1; }\nint a(void) { return own() + b() + old() + nobody(3); }\n',
                 'app/b.c': 'int b(void) { return sizeof(int); }\n'}
        self.assertEqual(mc.new_names({'app': ['app/a.c', 'app/b.c']}, texts, (), {'old'}), {'app/a.c': {'nobody'}})
        texts['app/b.c'] = '#include "../lib/n.c"\n' + texts['app/b.c']
        parts = {'n.c': '#include "m.inc"\n', 'm.inc': 'int nobody(int x) { return x; }\n'}
        self.assertEqual(mc.new_names({'app': ['app/a.c', 'app/b.c']}, texts, (), {'old'}, parts), {})

    def test_what_a_build_folder_can_give(self):
        import shutil
        import subprocess
        t = Path(self.tree({'x.c': 'int from_lib(void) { return 1; }\nstatic int hidden(void) { return 2; }\nint (*p)(void) = hidden;\n',
                            'rom.ld': '/* gone = 1; */ PROVIDE ( in_rom = 0x4fc00268 );\n_end = .;\n',
                            'ls_modules/ls_mod_exports.S': '    .word old\n    .word 0\n    .word older\n'}))
        self.assertIsNone(mc.image_gives(t, shutil.which('gcc')))
        subprocess.run(['gcc', '-c', 'x.c', '-o', 'x.o'], cwd=t, check=True)
        subprocess.run(['gcc-ar', 'rcs', 'libx.a', 'x.o'], cwd=t, check=True)
        (t / 'build.ninja').write_text('build cmake_object_order_depends_target_x.elf: phony\n\n'
                                       'build x.elf: LINK libx.a\n  FLAGS = -T rom.ld -Wl,--defsym=set_here=0\n\nbuild all: phony x.elf\n')
        names = mc.image_gives(t, shutil.which('gcc'))
        self.assertLessEqual({'from_lib', 'p', 'in_rom', '_end', 'set_here', '__divti3'}, names)
        self.assertFalse({'hidden', 'gone'} & names)
        self.assertEqual(mc.exported(t), {'old', 'older'})


if __name__ == '__main__':
    unittest.main()
