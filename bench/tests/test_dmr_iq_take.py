"""`dmr iq`: the recorder gives its memory back, and stop works in any state."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "components/lakeshark/apps/p25/p25_lr_iq_take.inc"

HARNESS = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct { const uint8_t *data; size_t bytes; } lr2021_iq_block;
typedef struct { uint32_t voice_bursts; } dmr_watch_t;
#define EXT_RAM_BSS_ATTR
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define MALLOC_CAP_INTERNAL 4
#define MALLOC_CAP_DMA 8
#define pdPASS 1
#define mkdir(p, m) (void)0
#define vTaskDelay(n) (void)0
#define vTaskDelete(t) (void)0
static struct { bool lr_iq_active, lr_narrow_filter; } P25;
static uint32_t s_radio_freq_hz = 460000000;
static uint32_t bursts;
static int held;
static size_t largest = 6000000;
static void *heap_caps_malloc(size_t n, int c) { if (n > largest) return NULL; if (c & MALLOC_CAP_SPIRAM) held++; return malloc(n); }
static void take_free(void *p);
#define heap_caps_free take_free
static unsigned dmr_watch_fix(void) { return 1; }
static bool dmr_watch_get(dmr_watch_t *w) { w->voice_bursts = bursts; return true; }
static const char *rec_dir(void) { return "."; }
static void (*job)(void *);
static bool no_task;
static int xTaskCreatePinnedToCore(void (*f)(void *), const char *n, int s, void *a, int p, void *h, int c)
{ (void)n; (void)s; (void)a; (void)p; (void)h; (void)c; if (no_task) return 0; job = f; return pdPASS; }
#include "take.inc"
static void take_free(void *p) { if (p && p == s_take) held--; free(p); }

static uint8_t data[4096];
static int say(const char *a, const char *b)
{ char x[8], y[8]; snprintf(x, 8, "%s", a); snprintf(y, 8, "%s", b ? b : ""); char *v[] = { x, y }; return p25_lr_iq_take_command(b ? 2 : 1, v); }
static void run(size_t bytes) { for (size_t n = 0; n < bytes; n += sizeof(data)) { lr2021_iq_block b = { data, sizeof(data) }; p25_lr_take_feed(&b); } }
static void write_out(void) { assert(job); void (*f)(void *) = job; job = NULL; f(NULL); }
int main(void)
{
    /* Filling with no stream: stop ends it and the memory goes back. */
    assert(!say("now", NULL) && held == 1 && s_take_state == LR_TAKE_FILLING);
    assert(!say("stop", NULL) && held == 0 && s_take_state == LR_TAKE_IDLE);

    /* With a stream the receiver gives it back, at its next block. */
    P25.lr_iq_active = true;
    assert(!say("now", NULL)); run(100000);
    assert(!say("stop", NULL) && held == 1 && s_take_state == LR_TAKE_DROP);
    assert(say("arm", NULL) == 1);
    run(sizeof(data));
    assert(held == 0 && s_take_state == LR_TAKE_IDLE);

    /* Armed, then the stream ends right after the stop. */
    assert(!say("arm", NULL)); run(100000);
    assert(!say("stop", NULL) && held == 1);
    p25_lr_take_gap();
    assert(held == 0 && s_take_state == LR_TAKE_IDLE);

    /* Two takes: voice starts each, the memory goes back after the second. */
    assert(!say("arm", "2"));
    for (int i = 0; i < 2; i++) {
        run(1200000); assert(s_take_state == LR_TAKE_ARMED);
        bursts += 5; run(100000); assert(s_take_state == LR_TAKE_FILLING);
        run(6000000); assert(s_take_state == LR_TAKE_SAVING && held == 1);
        write_out();
        assert(!strncmp(s_take_note, "saved ", 6));
    }
    assert(held == 0 && s_take_state == LR_TAKE_IDLE && s_take_left == 0);

    /* A stop during the write: the write ends, no second take. */
    assert(!say("arm", "3")); run(600000); bursts += 5; run(6100000);
    assert(s_take_state == LR_TAKE_SAVING);
    assert(!say("stop", NULL) && s_take_left == 0 && held == 1);
    write_out();
    assert(held == 0 && s_take_state == LR_TAKE_IDLE);

    /* No task for the writer, no memory for the buffer. */
    no_task = true; assert(!say("now", NULL)); run(6100000);
    assert(held == 0 && s_take_state == LR_TAKE_IDLE);
    largest = 1000; assert(say("now", NULL) == 1 && s_take_cap == 0 && held == 0);
    puts("ok");
    return 0;
}
'''


class DmrIqTake(unittest.TestCase):
    def test_states_and_memory(self):
        cc = shutil.which("gcc") or shutil.which("cc")
        self.assertTrue(cc, "no C compiler on PATH")
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            (tmp / "take.inc").write_text(SOURCE.read_text(encoding="utf-8"), encoding="utf-8")
            (tmp / "rec_state.h").write_text("", encoding="utf-8")
            (tmp / "t.c").write_text(HARNESS, encoding="utf-8")
            exe = tmp / "t.exe"
            subprocess.check_call([cc, "-std=gnu11", "-Wall", "-I", str(tmp), str(tmp / "t.c"), "-o", str(exe)])
            out = subprocess.run([str(exe)], cwd=tmp, capture_output=True, text=True)
            self.assertEqual((out.returncode, out.stdout.splitlines()[-1:]), (0, ["ok"]), out.stderr)


if __name__ == "__main__":
    unittest.main()
