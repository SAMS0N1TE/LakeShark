"""Which part of a task's stack the search for pointers into app modules reads (ls_mod_world.c, stacks()).

FreeRTOS moves a task's stack base up by 132 bytes when the task first works out a decimal: the FPU's
save area goes to the bottom of the stack (port.c, pxPortGetCoprocArea). Such a stack was not recognised
as its block, so all of it was read, and what returned calls had left in its unused part could keep an
app in memory. Found on a T-Display, where `mod why all` met its own notes on the console's stack."""
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

from test_audio_reinit import ROOT, body

HARNESS = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef struct { uintptr_t at; size_t n; } ls_mem_t;
typedef struct { void *pxDummy1; struct { void *pvDummy3[5]; } xDummy3[2]; void *pxDummy6; } StaticTask_t;
typedef StaticTask_t *TaskHandle_t;
typedef unsigned UBaseType_t;
typedef struct { void *pvDummy1[4]; StaticTask_t lists; UBaseType_t uxDummy4[3]; } StaticQueue_t;
static bool ls_heap_begins_in(uintptr_t at, size_t n) { return 20016 - at < n; }     /* the reserve's first byte */
#define HEAP_LEAST 1024u
#define OWNER(t, i) ((t)->xDummy3[i].pvDummy3[2])
static TaskHandle_t s_on[2];
#define xTaskGetCurrentTaskHandleForCore(c) (s_on[c])
#define xTaskGetCurrentTaskHandle() (s_on[0])
#define esp_ptr_internal(p) ((void)(p), true)
static bool still_there(const ls_mem_t *b) { return b->n; }
@BODY@
#define SOC_EXTRAM_LOW 0x48000000u
#define SOC_EXTRAM_HIGH 0x4c000000u
#define CONSTANTS 4
#include <stddef.h>
static struct { const uint32_t *at; uint32_t was; } s_const[CONSTANTS];
@CONSTANTS@
static uint32_t data[] = {7, 0x49206575, 0x4ff1b928, 0x47ffffff, 0x4c000000, 0x48000000}, more[] = {0x4950534d, 0x484d3034, 0x48434143, 0x49742400};
static struct { uint8_t a[64], stack[4][2048], z[64]; StaticTask_t t[4]; } m;
int main(void) {
    ls_mem_t row[10], skip[8]; size_t n = 0;
    row[n++] = (ls_mem_t){(uintptr_t)m.a, 64};
    for (int i = 0; i < 4; i++) row[n++] = (ls_mem_t){(uintptr_t)m.stack[i], 2048};
    row[n++] = (ls_mem_t){(uintptr_t)m.z, 64};
    for (int i = 0; i < 4; i++) {
        StaticTask_t *t = &m.t[i];
        OWNER(t, 0) = OWNER(t, 1) = t;
        t->pxDummy6 = m.stack[i] + (i & 1 ? 132 : 0);     /* 1 and 3 have worked out a decimal */
        t->pxDummy1 = m.stack[i] + 1500;
        row[n++] = (ls_mem_t){(uintptr_t)t, sizeof *t};
    }
    s_on[0] = &m.t[1];                                     /* the searching task */
    s_on[1] = &m.t[2];                                     /* runs meanwhile: all of its stack counts */
    const size_t k = stacks(skip, 8, row, n);
    for (size_t i = 0; i < k; i++)
        for (int j = 0; j < 4; j++)
            if (skip[i].at >= (uintptr_t)m.stack[j] && skip[i].at < (uintptr_t)m.stack[j] + 2048)
                printf("%d:%d+%d ", j, (int)(skip[i].at - (uintptr_t)m.stack[j]), (int)skip[i].n);
    note_constants(data, data + 6);
    data[1] = 0x49206579;                                  /* a variable after all: read again */
    note_constants(more, more + 4);                        /* more of them than there is room for */
    const size_t c = constants(skip);
    printf("%d", (int)c);
    printf(" own%d", skip[0].at == (uintptr_t)s_const && skip[0].n == sizeof(s_const));
    for (size_t i = 1; i < c; i++) printf(" %08x+%d", *(uint32_t *)skip[i].at, (int)skip[i].n);
    /* stacks that are arrays of the program: 0 waits, 1 runs, 2 and 3 name one stack, 4 is no task */
    static struct { uint8_t pad[40]; StaticTask_t t[5]; uint8_t stack[5][4096]; } p;
    for (int i = 0; i < 5; i++) {
        StaticTask_t *t = &p.t[i];
        OWNER(t, 0) = t;
        OWNER(t, 1) = i == 4 ? NULL : t;
        t->pxDummy6 = p.stack[i == 3 ? 2 : i];
        t->pxDummy1 = (uint8_t *)t->pxDummy6 + 3000 + i * 100;
    }
    s_on[0] = NULL; s_on[1] = &p.t[1];
    const ls_mem_t area = {(uintptr_t)&p, sizeof p};
    const size_t q = static_stacks(skip, 8, &area, 1);
    printf(" |");
    for (size_t i = 0; i < q; i++) if (skip[i].n) printf(" %d+%d", (int)((skip[i].at - (uintptr_t)p.stack) / 4096), (int)skip[i].n);
    /* a heap within a block: 1 holds 2 and 3, 4 begins where 1 ends */
    const ls_mem_t h[] = {{10000, 5000}, {20000, 5000}, {20100, 2000}, {25000, 5000}, {30000, 100}};
    uint8_t plain[5] = {0};
    heaps_inside(plain, h, 5);
    printf(" | %d%d%d%d%d", plain[0], plain[1], plain[2], plain[3], plain[4]);
    /* queues of four places of two words: 0 empty, 1 with one waiting, 2 no queue, 3 a semaphore */
    typedef struct { StaticQueue_t q; uintptr_t place[4][2]; } queue_t;
    static queue_t u[4];
    ls_mem_t qr[4];
    for (int i = 0; i < 4; i++) {
        u[i].q = (StaticQueue_t){.pvDummy1 = {u[i].place, u[i].place[1], u[i].place[4]}, .uxDummy4 = {i == 1, 4, sizeof u[i].place[0]}};
        qr[i] = (ls_mem_t){(uintptr_t)&u[i], sizeof u[i]};
    }
    u[2].q.pvDummy1[0] = u;
    u[3].q.pvDummy1[0] = &u[3];
    u[3].q.uxDummy4[2] = 0;
    const size_t eq = empty_queues(skip, 8, qr, 4);
    printf(" | %d %d", (int)eq, skip[0].at == (uintptr_t)u[0].place && skip[0].n == sizeof u[0].place);
    return 0;
}
'''


GIVE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_mod_refs.h"
static int freed, dirty;
static size_t heap_caps_get_allocated_size(void *p) { (void)p; return 256; }
static void heap_caps_free(void *p) {
    if (!p) return;
    freed++;
    for (int i = 0; i < 256; i++) dirty += ((unsigned char *)p)[i] != 0;
    free(p);
}
@BODY@
int main(void) {
    ls_world_t w = {0};
    void *t[7];
    for (int i = 0; i < 7; i++) memset(t[i] = malloc(256), 0x48, 256);
    w.area = t[0]; w.block = t[1]; w.skip = t[2]; w.mark = t[3]; w.todo = t[4]; w.plain = t[5]; w.by = t[6];
    ls_mod_world_give(&w);
    ls_mod_world_give(&w);
    printf("%d freed, %d bytes left in them", freed, dirty);
    return 0;
}
'''


