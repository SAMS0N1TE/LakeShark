"""The store of said sentences (audio/voice_said.c) on the PC: twice said is kept, sample for sample, the file keeps its size,
a damaged file is begun again. Needs gcc (CC)."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
AUDIO = os.path.join(HERE, '../../components/lakeshark/audio')
STUB = """#include <stddef.h>
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
extern size_t heap_now, heap_top;
static inline void *heap_caps_malloc(size_t n, int c) { (void)c; size_t *p = malloc(n + 16); if (!p) return NULL; *p = n; if ((heap_now += n) > heap_top) heap_top = heap_now; return p + 16 / sizeof(*p); }
static inline void heap_caps_free(void *p) { if (!p) return; size_t *q = (size_t *)p - 16 / sizeof(size_t); heap_now -= *q; free(q); }
"""
with tempfile.TemporaryDirectory() as d:
    open(os.path.join(d, 'esp_heap_caps.h'), 'w').write(STUB)
    exe = os.path.join(d, 'said.exe')
    win = ['-Dfsync=_commit', '-include', 'io.h'] if os.name == 'nt' else []
    subprocess.run([os.environ.get('CC', 'gcc'), '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', '-DVOICE_SAID_FILE="said.bin"', *win, '-I' + d, '-I' + AUDIO,
                    os.path.join(HERE, 'test_said.c'), os.path.join(AUDIO, 'voice_said.c'), '-o', exe], check=True)
    sys.exit(subprocess.run([exe, 'said.bin'], cwd=d).returncode)
