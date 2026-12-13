/* SPDX-License-Identifier: GPL-3.0-only
 * Exercise the registered app callbacks on a deterministic node clock. */
#include "napp.h"
#include "pg_lr.h"
#include "pg_view.h"
#include "pocsag_gen.h"
#include <assert.h>

int napp_main(int argc, char **argv);
static const napp_t *app;
static uint32_t now;
static unsigned starts, reads, baud, saved, emitted;
static int lock_depth;
static bool inv, stopping;
static char line_buf[241];
static uint32_t capcode;

void napp_register(const napp_t *a) { app = a; }
void *napp_alloc(size_t n) { return calloc(1, n); }
void *napp_mutex_new(void) { return &lock_depth; }
void napp_mutex_take(void *m) { assert(m == &lock_depth && lock_depth++ == 0); }
void napp_mutex_give(void *m) { assert(m == &lock_depth && --lock_depth == 0); }
void napp_mutex_free(void *m) { assert(m == &lock_depth && lock_depth == 0); }
uint32_t napp_ms(void) { return now; }
bool napp_utc(napp_time_t *t) { t->hour=12; t->min=34; t->sec=56; return now >= 1000; }
bool napp_prefs_load(void *p, unsigned n) { (void)p; (void)n; return false; }
void napp_prefs_save(const void *p, unsigned n) { assert(p && n == 8); saved++; }
static bool running;
int napp_radio_start(void) { starts++; running = true; return 0; }
void napp_radio_stop(void) { stopping = true; running = false; }
bool napp_radio_running(void) { return running; }
/* the UI is drawn on the PC by ui_host/app_render.py; here only its entry points */
static unsigned drawn;
volatile bool pg_animating;
void pgui_open(void) {}
void pgui_close(void) {}
void pgui_draw(uint32_t t) { (void)t; drawn++; }
bool pgui_key(int k, uint32_t t) { (void)k; (void)t; return false; }
void job_band(bool sub) { assert(sub); }
void job_frame(unsigned ms) { assert(ms <= 30); }
void clear(void) {}
int text(int x, int y, const char *s, bool inverse)
{ (void)x; (void)y; (void)inverse; assert(s); return 0; }
void node_emit(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line_buf, sizeof(line_buf), fmt, ap);
    va_end(ap);
    assert(n > 0 && (size_t)n < sizeof(line_buf) && !strchr(line_buf, '\n'));
    emitted++;
}

int pg_lr_open(uint32_t hz, unsigned b, bool i)
{ assert(hz == 152600000); baud = b; inv = i; reads = 0; return 0; }
int pg_lr_rssi(int *r) { *r = -835; return 0; }
int pg_lr_close(void) { return 0; }
int pg_lr_read(uint8_t buf[PG_READ_MAX], bool *gap)
{
    uint8_t bits[BITS_GEN_MAX];
    pocsag_build_bits(capcode, 3, "SESSION", 0, bits, sizeof(bits));
    memset(buf, 0, 68);
    for (int j = 0; j < 68*8; j++) buf[j/8] |= (bits[j] ^ inv) << (7-j%8);
    *gap = false;
    reads++;
    return 68;
}
void napp_sleep_ms(uint32_t ms)
{
    assert(ms <= 100 && PV.state == PG_SYNCED && reads == 1);
    stopping = true;
    now += ms;
}

static void listen(uint32_t cap)
{
    capcode = cap;
    stopping = false;
    unsigned before = emitted;
    app->radio(&stopping);
    running = false;   /* the job is over */
    assert(stopping && PV.state == PG_IDLE && emitted == before+1);
}

int main(void)
{
    assert(napp_main(0, NULL) == 0 && app && app->api == NAPP_API);
    assert(PV.hz == 152600000 && PV.baud == 1200 && PV.inv && !PV.text);
    /* settings are applied and saved before the job starts */
    assert(app->cmd(4, (char *[]){"start","152.600","512","N"}) == 0 && saved == 1 && starts == 1 && running);
    assert(PV.baud == 512 && !PV.inv);
    assert(app->cmd(1, (char *[]){"stop"}) == 0 && !running && saved == 1);
    assert(app->cmd(1, (char *[]){"start"}) == 0 && saved == 1 && starts == 2);
    listen(1000);
    assert(baud == 512 && !inv && !strstr(line_buf, "text=") && !strstr(line_buf, "SESSION"));
    assert(!PV.recent[0].utc && !PV.recent[0].text[0] && PV.recent[0].len == 7);
    assert(PV.activity[PV.activity_head] == 16);

    now = 3000;
    assert(app->cmd(2, (char *[]){"text","on"}) == 0 && saved == 2);
    for (unsigned i = 1; i <= 24; i++) listen(1000+8*i);
    listen(1000); /* returns to the ranking after eviction */
    assert(strstr(line_buf, "text=SESSION") && PV.pages == 26 && PV.count == 24 && PV.head == 2);
    assert(PV.change == 52 && PV.syncs == 26 && PV.batches == 26 && PV.codewords == 416);
    pg_page_t *p = &PV.recent[1];
    assert(p->utc && p->h == 12 && p->m == 34 && p->s == 56 && p->rssi == -835);
    assert(p->capcode == 1000 && p->napp_ms == now-10 && !strcmp(p->text, "SESSION"));
    assert(PV.top_count == 16 && PV.top[0].capcode == 1000 && PV.top[0].count == 2);
    assert(PV.activity_head == 3 && PV.activity[1] == 0 && PV.activity[3] == 400);
    assert(app->cmd(2, (char *[]){"text","off"}) == 0 && saved == 3);
    for (unsigned i = 0; i < PG_RECENT; i++)
        assert(!memcmp(PV.recent[i].text, (char[40]){0}, 40));
    assert(app->cmd(1, (char *[]){"stat"}) == 0 && strstr(line_buf, "PG state=idle"));
    assert(strstr(line_buf, "text=0") && strstr(line_buf, "pages=26"));
    app->draw(now);
    assert(drawn == 1);
    app->close();
    puts("PASS app commands, UTC, RSSI, history, page ring, top 16, text opt-in and purge");
    return 0;
}
