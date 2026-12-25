"""App modules keep installing after many updates on the 4 MB internal storage.

Runs the production module write (ls_mod.c: room_job, make_room, write_job, write_module) on the
real SPIFFS library over a 4 MB RAM flash laid out like the board's storage partition (4 KB blocks,
256 B pages). Every module goes in, then rounds of updates rewrite six modules and TV.
SPIFFS frees deleted pages only a few blocks inside a write and gives up when crammed. The production
path must survive every round, and its cleanup must reach the partition the BSP mounted (by label:
a NULL label found nothing and every cleanup returned at once). A bench board was stuck with 1.4 MB
of files, 2.4 MB deleted, 9 KB free, and the TV module would not install."""
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

from test_audio_reinit import ROOT, body

IDF = pathlib.Path(os.environ.get('IDF_PATH') or r'C:\esp\v5.5.4\esp-idf')
SPIFFS = IDF / 'components' / 'spiffs'

SDKCONFIG = '''#define CONFIG_SPIFFS_MAX_PARTITIONS 3
#define CONFIG_SPIFFS_CACHE 1
#define CONFIG_SPIFFS_CACHE_WR 1
#define CONFIG_SPIFFS_PAGE_CHECK 1
#define CONFIG_SPIFFS_GC_MAX_RUNS 10
#define CONFIG_SPIFFS_PAGE_SIZE 256
#define CONFIG_SPIFFS_OBJ_NAME_LEN 32
#define CONFIG_SPIFFS_USE_MAGIC 1
#define CONFIG_SPIFFS_USE_MAGIC_LENGTH 1
#define CONFIG_SPIFFS_META_LENGTH 4
#define CONFIG_SPIFFS_USE_MTIME 1
'''

