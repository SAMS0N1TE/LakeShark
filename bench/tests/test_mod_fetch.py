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
    /* A busy radio or no network is not the server's fault: a minute, not up to an hour. */
    mods[0].fails = 0;
    ends(M_ABSENT, LS_FETCH_BUSY);
    CHECK(mods[0].fetched_bad && !mods[0].fails && mods[0].next_try_ms == 61000);
    write_ok = false;
    ends(M_ABSENT, LS_FETCH_OK);
    CHECK(mods[0].state == M_ABSENT && mods[0].fetched_bad && mods[0].why[0]);
    ends(M_ABSENT, LS_FETCH_CANCELLED);
    CHECK(mods[0].state == M_ABSENT && !mods[0].fetched_bad && !mods[0].fails);
    return 0;
}
'''


ORDER = r'''
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MOD_RETRY_MS 60000u
#define LS_MOD_COUNT 6
#define LS_MOD_SCREEN_COUNT 5
enum { M_UNKNOWN, M_STORED, M_ABSENT };
typedef struct { const char *name; } ls_tui_screen_t;
typedef struct { const char *id; const ls_tui_screen_t *screen; } ls_app_t;
static ls_tui_screen_t scr[5];
/* module 0 has two apps, 5 none */
static const struct { const ls_tui_screen_t *proxy; int mod; } LS_MOD_SCREENS[] = {
    {&scr[0], 0}, {&scr[1], 0}, {&scr[2], 2}, {&scr[3], 3}, {&scr[4], 4}};
