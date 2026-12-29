"""make_words_pie.py : writes audio/nvoice/nv_dot_words.h from the vector lines
in nv_dot.h, for chips before and from revision 3. LAP_CC or IDF_TOOLS_PATH name
the compiler, as for an app; --check says whether the file is up to date."""
import re, struct, subprocess, sys, tempfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import lap
SRC = HERE.parents[1] / 'components/lakeshark/audio/nvoice'
ARCH = {'R1': 'xesppie', 'R3': 'xespv'}
cc = Path(lap.compiler())
out = ['/* Written by app-sdk/voice/make_words_pie.py from nv_dot.h. */']
with tempfile.TemporaryDirectory() as tmp:
    for name in ('NV_DOT', 'NV_DOT16'):
        for rev, arch in ARCH.items():
            c, o, b = (Path(tmp) / f for f in ('a.c', 'a.o', 'a.bin'))
            c.write_text('#include "nv_dot.h"\n__asm__(".section .words,\\"ax\\"\\n" %s_ASM);\n' % name)
            subprocess.run([str(cc), '-march=rv32imafc_zicsr_zifencei_' + arch, '-mabi=ilp32f', '-mno-relax', '-I' + str(SRC), '-c', str(c), '-o', str(o)], check=True)
            subprocess.run([str(cc).replace('-gcc', '-objcopy'), '-O', 'binary', '-j', '.words', str(o), str(b)], check=True)
            d = b.read_bytes(); assert len(d) > 20 and not len(d) % 2
            h = ['0x%04x' % x for x in struct.unpack('<%dH' % (len(d) // 2), d)]
            rows = ['    ".half %s\\n\\t"' % ', '.join(h[i:i + 10]) for i in range(0, len(h), 10)]
            out.append('#define %s_WORDS_%s \\\n%s' % (name, rev, ' \\\n'.join(rows)))
text = '\n'.join(out) + '\n'; f = SRC / 'nv_dot_words.h'
if '--check' in sys.argv: sys.exit(0 if f.read_text() == text else 'nv_dot_words.h is not what nv_dot.h says: run make_words_pie.py')
f.write_text(text, newline='\n')
