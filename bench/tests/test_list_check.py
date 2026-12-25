"""`crumb check` on lists built, and broken, by IDF's own list.c.

A sound list must pass with any number of waiting tasks. Each way a list can go wrong must be named:
an item put in twice, the header written over or taken back to an older state, a pointer that leads
out of memory, an item of another list. None may walk without end."""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

from test_audio_reinit import ROOT

IDF = next((p for p in (pathlib.Path(os.environ.get('IDF_PATH', '')), pathlib.Path('C:/esp/v5.5.4/esp-idf'))
            if (p / 'components/freertos/FreeRTOS-Kernel/list.c').is_file()), None)

CODE = r'''
#include <stdio.h>
#include <string.h>
#include "FreeRTOS.h"
#include "list_check.h"
/* the board's addresses are 32 bits: memory is an array, an address an offset into it */
static uint32_t mem[4096];
static bool word(uint32_t at, uint32_t *w) { if (at < 64 || at >= sizeof mem || (at & 3)) return false; *w = mem[at / 4]; return true; }
#define W(a) mem[(a) / 4]
static void init(uint32_t l) { W(l) = 0; W(l + 4) = l + 8; W(l + 8) = 0xffffffff; W(l + 12) = W(l + 16) = l + 8; }
/* vListInsert and uxListRemove, statement for statement */
static bool insert(uint32_t l, uint32_t i)
{
    uint32_t it; const uint32_t v = W(i);
    int steps = 0;
    if (v == 0xffffffff) it = W(l + 16);
    else for (it = l + 8; W(W(it + 4)) <= v; it = W(it + 4)) if (++steps > 1000) return false;
    W(i + 4) = W(it + 4); W(W(i + 4) + 8) = i; W(i + 8) = it; W(it + 4) = i; W(i + 16) = l; W(l)++;
    return true;
}
static void removed(uint32_t i)
{
    const uint32_t l = W(i + 16);
    W(W(i + 4) + 8) = W(i + 8); W(W(i + 8) + 4) = W(i + 4);
    W(i + 16) = 0; W(l)--;
}
#define L 256u
#define M 512u
#define T(k) (1024u + 128u * (k))
#define I(k) (T(k) + 24u)
static void fresh(int n)
{
    memset(mem, 0, sizeof mem); init(L); init(M);
    for (int k = 0; k < 12; k++) { W(I(k)) = 10 + (k * 7) % 5; W(I(k) + 12) = T(k); if (k < n) insert(L, I(k)); }
}
static int bad;
static void expect(const char *want, int k, int line)
{
    const list_check_t r = list_check(I(k), T(k), word);
    if ((!want) != (!r.what) || (want && !strstr(r.what, want))) { printf("line %d: '%s', wanted '%s'\n", line, r.what ? r.what : "ok", want ? want : "ok"); bad = 1; }
}
#define E(w, k) expect(w, k, __LINE__)
int main(void)
{
    for (int n = 0; n <= 12; n++) { fresh(n); for (int k = 0; k < 12; k++) E(NULL, k); }
    fresh(3); removed(I(1)); E(NULL, 0); E(NULL, 1); E(NULL, 2);
    fresh(1); insert(L, I(0)); E("follows itself", 0);                      /* twice, alone */
    /* the header taken back to an older state: the lost write. It is quiet once, and the insert after the next never ends */
    fresh(1);
    { uint32_t old[5]; memcpy(old, &W(L), 20); removed(I(0)); memcpy(&W(L), old, 20); insert(L, I(0)); E("follows itself", 0);
      if (insert(L, I(0))) { printf("the kernel's walk was to hang\n"); bad = 1; } }
    fresh(1); { uint32_t was[5]; fresh(0); memcpy(was, &W(L), 20); insert(L, I(0)); memcpy(&W(L), was, 20); } E("not in its own list", 0);
    fresh(3); W(L) = 9; E("more or fewer", 1);
    fresh(3); W(L + 12) = 0x4ff00000; E("outside the memory", 0);
    fresh(3); W(I(1) + 4) = 3; E("outside the memory", 0);
    fresh(3); W(I(1) + 8) = 4; E("way back", 0);
    fresh(3); W(I(2) + 16) = M; E("another list", 0);
    fresh(3); W(L + 16) = I(0); W(I(0) + 12) = 1; E("own item", 0); 
    fresh(3); { const uint32_t f = W(L + 12), g = W(f + 4); W(g + 4) = f; } E("way back", 0);
    fresh(3); W(I(0) + 16) = 0x50000000; E("outside the memory", 0);
    if (!bad) printf("every damage is named\n");
    return bad;
}
'''


class ListCheckTest(unittest.TestCase):
    def test_every_damage_is_named(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = pathlib.Path(tmp)
            (t / 'FreeRTOS.h').write_text('#pragma once\n')
            (t / 't.c').write_text(CODE, encoding='utf-8')
            r = subprocess.run([shutil.which('gcc'), '-std=gnu17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(t), '-I', str(ROOT / 'main'),
                                str(t / 't.c'), '-o', str(t / 't.exe')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-4000:])
            r = subprocess.run([str(t / 't.exe')], capture_output=True, text=True, timeout=30)
            print(r.stdout, end='')
            self.assertEqual(r.returncode, 0, r.stdout)

    @unittest.skipUnless(IDF, 'no ESP-IDF on this machine')
    def test_the_kernel_still_does_it_this_way(self):
        code = (IDF / 'components/freertos/FreeRTOS-Kernel/list.c').read_text(encoding='utf-8')
        for line in ('pxNewListItem->pxNext = pxIterator->pxNext;', 'pxNewListItem->pxPrevious = pxIterator;', 'pxIterator->pxNext = pxNewListItem;',
                     'pxItemToRemove->pxNext->pxPrevious = pxItemToRemove->pxPrevious;', 'pxItemToRemove->pxPrevious->pxNext = pxItemToRemove->pxNext;'):
            self.assertIn(line, code)

    def test_the_command_runs_it(self):
        code = (ROOT / 'main/panic_crumb.c').read_text(encoding='utf-8')
        self.assertIn('#include "list_check.h"', code)
        command = code[code.index('static int cmd_crumb('):]
        self.assertRegex(command[:command.index('\n}')], r'"check"\)\) return check\(')
        body = code[code.index('static int check('):]
        body = body[:body.index('\n}')]
        for call in ('heap_caps_check_integrity(MALLOC_CAP_INTERNAL', 'ls_heap_used(MALLOC_CAP_INTERNAL', 'list_check(item, tcb, list_word)', 'print_beside('):
            self.assertIn(call, body)


if __name__ == '__main__':
    unittest.main()