static const ls_app_t apps[] = {{"notes", &scr[0]}, {"adsb", &scr[1]}, {"gps", &scr[2]}, {"tv", &scr[3]}, {"mytool", &scr[4]}};
static int ls_app_count(void) { return 5; }
static const ls_app_t *ls_app_at(int i) { return &apps[i]; }
const char LS_HL_DEFAULT_TEXT[] = "= RADIO|Listen\n fm\n adsb\n tv\n= FIELD|x\n compass_gps\n gps\n notes\n";
static struct { uint8_t state; bool fetching; uint32_t next_try_ms; } mods[LS_MOD_COUNT];
static struct { void (*ui)(void); } ls_rt_hook;
static uint32_t clock_ms;
static int s_stamp, probes, big = -1, asked[8], n;
static bool online = true;
static uint32_t now_ms(void) { return clock_ms; }
static void preload_poll(uint32_t t) { (void)t; }
static void trim_poll(uint32_t t) { (void)t; }
static void ls_picker_forget(void) {}
static void ls_opt_forget(void) {}
static void ls_rsel_let_go(void) {}
static void probe_start(void) { probes++; }
static bool ls_fetch_online(void) { return online; }
static bool fetch(int m, bool user) {
    if (user || !online || m == big) return false;
    asked[n++] = m;
    return mods[m].fetching = true;
}
@CODE@
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static void second(void) { clock_ms += 1000; ls_mod_poll(); }
static void all_missing(void) {
    memset(mods, 0, sizeof mods);
    for (int m = 0; m < LS_MOD_COUNT; m++) mods[m].state = M_ABSENT;
    n = 0;
}
int main(void) {
    /* Nothing is fetched while it is unknown what is there. */
    all_missing(); mods[4].state = M_UNKNOWN;
    second(); CHECK(!n && probes);
    /* One at a time, HOME's order, the next one the second after the last came in. */
    all_missing();
    for (int k = 0; k < LS_MOD_COUNT; k++) {
        second(); second(); CHECK(n == k + 1);
        mods[asked[k]].fetching = false; mods[asked[k]].state = M_STORED;
    }
    CHECK(asked[0] == 0 && asked[1] == 3 && asked[2] == 2);     /* adsb (with notes), tv, gps; then no app, or not on HOME */
    second(); CHECK(n == LS_MOD_COUNT);
    /* One there is no memory for does not hold up the rest. */
    all_missing(); big = 0;
    second(); second(); CHECK(n == 1 && asked[0] == 3);
    /* No network: none loses its place. */
    all_missing(); big = -1; online = false;
    for (int k = 0; k < 5; k++) second();
    CHECK(!n); online = true;
    second(); CHECK(n == 1 && asked[0] == 0);
    return 0;
}
'''


CARD = r'''
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
#else
#define O_BINARY 0
#endif
#define MOD_DIR_CARD "card_apps"
#define ESP_LOGW(...) ((void)0)
static struct { char id[8]; } LS_MODS[1] = {{"tv"}};
static int full;            /* a write past this many bytes finds the card full */
static int t_open(const char *p, int f, int m) { return open(p, f | O_BINARY, m); }
static int t_write(int fd, const void *b, unsigned n)
{
    const long at = lseek(fd, 0, SEEK_CUR);
    return full && at + (long)n > full ? -1 : (int)write(fd, b, n);
}
#define open t_open
#define write t_write
@PATH_OF@
@WRITE_CARD@
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\\n", __LINE__, #x); exit(1); } } while (0)
static uint8_t a[50000], b[50001];
static long size(const char *p) { struct stat s; return stat(p, &s) ? -1 : (long)s.st_size; }
int main(void) {
    for (int i = 0; i < 50000; i++) a[i] = (uint8_t)(i * 7 ^ i >> 8);
    CHECK(write_card(0, a, 30000) && size("card_apps/tv.lsm") == 30000);
    CHECK(write_card(0, a, 50000) && size("card_apps/tv.lsm") == 50000 && size("card_apps/tv.lsm.p") < 0);
    FILE *f = fopen("card_apps/tv.lsm", "rb");
    CHECK(fread(b, 1, sizeof b, f) == 50000 && !memcmp(a, b, 50000));
    fclose(f);
    full = 20000;           /* the older copy stays when the new one does not fit */
    CHECK(!write_card(0, a, 40000) && size("card_apps/tv.lsm") == 50000 && size("card_apps/tv.lsm.p") < 0);
    remove("card_apps/tv.lsm"); rmdir("card_apps");
    return 0;
}
'''


RETIRE = r'''
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
#endif
typedef int esp_err_t;
#define ESP_OK 0
#define MOD_DIR_INTERNAL "retire_apps"
#define LS_MOD_COUNT 2
static struct { char id[8]; } LS_MODS[2] = {{"tv"}, {"gps"}};
@RETIRE@
static bool there(const char *n) { char p[80]; struct stat s; snprintf(p, sizeof p, MOD_DIR_INTERNAL "/%s", n); return !stat(p, &s); }
int main(void) {
    static const char *const KEEP[] = {"tv.lsm", "gps.lsm", "gps.on", "modules.ok", "mine.lap", "old.on"};
    static const char *const GO[] = {"t.lsm", "tvx.lsm", "gone.lsm", "gone.lsm.p"};
    mkdir(MOD_DIR_INTERNAL, 0777);
    for (int i = 0; i < 10; i++) {
        char p[80];
        snprintf(p, sizeof p, MOD_DIR_INTERNAL "/%s", i < 6 ? KEEP[i] : GO[i - 6]);
        fclose(fopen(p, "wb"));
    }
    retire_job(NULL);
    int bad = 0;
    for (int i = 0; i < 6; i++) if (!there(KEEP[i])) { printf("%s was deleted\\n", KEEP[i]); bad = 1; }
    for (int i = 0; i < 4; i++) if (there(GO[i])) { printf("%s is still there\\n", GO[i]); bad = 1; }
    for (int i = 0; i < 6; i++) { char p[80]; snprintf(p, sizeof p, MOD_DIR_INTERNAL "/%s", KEEP[i]); remove(p); }
    rmdir(MOD_DIR_INTERNAL);
    return bad;
}
'''


class ModFetchTest(unittest.TestCase):
    def test_late_download_leaves_a_stored_module_alone(self):
        source = (ROOT / 'components/apps/tui/ls_mod.c').read_text(encoding='utf-8')
        run_c(HARNESS.replace('@FETCH_DONE@', body(source, 'static void fetch_done(')))


    def test_missing_ones_come_in_the_order_of_home(self):
        source = (ROOT / 'components/apps/tui/ls_mod.c').read_text(encoding='utf-8')
        run_c(ORDER.replace('@CODE@', '\n'.join(body(source, f) for f in (
            'static int home_place(', 'static int fetch_next(', 'void ls_mod_poll('))))

    def test_only_files_of_unknown_apps_are_deleted(self):
        source = (ROOT / 'components/apps/tui/ls_mod.c').read_text(encoding='utf-8')
        run_c(RETIRE.replace('@RETIRE@', body(source, 'static esp_err_t retire_job(')))

    def test_a_full_storage_puts_the_app_on_the_card(self):
        """What a load would read back: the whole file under its name, over an older one, no part left."""
        source = (ROOT / 'components/apps/tui/ls_mod.c').read_text(encoding='utf-8')
        run_c(CARD.replace('@PATH_OF@', body(source, 'static void path_of('))
              .replace('@WRITE_CARD@', body(source, 'static bool write_card(')))


if __name__ == '__main__':
    unittest.main()
