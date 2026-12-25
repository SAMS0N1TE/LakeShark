"""GCC 14 and `flag ? p->x + 1 : 1`: the rule in condload.py says what the board's compiler really does, and nothing in
the apps, their library or the firmware trips over it."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

SDK = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(SDK))
import condload
import lap
import lsdk

HEAD = '''#include <stdbool.h>
typedef struct P { unsigned char n; int m; } P; typedef struct { bool h; unsigned u : 1; unsigned v : 2; } T; bool fl(void);
'''
FORMS = ['%s ? p->m + 2 : 2' % c for c in ('s', '!s', '(q == 3)', 's && r', 's & r', 's || r', 's == true', 's != r', 'a[q]', 't->h', 't->u', 'q & 1', 't->v', 'fl()',
                                          '(bool)q', '(q & 4) != 0', 'ub', 'p', 'p != 0', '!q', 'q >= 0')]
FORMS += ['s ? %s' % x for x in ('p->m - 1 : -1', 'p->m - q : -q', '5 + p->m : 5', 'p->m + q : q', 'q + p->m : q', 'p->m | q : q', 'p->m ^ q : q', 'p->m * q : q', 'p->m : 0', 'p->m + 1 : 2', 'p[q].m + 2 : 2', 'p->m + 2.0f : 2.0f', 'q + (r ? p->m : -p->m) : q')]


class CondLoad(unittest.TestCase):
    def test_says_what_the_compiler_does(self):
        try:
            cc = lap.compiler()
        except lap.CompilerMissing:
            self.skipTest('no board compiler')
        if not re.search(r' 14\.', subprocess.run([str(cc), '--version'], capture_output=True, text=True).stdout.split('\n')[0]):
            self.skipTest('not GCC 14')
        lines = ['int x%d(const P *p, bool s, bool r, int q, const bool *a, const T *t, unsigned char ub) { return %s; }' % (i, f) for i, f in enumerate(FORMS)]
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp) / 'f.c'
            c.write_text(HEAD + '\n'.join(lines))
            out = subprocess.run([str(cc), *lap.CFLAGS, '-S', str(c), '-o', '-'], capture_output=True, text=True, check=True).stdout
        said = {line - 3 for line, _, _ in condload.scan(HEAD + '\n'.join(lines), condload.bools(HEAD) | {'s', 'r', 'a'})}
        for body in re.split(r'\n(?=x\d+:)', out):
            m = re.match(r'x(\d+):', body)
            if not m:
                continue
            form = FORMS[int(m[1])]
            loads = re.search(r'\tlw\s+\w+,4\(\w+\)', body)
            test = re.search(r'\tb(eq|ne|gt|lt|le|ge)', body)
            wrong = bool(loads) and not (test and test.start() < loads.start())
            self.assertEqual(wrong, int(m[1]) in said, form)

    def test_a_build_refuses_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'main.c').write_text('#include "lakeshark_app.h"\nint f(const int *p, bool on)\n{\n    return on ? p[0] - 1 : -1;\n}\n')
            log = []
            with self.assertRaises((lap.CompileError, lap.CompilerMissing)) as e:
                lap.build(tmp, log=log)
            if isinstance(e.exception, lap.CompileError):
                p = lsdk.parse_problems(''.join(log))
                self.assertEqual((p[0]['line'], p[0]['severity']), (4, 'error'))

    def test_nothing_of_ours_has_it(self):
        for app in sorted((SDK / 'apps').iterdir()):
            if app.is_dir():
                self.assertEqual(condload.app_problems(SDK, app, lap.project_sources(app)), '')
        self.assertEqual(condload.problems(sorted((SDK / 'lib').glob('*.c')), [*(SDK / 'lib').glob('*.h'), *(SDK / 'include').glob('*.h')]), '')
        parts = SDK.parent / 'components'
        if parts.is_dir():
            heads = [h for h in parts.rglob('*.h') if 'third_party' not in h.parts]
            known = set().union(*(condload.bools(condload._clean(h.read_text(encoding='utf-8', errors='replace'))) for h in heads))
            left = []
            for f in parts.rglob('*.c'):
                if 'third_party' in f.parts:
                    continue
                text = f.read_text(encoding='utf-8', errors='replace')
                own = condload.bools(condload._clean(text))
                # A name this file gives to a pointer is not the bool some header calls the same.
                points = set(re.findall(r'\*\s*(?:const\s+)?(\w+)\s*=', text)) - own
                left += ['%s:%d %s' % (f.name, line, c) for line, _, c in condload.scan(text, (known | own) - points)]
            # What these read is always there: one of 32 slots, a snapshot tested above, an array of the file.
            fine = ('rec_catch_core.c', 'iq_mission.c', 'ls_audio_view.c')
            self.assertEqual([x for x in left if not x.startswith(fine)], [])


if __name__ == '__main__':
    unittest.main()
