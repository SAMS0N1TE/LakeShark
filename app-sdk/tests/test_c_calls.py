"""lib/lap_c.c: every call against the PC's own C library, all of them in one app built for the board, and what the
pack step says about the calls that stay missing."""
from pathlib import Path
import contextlib
import io
import shutil
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import lap
import lsdk

APP = '''#include "lakeshark_app.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
%s
static void draw(void) { use(); }
LAP_APP(.id = "ccalls", .name = "C CALLS", .version = "1.0.0", .draw = draw);
'''
USE = '''static char b[64]; static volatile int v; static volatile float f; static volatile double d; static void *volatile p; static volatile long long l;
static int cmp(const void *x, const void *y) { return *(const char *)x - *(const char *)y; }
static void use(void) {
    char *s = b, *t; int c = v; float x = f, w; double y = d, z; time_t n = c; struct tm m;
    v = isalpha(c) + isdigit(c) + isspace(c) + isxdigit(c) + toupper(c) + tolower(c) + isprint(c) + ispunct(c) + isalnum(c) + isupper(c);
    v = strcspn(s, "a") + strspn(s, "a") + strcasecmp(s, b) + strncasecmp(s, b, v); p = strpbrk(s, "ab"); p = strtok(s, b); p = strtok_r(s, b, &t);
    p = strsep(&s, b); p = strdup(b); p = strndup(b, v); v = strlcpy(b, "x", v) + strlcat(b, "y", v); p = memchr(b, c, 9); p = stpcpy(b, "q");
    strncat(b, "x", v); p = bsearch(b, b, 4, 1, cmp); l = atoll(b); v = atol(b); d = atof(b) + strtod(b, &t); l = strtoll(b, &t, v) + strtoull(b, &t, v);
    sprintf(b, "%%d %%s", c, "x"); v = sscanf(b, "%%d %%f", &c, &x); srand(c); v = rand(); l = llabs(l); v = div(c, v).quot;
    f = log10f(x); f = log2f(x); f = truncf(x); v = lroundf(x) + lrintf(x); f = rintf(x) + cbrtf(x) + sinhf(x) + coshf(x) + tanhf(x) + exp2f(x);
    f = fdimf(x, f) + modff(x, &w) + frexpf(x, &c) + ldexpf(x, c) + nearbyintf(x) + fmodf(x, 3);
    d = fmod(y, 10000.0) + floor(y) + ceil(y) + trunc(y) + round(y) + sqrt(y) + fmax(y, d) + fmin(y, d) + hypot(y, d) + ldexp(y, c) + modf(y, &z); v = lround(y);
    gmtime_r(&n, &m); v = m.tm_hour;
    v = __builtin_clz(c) + __builtin_ctz(c) + __builtin_popcount(c) + __builtin_clzll(l) + __builtin_ctzll(l) + __builtin_popcountll(l) + ffs(c) + __builtin_ffsll(l);
    x = (float)l; l = (long long)x; x += (float)(unsigned long long)l; l = (long long)(unsigned long long)x; f = x * __builtin_powif(x, c); d = __builtin_powi(y, c);
    float _Complex g = x + w * 1.0fi, h = g * g / (g + 1); f = __real__ h; double _Complex i = y + z * 1.0i, j = i * i / (i + 1); d = __imag__ j;
}
'''.replace('%%', '%')


class CCalls(unittest.TestCase):
    def app(self, body):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        home = Path(tmp.name) / 'ccalls'
        home.mkdir()
        (home / 'main.c').write_text(APP % body)
        return home

    def test_against_the_pcs_own(self):
        env = lsdk.host_env()
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'c_calls.exe'
            subprocess.run([shutil.which('gcc', path=env.get('PATH')) or 'gcc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-format',
                            '-fno-builtin', '-DLAP_C_TEST', '-I' + str(SDK / 'lib'), str(SDK / 'tests/test_c_calls.c'),
                            str(SDK / 'lib/lap_c.c'), '-lm', '-o', str(exe)], env=env, check=True)
            r = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=300)
            print(r.stdout)
            self.assertEqual(r.returncode, 0, r.stdout)

    def build(self, home):
        try:
            return lsdk.build(home)
        finally:
            shutil.rmtree(home / 'build', ignore_errors=True)

    def test_all_of_them_in_an_app(self):
        r = self.build(self.app(USE))
        if r.error_code == 'compiler_missing':
            self.skipTest('no board compiler')
        self.assertTrue(r.ok, r.problems)
        self.assertEqual([p for p in r.problems if p['severity'] == 'error'], [])
        self.assertNotIn('calls itself', r.output)      # a helper the compiler turned into a call of itself; a PC does not show it

    def test_an_apps_own_wins(self):
        r = self.build(self.app('size_t strcspn(const char *s, const char *set) { return s[0] == set[0]; }\n'
                                'static void use(void) { lap_log("%d %d", (int)strcspn("a", "b"), (int)strspn("a", "b")); }'))
        if r.error_code == 'compiler_missing':
            self.skipTest('no board compiler')
        self.assertTrue(r.ok, r.problems)

    def test_what_is_missing_is_named_with_its_line(self):
        home = self.app('#include <errno.h>\n#include <assert.h>\nstatic volatile double d;\nstatic void use(void) {\n    printf("%d", errno);\n'
                        '    d = sin(d);\n    assert(d);\n    fopen("a", "r");\n    void own_thing(void);\n    own_thing();\n}')
        r = self.build(home)
        if r.error_code == 'compiler_missing':
            self.skipTest('no board compiler')
        self.assertFalse(r.ok)
        first = (home / 'main.c').read_text().splitlines().index('    printf("%d", errno);') + 1
        got = {p['message'].split()[0]: (p['line'] - first, p['message']) for p in r.problems if 'not there for apps' in p['message']}
        self.assertEqual({k: v[0] for k, v in got.items()},
                         {'printf': 0, 'errno': 0, 'sin': 1, 'assert': 2, 'fopen': 3, 'own_thing': 4})
        self.assertIn('lap_log', got['printf'][1])
        self.assertIn('Use sinf with a float', got['sin'][1])
        self.assertIn('lap_file_open', got['fopen'][1])
        err = io.StringIO()
        with contextlib.redirect_stderr(err), self.assertRaises(lap.MissingCalls):
            lap.build(home, home / 'x.lap')
        self.assertRegex(err.getvalue(), r'main\.c:%d:\d+: error: sin is not there for apps' % (first + 1))

    def test_a_helper_of_the_compiler_that_does_not_fit_is_said_plainly(self):
        said = lap.unfit("x/libgcc.a(_powitf2.o): relocation R_RISCV_HI20 against `a local symbol' can not be used when making a shared object; "
                         "recompile with -fPIC\nx/ld.exe: relocation R_RISCV_CALL_PLT against `__wrap___muldf3' which may bind externally", 'main.c')
        self.assertRegex(said, r'^main\.c:1:1: error: .*_powitf2')
        self.assertEqual(lap.unfit('main.c:3:1: error: nonsense', 'main.c'), '')

    def test_no_advice_names_a_call_that_is_not_there(self):
        import re
        have = {n for n in (SDK / 'exports.txt').read_text().split()} | set(re.findall(r'N\((\w+)\)', (SDK / 'lib/lap_c.c').read_text()))
        for _, text in lap.INSTEAD:
            for n in re.findall(r'\b((?:lap|l3)_\w+[a-z])\b', text):
                self.assertIn(n, have, text)


if __name__ == '__main__':
    unittest.main()