HARNESS = r'''
#include <inttypes.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spiffs.h"
#include "spiffs_nucleus.h"

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NOT_FINISHED 0x10C
#define BSP_LABEL "storage"
static int gc_calls, gc_unfound;
static int64_t esp_timer_get_time(void) { return 0; }

static uint8_t *flash;
#define FLASH_SIZE (4u << 20)
#include <setjmp.h>
static long writes_n, erases, cut_in = -1;     /* the power goes in the middle of the cut_in-th write or erase from now */
static jmp_buf dark;
static bool cut(void) { return cut_in >= 0 && cut_in-- == 0; }
static s32_t hal_read(spiffs *f, u32_t a, u32_t n, u8_t *d) { (void)f; memcpy(d, flash + a, n); return SPIFFS_OK; }
static s32_t hal_write(spiffs *f, u32_t a, u32_t n, u8_t *s) {
    (void)f; writes_n++;
    const bool out = cut();
    for (u32_t i = 0; i < (out ? n / 2 : n); i++) flash[a + i] &= s[i];
    if (out) longjmp(dark, 1);
    return SPIFFS_OK;
}
static s32_t hal_erase(spiffs *f, u32_t a, u32_t n) {
    (void)f; erases++;
    const bool out = cut();
    memset(flash + a, 0xff, out ? n / 2 : n);
    if (out) longjmp(dark, 1);
    return SPIFFS_OK;
}
#include "ls_spiffs_gc.c"     /* the firmware's own block picker, */
#define spiffs_api_read hal_read
#define spiffs_api_write hal_write
typedef struct { const char *label; uint32_t size; } esp_partition_t;
typedef struct { const esp_partition_t *partition; } esp_spiffs_t;
typedef int esp_partition_mmap_handle_t;
#define ESP_PARTITION_MMAP_DATA 0
static int esp_partition_mmap(const esp_partition_t *p, size_t off, size_t n, int kind, const void **at, int *h) {
    (void)p; (void)off; (void)n; (void)kind; *h = 1; *at = flash; return ESP_OK;
}
static uint8_t blob[400000];    /* the file's bytes, in PSRAM on a board */
static bool esp_ptr_in_dram(const void *p) { return (const uint8_t *)p < blob || (const uint8_t *)p >= blob + sizeof blob; }
#include "ls_spiffs_io.c"     /* and its way to the flash */
void spiffs_api_lock(struct spiffs_t *f) { (void)f; }
void spiffs_api_unlock(struct spiffs_t *f) { (void)f; }
static spiffs fs;
static u8_t work[512], fds[8 * sizeof(spiffs_fd)], cache[sizeof(spiffs_cache) + 8 * (sizeof(spiffs_cache_page) + 256)];
static int mount(void) {
    spiffs_config c = {0};
    c.hal_read_f = ls_spiffs_read; c.hal_write_f = ls_spiffs_write; c.hal_erase_f = hal_erase;
    c.phys_size = FLASH_SIZE; c.phys_erase_block = 4096; c.log_block_size = 4096; c.log_page_size = 256;
    s_swept = false;
    static const esp_partition_t part = {"storage", FLASH_SIZE};
    static esp_spiffs_t efs = {&part};
    memset(&fs, 0, sizeof fs); fs.user_data = &efs; memset(work, 0, sizeof work); memset(fds, 0, sizeof fds); memset(cache, 0, sizeof cache);
    return SPIFFS_mount(&fs, &c, work, fds, sizeof fds, cache, sizeof cache, 0);
}
static void mount_fresh(void) {
    memset(flash, 0xff, FLASH_SIZE);
    mount();
    SPIFFS_format(&fs);
    if (mount()) { printf("mount failed\n"); exit(2); }
}

/* The VFS calls ls_mod.c makes, on /spiffs. */
static const char *inner(const char *p) { return strncmp(p, "/spiffs", 7) ? p : p + 7; }
static int h_open(const char *p, int fl, int mode) {
    (void)mode;
    spiffs_flags f = SPIFFS_WRONLY | ((fl & 0x100) ? SPIFFS_CREAT : 0) | ((fl & 0x200) ? SPIFFS_TRUNC : 0) |
                     ((fl & 0x8) ? SPIFFS_APPEND : 0);
    if (fl & 0x8) f |= SPIFFS_CREAT;   /* esp_spiffs.c spiffs_mode_conv */
    spiffs_file h = SPIFFS_open(&fs, inner(p), f, 0);
    if (h < 0) { SPIFFS_clearerr(&fs); errno = ENOSPC; return -1; }
    /* esp_spiffs.c vfs_spiffs_open: every open for writing stamps the time
       (CONFIG_SPIFFS_USE_MTIME), which rewrites the file's index header. */
    u8_t meta[SPIFFS_OBJ_META_LEN] = {1, 2, 3, 4};
    if (SPIFFS_fupdate_meta(&fs, h, meta) < 0) SPIFFS_clearerr(&fs);
    return h;
}
static int h_write(int h, const void *b, size_t n) {
    s32_t r = SPIFFS_write(&fs, (spiffs_file)h, (void *)b, (s32_t)n);
    if (r < 0) { SPIFFS_clearerr(&fs); errno = ENOSPC; return -1; }
    return r;
}
static int h_close(int h) { return SPIFFS_close(&fs, (spiffs_file)h) < 0 ? -1 : 0; }
static int h_unlink(const char *p) { int r = SPIFFS_remove(&fs, inner(p)); SPIFFS_clearerr(&fs); return r < 0 ? -1 : 0; }
static int h_rename(const char *a, const char *b) { int r = SPIFFS_rename(&fs, inner(a), inner(b)); SPIFFS_clearerr(&fs); return r < 0 ? -1 : 0; }
/* esp_spiffs_by_label: the BSP mounts by label, so only that label finds it. */
static esp_err_t esp_spiffs_gc(const char *label, size_t want) {
    gc_calls++;
    if (!label || strcmp(label, BSP_LABEL)) { gc_unfound++; return 0x103; }   /* ESP_ERR_INVALID_STATE */
    int r = SPIFFS_gc(&fs, (u32_t)want);
    if (r == SPIFFS_OK) return ESP_OK;
    SPIFFS_clearerr(&fs);
    return r == SPIFFS_ERR_FULL ? ESP_ERR_NOT_FINISHED : ESP_FAIL;
}
#define open(p, fl, mode) h_open(p, fl, mode)
#define write h_write
#define close h_close
#define unlink h_unlink
#define rename h_rename
#undef O_WRONLY
#undef O_CREAT
#undef O_TRUNC
#undef O_APPEND
#define O_WRONLY 0x1
#define O_APPEND 0x8
#define O_CREAT 0x100
#define O_TRUNC 0x200

typedef esp_err_t (*job_fn)(void *);
static esp_err_t ls_nvs_run(job_fn fn, void *ctx, int timeout) { (void)timeout; return fn(ctx); }

/* TV first, then the 34 others, as they were built on 12-24: 3.1 MB. 3.6.0 had 27 of 2.3 MB. */
static const uint32_t SIZES[] = {290096, 330828, 309060, 230180, 220964, 133880, 132244, 131884, 130116, 114488,
                                 93264, 84940, 76368, 73584, 69904, 57964, 57608, 55204, 51560, 50364,
                                 49796, 47104, 41284, 35108, 32112, 32068, 31928, 31296, 23328, 22796,
                                 21280, 15592, 13436, 13224, 12084};
#define NMODS ((int)(sizeof SIZES / sizeof SIZES[0]))
static struct { char id[16]; uint32_t size; } LS_MODS[NMODS];

@DEFINES@
static void stamp_drop(void) {}
static bool write_card(int m, const uint8_t *d, uint32_t n) { (void)m; (void)d; (void)n; return false; }
@FILE_JOB@
@PATH_OF@
@WRITE_JOB@
@ROOM_JOB@
@MAKE_ROOM@
@WRITE_MODULE@

static bool write_plain(int m, uint8_t *data, uint32_t size) {
    file_job j = {.mod = m, .data = data, .size = size};
    bool more = true;
    while (more)
        more = ls_nvs_run(write_job, &j, 0) == ESP_OK && j.ok && j.off < j.size;
    return j.ok && j.off == j.size;
}

static uint32_t seed = 7;
static uint32_t next(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

/* Returns the round a write failed in, or -1 when every round went in. */
static int churn(bool production, int rounds) {
    static uint8_t data[400000];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (uint8_t)next();
    mount_fresh();
    for (int m = 0; m < NMODS; m++)
        if (!(production ? write_module : write_plain)(m, data, SIZES[m])) return 0;
    for (int r = 1; r <= rounds; r++) {
        for (int k = 0; k < 6; k++) {
            const int m = 1 + (int)(next() % (NMODS - 1));
            data[next() % SIZES[m]] ^= 1;
            if (!(production ? write_module : write_plain)(m, data, SIZES[m])) return r;
        }
        if (!(production ? write_module : write_plain)(0, data, SIZES[0])) return r;
    }
    /* Every module is there, whole. */
    for (int m = 0; m < NMODS; m++) {
        spiffs_stat st;
        char p[64];
        snprintf(p, sizeof p, "/apps/%s.lsm", LS_MODS[m].id);
        if (SPIFFS_stat(&fs, p, &st) || st.size != SIZES[m]) { printf("%s missing after the rounds\n", p); return 9999; }
    }
    return -1;
}

/* As 3.6.0 wrote: 8 KB a step, 4 KB a call, which leaves old index pages all through the file. */
static bool write_old(int m, uint8_t *data, uint32_t size) {
    char p[64], q[64];
    path_of(p, sizeof p, MOD_DIR_INTERNAL, m, ""); path_of(q, sizeof q, MOD_DIR_INTERNAL, m, ".p");
    unlink(p); unlink(q);
    for (uint32_t off = 0; off < size;) {
        const int h = open(q, off ? O_WRONLY | O_APPEND : O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (h < 0) return false;
        for (int k = 0; k < 2 && off < size; k++) {
            const uint32_t n = size - off > 4096 ? 4096 : size - off;
            if (write(h, data + off, n) != (int)n) { close(h); return false; }
            off += n;
        }
        close(h);
    }
    return rename(q, p) == 0;
}
static bool whole(int m) {      /* the file holds what blob_of(m) made */
    static uint8_t got[400000];
    char p[64]; path_of(p, sizeof p, "/apps", m, "");
    spiffs_file h = SPIFFS_open(&fs, p, SPIFFS_RDONLY, 0);
    if (h < 0) { SPIFFS_clearerr(&fs); return false; }
    const s32_t n = SPIFFS_read(&fs, h, got, sizeof got);
    SPIFFS_clearerr(&fs); SPIFFS_close(&fs, h);
    for (uint32_t i = 0; i < SIZES[m]; i++) if (n != (s32_t)SIZES[m] || got[i] != (uint8_t)(i * 31 + m)) return false;
    return true;
}
static uint8_t *blob_of(int m) { for (uint32_t i = 0; i < SIZES[m]; i++) blob[i] = (uint8_t)(i * 31 + m); return blob; }
/* free_blocks as the flash has it: the count SPIFFS keeps must agree. */
static int really_free(void) {
    int n = 0;
    for (u32_t b = 0; b < FLASH_SIZE / 4096; b++) n += flash[b * 4096] == 0xff && flash[b * 4096 + 1] == 0xff;
    return n;
}
static void old_board(int rounds) {
    mount_fresh();
    for (int m = 0; m < NMODS; m++) write_old(m, blob_of(m), SIZES[m]);
    for (int r = 0; r < rounds; r++) { const int m = 1 + (int)(next() % (NMODS - 1)); write_old(m, blob_of(m), SIZES[m]); }
}
static void fill_to(int left) {     /* other files, until LEFT bytes are left */
    static uint8_t x[16000];
    u32_t t, u;
    for (int f = 0; f < 900; f++) {
        char p[32]; snprintf(p, sizeof p, "/spiffs/x%03d", f);
        SPIFFS_info(&fs, &t, &u);
        const int room = (int)(t - u) - left - 1000;
        if (room < 1000) break;
        const int h = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0666), n = room < 16000 ? room : 16000;
        const bool ok = write(h, x, n) == n;
        close(h);
        if (!ok) { printf("fill stopped\n"); break; }
    }
}
static void one(const char *what, int m) {
    const long e0 = erases, w0 = writes_n;
    const bool ok = write_module(m, blob_of(m), SIZES[m]);
    printf("%s ok %d whole %d erases %ld writes %ld count %d real %d\n", what, ok, whole(m), erases - e0, writes_n - w0,
           (int)fs.free_blocks, really_free());
}
static void dark_test(int cuts) {
    old_board(60);
    int bad = 0, lost = 0, cut_n = 0;
    long page0 = fs.stats_p_allocated, worst = 0;
    for (int k = 0; k < cuts; k++) {
        const int m = (int)(next() % NMODS);
        cut_in = next() % 4000;
        if (!setjmp(dark)) { if (!write_module(m, blob_of(m), SIZES[m])) bad++; }
        else cut_n++;
        cut_in = -1;
        if (mount()) { printf("mount failed after cut %d\n", k); return; }
        for (int i = 0; i < NMODS; i++) if (i != m && !whole(i)) { lost++; write_module(i, blob_of(i), SIZES[i]); }
        if (!write_module(m, blob_of(m), SIZES[m]) || !whole(m)) bad++;
        const long more = (long)fs.stats_p_allocated - page0;
        if (more > worst) worst = more;
    }
    printf("dark cuts %d bad %d lost %d pages leaked %ld\n", cut_n, bad, lost, worst);
}

int main(int argc, char **argv) {
    flash = malloc(FLASH_SIZE);
    for (int m = 0; m < NMODS; m++) {
        snprintf(LS_MODS[m].id, sizeof LS_MODS[m].id, m ? "m%02d" : "tv", m);
        LS_MODS[m].size = SIZES[m];
    }
    const int arg = argc > 2 ? atoi(argv[2]) : 300;
    if (!strcmp(argv[1], "fresh")) { mount_fresh(); one("fresh", 0); one("again", 0); }
    else if (!strcmp(argv[1], "old")) {
        old_board(200);
        for (int m = 0; m < 6; m++) one("old", m);
        for (int m = 0; m < 6; m++) one("next", m);
    } else if (!strcmp(argv[1], "tight")) {     /* every app new, then ARG bytes more than TV needs are left */
        old_board(60);
        for (int m = 0; m < NMODS; m++) write_module(m, blob_of(m), SIZES[m]);
        unlink("/spiffs/apps/tv.lsm");
        fill_to((int)SIZES[0] + arg);
        for (int k = 0; k < 6; k++) one("tight", 0);
        for (int m = 1; m < NMODS; m++) if (!whole(m)) printf("%d is damaged\n", m);
    } else if (!strcmp(argv[1], "dark")) dark_test(arg);
    else {
        const int r = churn(argv[1][0] == 'p', arg);
        printf("gc %d unfound %d erases %ld\n%d\n", gc_calls, gc_unfound, erases, r);
    }
    return 0;
}
'''


