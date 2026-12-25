"""plain_check.py finds the allocations and calls the right ones red (its part inside gdb needs a firmware)."""
import sys
import unittest

from test_audio_reinit import ROOT

sys.path.insert(0, str(ROOT / 'bench' / 'tools'))
import plain_check as P  # noqa: E402

CODE = '''
#define GET(n) heap_caps_malloc(n, MALLOC_CAP_SPIRAM)
void a(void) {
    float *x = heap_caps_malloc(n * sizeof(*x), MALLOC_CAP_SPIRAM);
    s->wide = (wide_t *)ls_mem_plain(heap_caps_calloc(2,
        sizeof(wide_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!(S.lent[i] = heap_caps_malloc(room, caps))) return;   /* y = heap_caps_malloc(1, MALLOC_CAP_SPIRAM); */
    dma = heap_caps_malloc(64, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    char *late = heap_caps_malloc(n, MALLOC_CAP_SPIRAM); ls_mem_plain(late);
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
}
'''


class PlainCheck(unittest.TestCase):
    def test_places(self):
        got = [(t, marked, said) for _, _, t, marked, _, said in P.in_file('x.c', CODE)]
        self.assertEqual(got, [('x', False, 'float'), ('s->wide', True, None), ('S.lent[i]', False, None),
                               ('late', True, 'char'), (None, False, None)])
        self.assertGreater(len(list(P.sites(str(ROOT)))), 400)

    def test_verdict(self):
        def red(marked, at, size=4, call='heap_caps_malloc(n * 4, MALLOC_CAP_SPIRAM)', f='x.c', union=False, **k):
            return P.judge(dict(f=f, target='s', marked=marked, at=at, size=size, call=call, union=union, type='t', **k))[1]
        self.assertTrue(red(False, ''))
        self.assertFalse(red(True, ''))
        self.assertTrue(red(True, 'cb: void (*)(void)'))
        self.assertFalse(red(False, 'cb: void (*)(void)'))
        self.assertFalse(red(True, 'job: const trim_job *', f='components/apps/tui/ls_mod.c'))      # named with its reason
        self.assertFalse(red(False, '', size=1))                    # bytes: nobody knows
        self.assertFalse(red(False, '', union=True))
        one = 'heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM)'
        self.assertFalse(red(False, '', size=200, call=one))
        self.assertTrue(red(False, '', size=5000, call=one))
        self.assertTrue(red(False, '', size=200, call=one.replace('(1,', '(n,')))
        self.assertEqual(P.judge(dict(f='x.c', target='s', marked=False, why='?')), ('not known', False))

    def test_variables(self):
        table = [(0x1000, 64), (0x2000, 16), (0x3000, 8), (0x4000, 4)]
        mark = dict(f='x.c', line=3, what='v', at='', stack=False, type='int [16]')
        got = dict(marks=[dict(mark, address=0x1000), dict(mark, address=0x2000, at='cb: void (*)(void)'),
                          dict(mark, address=0x3000, stack=True), dict(mark, address=None)],
                   large=[dict(address=a, size=n, name=name, type='char []', f='x.c', at=at, union=False, stack=False)
                          for a, n, name, at in ((0x1000, 40000, 'marked', ''), (0x20000, 40000, 'big', ''),
                                                 (0x30000, 2000, 'small', ''), (0x40000, 90000, 'has', 'p: char *'))])
        red, say = P.judge_statics(dict(table=table, marks=[]), got)
        self.assertEqual(len(red), 3)
        self.assertIn('CAN HOLD AN ADDRESS', red[0])
        self.assertIn('A STACK', red[1])
        self.assertIn('0x4000', red[2])                             # in the table, and no mark accounts for it
        self.assertEqual([l for l in say if 'not marked' in l and 'big' in l], say[:-1])
        self.assertIn('1 marks are not in this image', say[-1])
        self.assertEqual(sum('small' in l for l in P.judge_statics(dict(table=table, marks=[]), got, True)[1]), 1)

    def test_type_from_the_source(self):
        text = 'x;\n    EXT_RAM_BSS_ATTR static double P[2], dP[3];\n    M(P);\n    M(dP);\nstatic const char *n[4];\nM(n);\nstatic rec_t r;\nM(r);\n'
        self.assertEqual([P.declared(text, l, n) for l, n in ((3, 'P'), (4, 'dP'), (6, 'n'), (8, 'r'), (8, 'q'))],
                         ['double', 'double', None, 'rec_t', None])

    def test_marks_in_the_source(self):
        names = {(f.rsplit('/', 1)[-1], what) for f, _, what in P.statics(str(ROOT))}
        self.assertIn(('mode-s.c', 'maglut'), names)
        self.assertIn(('ls_cells_worker.h', 'cw.buf'), names)
        self.assertFalse([n for n in names if n[0] == 'ls_mem_plain.h'])

    def test_the_named_ones_exist(self):
        """A reason for a buffer that is gone would excuse the next one of that name."""
        have = {(f, t): marked for f, _, t, marked, _, _ in P.sites(str(ROOT))}
        self.assertEqual({k: have.get(k) for k in P.MARKED}, dict.fromkeys(P.MARKED, True))
        self.assertEqual({k: have.get(k) for k in P.UNMARKED}, dict.fromkeys(P.UNMARKED, False))


if __name__ == '__main__':
    unittest.main()
