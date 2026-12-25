"""Arithmetic the compiler does through helper functions, looked at in the board's own machine code.

A PC does most of it in one instruction, so it cannot show that a helper is missing, does not fit into an app, or
was turned into a call of itself (float to int64, 2026-12-24)."""
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lap  # noqa: E402
import stackuse  # noqa: E402

KINDS = {
    'int64 to float': 'vf = (float)vi;', 'uint64 to float': 'vf = (float)vu;', 'float to int64': 'vi = (int64_t)vf;', 'float to uint64': 'vu = (uint64_t)vf;',
    'int64 to double': 'vd = (double)vi;', 'uint64 to double': 'vd = (double)vu;', 'double to int64': 'vi = (int64_t)vd;', 'double to uint64': 'vu = (uint64_t)vd;',
    'int64 /': 'vi = vi / vj;', 'int64 %': 'vi = vi % vj;', 'uint64 /': 'vu = vu / (uint64_t)vj;', 'uint64 %': 'vu = vu % (uint64_t)vj;', 'int64 *': 'vi = vi * vj;',
    'int64 <<': 'vi = vi << n;', 'int64 >>': 'vi = vi >> n;', 'uint64 >>': 'vu = vu >> n;',
    'popcount': 'n = __builtin_popcount(n) + __builtin_popcountll(vu);', 'clz': 'n = __builtin_clz(n) + __builtin_clzll(vu);', 'ctz': 'n = __builtin_ctz(n) + __builtin_ctzll(vu);',
    'ffs': 'n = __builtin_ffs(n) + __builtin_ffsll(vi);', 'parity': 'n = __builtin_parity(n) + __builtin_parityll(vu);', 'bswap': 'vu = __builtin_bswap64(vu);',
    'double + -': 'vd = vd + vd - 1;', 'double *': 'vd = vd * vd;', 'double /': 'vd = vd / 3.7;', 'double -x': 'vd = -vd;',
    'double <': 'n = (vd < 3) + (vd <= 4) + (vd > 5) + (vd >= 6) + (vd == 7) + (vd != 8);', 'unordered': 'n = __builtin_isunordered(vd, vd);',
    'double to int': 'n = (int)vd;', 'double to uint32': 'n = (int)(uint32_t)vd;', 'int to double': 'vd = n;', 'uint32 to double': 'vd = (uint32_t)n;',
    'float to double': 'vd = vf;', 'double to float': 'vf = (float)vd;', 'powi': 'vd = __builtin_powi(vd, n);', 'powif': 'vf = __builtin_powif(vf, n);',
    'complex float * /': '{ float _Complex a, b; __real__ a = vf; __imag__ a = vf; b = a * a; b = b / a; vf = __real__ b; }',
    'complex double * /': '{ double _Complex a, b; __real__ a = vd; __imag__ a = vd; b = a * a; b = b / a; vd = __real__ b; }',
    'long double': '{ long double q = vd; vd = (double)(q * q); }',
    'overflow *': '{ int64_t r; n = __builtin_mul_overflow(vi, vj, &r); }',
}
HEAD = ('#include "lakeshark_app.h"\nvolatile int64_t vi = 5, vj = 3; volatile uint64_t vu = 9; volatile float vf = 2; volatile double vd = 2; volatile int n = 3;\n')
FOOT = 'static void draw(void) { %s }\nLAP_APP(.id = "helpers", .name = "HELPERS", .sub = "test", .version = "0.1", .draw = draw);\n'


def run(tool, *args):
    cc = lap.compiler()
    r = subprocess.run([str(cc.with_name(cc.name.replace('gcc', tool))), *map(str, args)], capture_output=True, text=True, errors='replace')
    if r.returncode:
        raise AssertionError(r.stderr)
    return r.stdout


def calls(objects):
    """{function: {functions it calls}} from the relocations in the machine code."""
    out, f = {}, None
    for line in run('objdump', '-dr', objects).splitlines():
        m = re.match(r'[0-9a-f]+ <(.+)>:$', line)
        if m:
            f = m[1] if not m[1].startswith('.L') else f
            out.setdefault(f, set())
            continue
        m = re.search(r'R_RISCV_(?:CALL|CALL_PLT|JAL)\s+([\w.$]+)$', line)
        if m and f and not m[1].startswith('.L'):                   # a jump inside a function
            out[f].add(m[1])
    return out