def lift(source, pattern):
    m = re.search(pattern, source, re.S)
    if not m:
        raise AssertionError('not found in ls_mod.c: ' + pattern)
    return m.group(0)


def build(path, source, exe, ours=True):
    """The SDK's SPIFFS with the firmware's own block picker (cmake/ls_spiffs_tune.cmake)."""
    flags = ['-std=gnu11', '-O1', '-w', '-I', str(path / 'stub'), '-I', str(SPIFFS / 'include'),
             '-I', str(SPIFFS / 'spiffs' / 'src'), '-I', str(ROOT / 'cmake')]
    done, objects = None, []
    for c in [source] + sorted((SPIFFS / 'spiffs' / 'src').glob('spiffs_*.c')):
        name = ['-Dspiffs_gc_check=ls_spiffs_gc_check'] if ours and c.stem in ('spiffs_nucleus', 'spiffs_hydrogen') else []
        objects.append(str(path / (pathlib.Path(c).stem + '.o')))
        done = subprocess.run([shutil.which('gcc'), *flags, *name, '-c', str(c), '-o', objects[-1]],
                              capture_output=True, text=True)
        if done.returncode:
            return done
    return subprocess.run([shutil.which('gcc'), *objects, '-o', exe], capture_output=True, text=True)


class ModRoomTest(unittest.TestCase):
    exe = None

    @classmethod
    def setUpClass(cls):
        if not (SPIFFS / 'spiffs' / 'src' / 'spiffs_gc.c').exists():
            raise unittest.SkipTest('no ESP-IDF SPIFFS sources at %s' % SPIFFS)
        src = (ROOT / 'components/apps/tui/ls_mod.c').read_text(encoding='utf-8')
        bsp = (ROOT / 'components/esp32_p4_wifi6_touch_lcd_4b/esp32_p4_wifi6_touch_lcd_4b.c').read_text(encoding='utf-8')
        if '.partition_label = CONFIG_BSP_SPIFFS_PARTITION_LABEL' not in bsp:
            raise AssertionError('the BSP no longer mounts the storage by label: check MOD_SPIFFS_LABEL in ls_mod.c')
        defines = '\n'.join([
            '#define CONFIG_BSP_SPIFFS_PARTITION_LABEL "storage"',
            lift(src, r'#ifdef CONFIG_BSP_SPIFFS_PARTITION_LABEL.*?#endif'),
            '#define MOD_DIR_INTERNAL "/spiffs/apps"',
            lift(src, r'#define MOD_WRITE_STEP [^\n]+'),
            lift(src, r'#define MOD_ROOM_SPARE [^\n]+'),
            lift(src, r'#define MOD_ROOM_STEP [^\n]+'),
        ])
        c = (HARNESS.replace('@DEFINES@', defines)
             .replace('@FILE_JOB@', lift(src, r'typedef struct \{\s*int mod;.*?\} file_job;'))
             .replace('@PATH_OF@', body(src, 'static void path_of('))
             .replace('@WRITE_JOB@', body(src, 'static esp_err_t write_job('))
             .replace('@ROOM_JOB@', body(src, 'static esp_err_t room_job('))
             .replace('@MAKE_ROOM@', body(src, 'static void make_room('))
             .replace('@WRITE_MODULE@', body(src, 'static bool write_module(')))
        cls.tmp = tempfile.TemporaryDirectory()
        path = pathlib.Path(cls.tmp.name)
        (path / 'stub').mkdir()
        (path / 'stub' / 'sdkconfig.h').write_text(SDKCONFIG)
        (path / 'stub' / 'esp_log.h').write_text('#pragma once\n#define ESP_LOGD(...)\n#define ESP_LOGW(...) ((void)0)\n#define ESP_LOGE(...)\n')
        (path / 'stub' / 'esp_assert.h').write_text('#pragma once\n#define ESP_STATIC_ASSERT _Static_assert\n')
        for name in ('esp_memory_utils.h', 'esp_partition.h', 'spiffs_api.h'):
            (path / 'stub' / name).write_text('')
        (path / 'test.c').write_text(c)
        cls.exe = str(path / 'test.exe')
        built = build(path, path / 'test.c', cls.exe)
        if built.returncode:
            raise AssertionError('the harness does not compile:\n' + built.stderr[-4000:])

    @classmethod
    def tearDownClass(cls):
        if cls.exe:
            cls.tmp.cleanup()

    def run_churn(self, mode, rounds):
        out = subprocess.run([self.exe, mode, str(rounds)], capture_output=True, text=True, timeout=600)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        m = re.search(r'gc (\d+) unfound (\d+) erases (\d+)\s+(-?\d+)', out.stdout)
        self.assertIsNotNone(m, out.stdout)
        return int(m.group(1)), int(m.group(2)), int(m.group(4)), int(m.group(3))

    def rows(self, *mode):
        out = subprocess.run([self.exe, *map(str, mode)], capture_output=True, text=True, timeout=600).stdout
        self.assertNotIn('damaged', out)
        got = [tuple(map(int, r)) for r in re.findall(
            r'ok (\d) whole (\d) erases (\d+) writes \d+ count (\d+) real (\d+)', out)]
        self.assertTrue(got, out)
        for ok, whole, _, count, real in got:
            self.assertEqual(ok, whole, out)
            # 12-23: blocks that were free already were cleaned and counted again: 3888 free of 1024
            self.assertEqual(count, real, 'SPIFFS counts free blocks that are not there: ' + out)
        return [(ok, erases) for ok, _, erases, _, _ in got]

    def test_modules_keep_installing(self):
        calls, unfound, failed, erases = self.run_churn('production', 300)
        self.assertEqual(failed, -1, 'a module install failed in update round %d' % failed)
        # esp_spiffs_gc(NULL, ...) finds no partition (the BSP mounts by label): the cleanup
        # returned at once 200 times and the TV module still did not fit on the bench board.
        self.assertGreater(calls, 0, 'the module write never asks SPIFFS to make room')
        self.assertEqual(unfound, 0, 'the room cleanup names no partition SPIFFS can find (label)')
        # One erase for each 4 KB written, about 206 a round: no wear beyond the data's own.
        self.assertLess(erases, 300 * 230)

    def test_a_fresh_storage(self):
        self.assertEqual(self.rows('fresh'), [(1, 0), (1, 0)])

    def test_a_board_that_took_many_updates(self):
        """The SDK's choice cleaned 751 blocks for one app on a bench board's storage (12-23)."""
        rows = self.rows('old')
        self.assertTrue(all(ok for ok, _ in rows), rows)
        self.assertLess(max(e for _, e in rows), 130, rows)

    def test_a_nearly_full_storage(self):
        """100 KB over is room enough; what cannot fit is refused after a few seconds, not 4000 erases."""
        self.assertTrue(all(ok for ok, _ in self.rows('tight', 100000)))
        for over in (60000, 20000, -20000):
            rows = self.rows('tight', over)
            self.assertLess(max(e for _, e in rows), 300, rows)
        self.assertFalse(any(ok for ok, _ in rows), rows)

    def test_the_power_goes_half_way(self):
        """A write or an erase cut in the middle, then a start: every other app is whole, the one being
        written goes in, and nothing stays behind. 400 rounds; the SDK's own choice was full after 50."""
        out = subprocess.run([self.exe, 'dark', '400'], capture_output=True, text=True, timeout=600).stdout
        m = re.search(r'dark cuts (\d+) bad (\d+) lost (\d+) pages leaked (\d+)', out)
        self.assertIsNotNone(m, out)
        cuts, bad, lost, leaked = map(int, m.groups())
        self.assertGreater(cuts, 100)
        self.assertEqual((bad, lost), (0, 0), out)
        self.assertLess(leaked, 40, out)


if __name__ == '__main__':
    unittest.main()