LAST = r'''
#include <stdio.h>
#include "ls_mod_refs.h"
int main(void) {
    /* the app is m[0..9], a header of two words, then a block of six */
    static uintptr_t m[18];
    const ls_mem_t app = {(uintptr_t)m, 11 * sizeof m[0]}, block = {(uintptr_t)&m[12], 6 * sizeof m[0]};
    ls_world_t w = {0};
    ls_refs_result_t r;
    const char *said[] = {[LS_REFS_FREE] = "free", [LS_REFS_HELD] = "held"};
    m[17] = (uintptr_t)&m[10];
    printf("%s ", said[ls_mod_refs_in(&w, &app, 1, block, &r)]);
    m[16] = (uintptr_t)&m[10];                      /* the same address anywhere else counts */
    printf("%s ", said[ls_mod_refs_in(&w, &app, 1, block, &r)]);
    m[16] = 0;
    m[17] = (uintptr_t)&m[9];                       /* and any other in the last word */
    printf("%s", said[ls_mod_refs_in(&w, &app, 1, block, &r)]);
    return 0;
}
'''


class Stacks(unittest.TestCase):
    def test_its_tables_are_empty_when_freed(self):
        """They hold the address of every module; the next owner of that memory may not clear it."""
        src = (ROOT / 'components/apps/tui/ls_mod_world.c').read_text(encoding='utf-8')
        code = body(src, 'static void done_with(') + '\n' + body(src, 'void ls_mod_world_give(')
        with tempfile.TemporaryDirectory() as t:
            c, exe = pathlib.Path(t) / 'a.c', pathlib.Path(t) / 'a.exe'
            c.write_text(GIVE.replace('@BODY@', code))
            tui = ROOT / 'components/apps/tui'
            subprocess.run([shutil.which('gcc'), '-std=gnu11', '-Wall', '-I', str(tui), str(c), str(tui / 'ls_mod_refs.c'),
                            '-o', str(exe)], check=True)
            self.assertEqual(subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout,
                             '7 freed, 0 bytes left in them')

    def test_a_task_that_used_the_fpu(self):
        src = (ROOT / 'components/apps/tui/ls_mod_world.c').read_text(encoding='utf-8')
        code = body(src, 'static const ls_mem_t *block_of(') + '\n' + body(src, 'static size_t stacks(')
        with tempfile.TemporaryDirectory() as t:
            c, exe = pathlib.Path(t) / 'a.c', pathlib.Path(t) / 'a.exe'
            consts = body(src, 'static void note_constants(') + '\n' + body(src, 'static size_t constants(')
            consts += '\n#define STATIC_STACK_MOST (128u << 10)\n' + body(src, 'static size_t static_stacks(') + '\n' + body(src, 'static void heaps_inside(') + '\n' + body(src, 'static size_t empty_queues(')
            c.write_text(HARNESS.replace('@BODY@', code).replace('@CONSTANTS@', consts))
            subprocess.run([shutil.which('gcc'), '-std=gnu11', '-Wall', '-Werror', str(c), '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout
        # Below the saved stack pointer nothing is read, and nothing at all of the searching task's own.
        self.assertEqual(out.split()[:3], ['0:0+1500', '1:0+2048', '3:0+1500'])
        # Words that looked like an address before there was a heap, as long as they stay the same.
        self.assertEqual(out.split()[3:9], ['4', 'own1', '48000000+4', '4950534d+4', '484d3034+4', '|'])
        # A stack that is an array: only of a task that waits, and that is the only one to name it.
        self.assertEqual(out.split()[9:11], ['0+3000', '|'])
        # The block that is a heap, though nothing was given out of it.
        self.assertEqual(out.split()[11], '01000')
        # The places of the empty queue, not of the one with something in it.
        self.assertEqual(out.split()[12:], ['|', '1', '1'])

    def test_what_the_heap_left_in_a_block(self):
        """The last word of a block may say where its own header is. That is where the app before it ends."""
        with tempfile.TemporaryDirectory() as t:
            c, exe = pathlib.Path(t) / 'a.c', pathlib.Path(t) / 'a.exe'
            c.write_text(LAST)
            tui = ROOT / 'components/apps/tui'
            subprocess.run([shutil.which('gcc'), '-std=gnu11', '-Wall', '-I', str(tui), str(c), str(tui / 'ls_mod_refs.c'),
                            '-o', str(exe)], check=True)
            self.assertEqual(subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout, 'free held held')

    def test_every_place_a_stack_lies_in_is_read(self):
        """The stacks of mesh, touch, settings and BOOT lie in the clock's memory, which the search
        did not read: an app could have been taken from under one of them."""
        src = (ROOT / 'components/apps/tui/ls_mod_world.c').read_text(encoding='utf-8')
        read = src[src.index('} STATICS[] ='):].split('};')[0]
        places = {'RTC_NOINIT_ATTR': '_rtc_noinit', 'EXT_RAM_BSS_ATTR': '_ext_ram_bss', 'TCM_DRAM_ATTR': '_tcm_data', 'DRAM_ATTR': '_data',
                  '': '_bss'}
        found = set()
        for top in ('main', 'components/apps', 'components/lakeshark', 'components/meshcore'):
            for f in (ROOT / top).rglob('*.c*'):
                if f.suffix not in ('.c', '.cpp'):
                    continue
                for line in f.read_text(encoding='utf-8', errors='replace').splitlines():
                    if re.match(r'static\b.*\bStackType_t\b(?!\s*\*)', line):
                        found.update(re.findall(r'\b\w+_ATTR\b', line) or [''])
        self.assertIn('RTC_NOINIT_ATTR', found)
        for attr in found:
            self.assertIn(attr, places, 'a stack in a place the search does not know')
            self.assertIn(places[attr] + '_start', read)


if __name__ == '__main__':
    unittest.main()