def around(graph):
    """Those that come back to themselves."""
    bad = []
    for f in graph:
        seen, left = set(), list(graph[f])
        while left:
            t = left.pop()
            if t == f:
                bad.append(f)
                break
            if t in graph and t not in seen:
                seen.add(t)
                left += graph[t]
    return sorted(bad)


class BoardHelpers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            cls.cc = lap.compiler()
        except lap.CompilerMissing:
            raise unittest.SkipTest('no board compiler')
        cls.own = calls(next(o for o in lap.library(cls.cc) if o.name == 'lap_c.o'))

    def test_every_kind_has_helpers_that_end(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'kinds.c'
            src.write_text(HEAD + ''.join('void kind%d(void) { %s }\n' % (i, c) for i, c in enumerate(KINDS.values())))
            subprocess.run([str(self.cc), *lap.CFLAGS, '-I' + str(SDK / 'include'), '-c', str(src), '-o', str(src) + '.o'], check=True)
            kinds = calls(str(src) + '.o')
        libgcc = subprocess.run([str(self.cc), *lap.CFLAGS, '-print-libgcc-file-name'], capture_output=True, text=True, check=True).stdout.strip()
        graph = {**calls(libgcc), **self.own}                       # the SDK's own come first, as in the linker
        board = {x.removeprefix('__wrap_') for x in (SDK / 'exports.txt').read_text().split()}
        loops, used = set(around(graph)), set()
        for i, name in enumerate(KINDS):
            reached, left = set(), list(kinds['kind%d' % i])
            while left:
                t = left.pop()
                if t in reached:
                    continue
                reached.add(t)
                if t not in board:                                  # the board's own code answers for the others
                    self.assertIn(t, graph, name)
                    left += graph[t]
            self.assertEqual(sorted(reached & loops - board), [], name)
            used |= reached
        self.assertGreater(len(used), 30, sorted(used))
        self.assertLessEqual({'__fixsfdi', '__fixunssfdi', '__floatdisf', '__divdc3'}, used)

    def test_none_of_the_librarys_c_calls_comes_back_to_itself(self):
        self.assertGreater(len(self.own), 60)
        self.assertEqual(around(self.own), [])

    def test_every_kind_links_into_an_app(self):
        with tempfile.TemporaryDirectory() as tmp:
            app = Path(tmp) / 'helpers'
            app.mkdir()
            (app / 'main.c').write_text(HEAD + FOOT % '\n'.join(KINDS.values()))
            log = []
            lap.build(app, log=log)
            self.assertNotIn('calls itself', ''.join(log))

    def test_what_cannot_go_into_an_app_is_said_plainly(self):
        with tempfile.TemporaryDirectory() as tmp:
            app = Path(tmp) / 'helpers'
            app.mkdir()
            (app / 'main.c').write_text(HEAD + FOOT % '{ long double q = vd; vd = (double)(q * q / 3 + q); }')
            with self.assertRaises(lap.CompileError) as e:
                lap.build(app, log=[])
            self.assertRegex(e.exception.output, r'main\.c:1:1: error: .*divtf3.*Do that step in int64_t, double or float')

    def test_a_helper_folded_into_itself_stops_the_build(self):
        """The fault as it was, in a library of its own."""
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            (home / 'lib').mkdir()
            (home / 'include').mkdir()
            (home / 'lib/lap_c.c').write_text('#include <stdint.h>\n__attribute__((weak)) int64_t __fixsfdi(float f) { return (int64_t)(double)f; }\n')
            with mock.patch.object(lap, 'ROOT', home), self.assertRaises(lap.CompileError) as e:
                lap.library(self.cc)
            self.assertIn('__fixsfdi in the SDK library calls itself', e.exception.output)


if __name__ == '__main__':
    unittest.main()
