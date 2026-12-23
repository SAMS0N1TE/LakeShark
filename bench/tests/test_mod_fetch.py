"""A download that ends late never undoes a module that got there another way.

Runs the production fetch_done (ls_mod.c). A module the storage does not hold is fetched in the
background, which can take minutes on a poor network. `mod put` over USB may store the same module
meanwhile and its app may already be open. The end of the download set the module to missing when it
failed, and back to stored under a running app when it did not."""
import unittest

from test_audio_reinit import ROOT, body, run_c

HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { LS_FETCH_OK, LS_FETCH_CANCELLED, LS_FETCH_NO_NET, LS_FETCH_HTTP, LS_FETCH_BUSY, LS_FETCH_FAILED } ls_fetch_result_t;
#define MOD_RETRY_MS 60000u
enum { M_UNKNOWN, M_STORED, M_ABSENT, M_LOADED, M_FAILED, M_LINKED };
static struct { uint32_t size; } LS_MODS[1] = {{4}};
static struct {
    uint8_t state;
    bool fetching, fetched_bad, bg;
    uint8_t fails;
    uint32_t next_try_ms;
    char *fetch_buf;
    char why[48];
} mods[1];
static int writes, frees;
static bool write_ok = true;
static uint32_t now_ms(void) { return 1000; }
static void heap_caps_free(void *p) { frees++; free(p); }
static bool write_module(int m, uint8_t *data, uint32_t size) { (void)m; (void)data; (void)size; writes++; return write_ok; }
@FETCH_DONE@

static void ends(uint8_t state, ls_fetch_result_t result) {
    memset(mods, 0, sizeof mods);
    writes = frees = 0;
    mods[0].state = state;
    mods[0].fetching = mods[0].bg = true;
    mods[0].fetch_buf = malloc(5);
    fetch_done(1, result, (void *)0);
    if (mods[0].fetching || mods[0].fetch_buf || frees != 1) { printf("the download is not closed\n"); exit(1); }
}
#define CHECK(x) do { if (!(x)) { printf("line %d: %s (state %d)\n", __LINE__, #x, mods[0].state); exit(1); } } while (0)

int main(void) {
    /* Put there by hand, linked or running while the download ran. */
    const uint8_t there[] = {M_STORED, M_LINKED, M_LOADED};
    const ls_fetch_result_t bad[] = {LS_FETCH_NO_NET, LS_FETCH_HTTP, LS_FETCH_BUSY, LS_FETCH_FAILED, LS_FETCH_OK};
    for (unsigned s = 0; s < 3; s++)
        for (unsigned r = 0; r < 5; r++) {
            ends(there[s], bad[r]);
            CHECK(mods[0].state == there[s]);
            CHECK(!writes);                     /* its file may be in use */
            CHECK(!mods[0].fetched_bad && !mods[0].fails && !mods[0].why[0]);
        }
    /* Still missing: as before. */
    ends(M_ABSENT, LS_FETCH_FAILED);
    CHECK(mods[0].state == M_ABSENT && mods[0].fetched_bad && mods[0].fails == 1 && mods[0].why[0]);
    CHECK(mods[0].next_try_ms == 61000 && !writes);
    ends(M_ABSENT, LS_FETCH_OK);
    CHECK(mods[0].state == M_STORED && !mods[0].fetched_bad && !mods[0].fails && writes == 1);
    write_ok = false;
    ends(M_ABSENT, LS_FETCH_OK);
    CHECK(mods[0].state == M_ABSENT && mods[0].fetched_bad && mods[0].why[0]);
    ends(M_ABSENT, LS_FETCH_CANCELLED);
    CHECK(mods[0].state == M_ABSENT && !mods[0].fetched_bad && !mods[0].fails);
    return 0;
}
'''


class ModFetchTest(unittest.TestCase):
    def test_late_download_leaves_a_stored_module_alone(self):
        source = (ROOT / 'components/apps/tui/ls_mod.c').read_text(encoding='utf-8')
        run_c(HARNESS.replace('@FETCH_DONE@', body(source, 'static void fetch_done(')))


if __name__ == '__main__':
    unittest.main()
