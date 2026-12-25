"""wrap_check.py: a guard the linker lost, one that is passed by, and one that works."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
import wrap_check as W  # noqa: E402

NINJA = """build x.a: LIB a.obj
  LINK_FLAGS = -Wl,--wrap=other

build lakeshark.elf: CXX_EXECUTABLE_LINKER__lakeshark.elf_ a.obj
  LINK_LIBRARIES = -Wl,--wrap=lost  -Wl,--wrap=lost -Wl,--wrap=good --wrap past -Wl,--wrap=unused

build z: phony
""".replace('--wrap past', '-Wl,--wrap=past')
CODE = """40000000 <sdio_rx.lto_priv.0>:
40000004:	jal	40000100 <lost>
40000008:	jal	40000200 <__wrap_good>
40000100 <lost>:
40000104:	bnez	a0,40000108 <lost+0x8>
40000200 <__wrap_good>:
40000204:	jal	40000300 <good>
40000400 <sneak.part.1>:
40000404:	j	40000500 <past.isra.0>
40000600 <__wrap_past>:
40000604:	j	40000500 <past.isra.0>
"""


class WrapCheck(unittest.TestCase):
    def test_all(self):
        names = W.wraps(NINJA)
        self.assertEqual(names, ['lost', 'good', 'past', 'unused'])
        calls = W.callers(CODE.splitlines(True), names)
        rows = {f: (a, why) for f, a, why in W.judge(names, {'lost', 'good', '__wrap_good', 'past', '__wrap_past'}, calls)}
        self.assertEqual({f: r[0] for f, r in rows.items()}, {'lost': 'no', 'good': 'yes', 'past': 'no', 'unused': '-'})
        self.assertIn('sneak', rows['past'][1])

    def test_inlined_away(self):
        self.assertEqual(W.judge(['f'], set(), {})[0][1], '-')
        self.assertEqual(W.judge(['f'], set(), {}, {'f'})[0][1], 'no')

    def test_sources(self):
        text = {'def.c': '/* f(x) { */\nint\nf(int a,\n  int b)\n{ return 0; }\nint g(void) { return 1; }\n',
                'call.c': 'int f(int a, int b);\nvoid x(void) { if (f(1, 2)) y(); }\n',
                'ptr.c': 'extern int g(void);\nstatic struct s t = { .h = g };\n',
                'proto.c': 'extern int f(int a, int b);\n// f(1);\n'}
        lto = 'gcc -Os -flto=auto'
        look = lambda **c: W.risky(['f', 'g'], {k + '.c': v for k, v in c.items()}, text.get)
        self.assertEqual(look(**{'def': lto, 'call': lto, 'proto': lto}), [('f', ['def.c'], ['call.c'])])
        self.assertEqual(look(**{'def': lto, 'ptr': lto}), [('g', ['def.c'], ['ptr.c'])])
        self.assertEqual(look(**{'def': lto + ' -fno-lto', 'call': lto}), [])
        self.assertEqual(look(**{'def': lto, 'call': 'gcc -Os'}), [])
        self.assertEqual(look(**{'def': lto, 'call': lto + ' -Df=__wrap_f'}), [])


if __name__ == '__main__':
    unittest.main()
