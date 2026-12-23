"""App modules keep installing after many updates on the 4 MB internal storage.

Runs the production module write (ls_mod.c: room_job, make_room, write_job, write_module) on the
real SPIFFS library over a 4 MB RAM flash laid out like the board's storage partition (4 KB blocks,
256 B pages). Every module of 3.6.0 goes in, then rounds of updates rewrite six modules and TV.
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
#define ESP_LOGW(tag, ...) ((void)0)
static int64_t esp_timer_get_time(void) { return 0; }

static uint8_t *flash;
#define FLASH_SIZE (4u << 20)
static s32_t hal_read(spiffs *f, u32_t a, u32_t n, u8_t *d) { (void)f; memcpy(d, flash + a, n); return SPIFFS_OK; }
static s32_t hal_write(spiffs *f, u32_t a, u32_t n, u8_t *s) { (void)f; for (u32_t i = 0; i < n; i++) flash[a + i] &= s[i]; return SPIFFS_OK; }
static s32_t hal_erase(spiffs *f, u32_t a, u32_t n) { (void)f; memset(flash + a, 0xff, n); return SPIFFS_OK; }
void spiffs_api_lock(struct spiffs_t *f) { (void)f; }
void spiffs_api_unlock(struct spiffs_t *f) { (void)f; }
static spiffs fs;
static u8_t work[512], fds[8 * sizeof(spiffs_fd)], cache[sizeof(spiffs_cache) + 8 * (sizeof(spiffs_cache_page) + 256)];
static void mount_fresh(void) {
    spiffs_config c = {0};
    c.hal_read_f = hal_read; c.hal_write_f = hal_write; c.hal_erase_f = hal_erase;
    c.phys_size = FLASH_SIZE; c.phys_erase_block = 4096; c.log_block_size = 4096; c.log_page_size = 256;
    memset(flash, 0xff, FLASH_SIZE);
    SPIFFS_mount(&fs, &c, work, fds, sizeof fds, cache, sizeof cache, 0);
    SPIFFS_format(&fs);
    if (SPIFFS_mount(&fs, &c, work, fds, sizeof fds, cache, sizeof cache, 0)) { printf("mount failed\n"); exit(2); }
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

static const uint32_t SIZES[] = {285540, 330824, 223396, 176192, 165776, 128780, 116344, 113428, 88328, 76264,
                                 69504, 50364, 49768, 46404, 43596, 36580, 34328, 31056, 30336, 26900, 26568,
                                 24072, 19748, 19372, 18044, 13220, 12080};
#define NMODS ((int)(sizeof SIZES / sizeof SIZES[0]))
static struct { char id[16]; uint32_t size; } LS_MODS[NMODS];

@DEFINES@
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

int main(int argc, char **argv) {
    flash = malloc(FLASH_SIZE);
    for (int m = 0; m < NMODS; m++) {
        snprintf(LS_MODS[m].id, sizeof LS_MODS[m].id, m ? "m%02d" : "tv", m);
        LS_MODS[m].size = SIZES[m];
    }
    const int rounds = argc > 2 ? atoi(argv[2]) : 300;
    const int r = churn(argv[1][0] == 'p', rounds);
    printf("gc %d unfound %d\n%d\n", gc_calls, gc_unfound, r);
    return 0;
}
'''


def lift(source, pattern):
    m = re.search(pattern, source, re.S)
    if not m:
        raise AssertionError('not found in ls_mod.c: ' + pattern)
    return m.group(0)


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
        (path / 'stub' / 'esp_log.h').write_text('#pragma once\n#define ESP_LOGD(...)\n#define ESP_LOGE(...)\n')
        (path / 'stub' / 'esp_assert.h').write_text('#pragma once\n#define ESP_STATIC_ASSERT _Static_assert\n')
        (path / 'test.c').write_text(c)
        lib = sorted(str(p) for p in (SPIFFS / 'spiffs' / 'src').glob('spiffs_*.c'))
        built = subprocess.run([shutil.which('gcc'), '-std=gnu11', '-O1', '-w', '-I', str(path / 'stub'),
                                '-I', str(SPIFFS / 'include'), '-I', str(SPIFFS / 'spiffs' / 'src'),
                                # the weights the firmware builds SPIFFS with (cmake/ls_spiffs_tune.cmake)
                                '-include', str(ROOT / 'components/lakeshark/board/ls_spiffs_tune.h'),
                                str(path / 'test.c'), *lib, '-o', str(path / 'test.exe')],
                               capture_output=True, text=True)
        if built.returncode:
            raise AssertionError('the harness does not compile:\n' + built.stderr[-4000:])
        cls.exe = str(path / 'test.exe')

    @classmethod
    def tearDownClass(cls):
        if cls.exe:
            cls.tmp.cleanup()

    def run_churn(self, mode, rounds):
        out = subprocess.run([self.exe, mode, str(rounds)], capture_output=True, text=True, timeout=600)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        m = re.search(r'gc (\d+) unfound (\d+)\s+(-?\d+)', out.stdout)
        self.assertIsNotNone(m, out.stdout)
        return int(m.group(1)), int(m.group(2)), int(m.group(3))

    def test_modules_keep_installing(self):
        calls, unfound, failed = self.run_churn('production', 300)
        self.assertEqual(failed, -1, 'a module install failed in update round %d' % failed)
        # esp_spiffs_gc(NULL, ...) finds no partition (the BSP mounts by label): the cleanup
        # returned at once 200 times and the TV module still did not fit on the bench board.
        self.assertGreater(calls, 0, 'the module write never asks SPIFFS to make room')
        self.assertEqual(unfound, 0, 'the room cleanup names no partition SPIFFS can find (label)')


if __name__ == '__main__':
    unittest.main()
