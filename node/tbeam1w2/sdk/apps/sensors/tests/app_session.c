/* SPDX-License-Identifier: GPL-3.0-only
 * Exercise the registered callbacks and real modem port against a scripted
 * read-only radio and clock. An unexpected opcode fails the test. */
#include "napp.h"
#include "s4_view.h"
#include "remote_wave.h"
#include "exp_lr433_vectors.h"
#include <assert.h>

int napp_main(int argc, char **argv);
static const napp_t *app;
static uint32_t now = UINT32_MAX - 7000, until, opened_at[12];
static int depth, starts, stops, stopping_delay, saves, frames, opens, active;
static int offset, other_job, step, sample, read_at, fifo_len, refuses;
static bool busy, pumping, stopping, rx, decode_remotes, change_offset;
static unsigned remote_word = 0x12345A;
static uint8_t packet[256];
static char output[160][220];
static unsigned lines;
static const int *itinerary;
static int nvisit;
static const struct {
    uint32_t hz, rate, dev;
    unsigned bw, bytes, pattern, bits;
    int vec;
} expected[] = {
    {315000000,40000,0,225,252,0xe,4,1}, {315000000,76800,38000,18,128,0xf0f,16,4},
    {315000000,40000,25000,154,72,0xfff0,16,7}, {433920000,16000,0,18,252,0xe,4,10},
    {433920000,76800,38000,18,128,0xf0f,16,6}, {915000000,68966,35000,18,112,0xf0f,16,17},
    {912600000,32768,0,192,252,0x2999,14,22},
};

static unsigned be(const uint8_t *b, unsigned n)
{
    unsigned v = 0;
    while (n--) v = (v << 8) | *b++;
    return v;
}

void napp_register(const napp_t *a) { app = a; }
/* the UI (s4ui.c) is not under test here */
volatile bool s4_animating;
void s4ui_open(void) {}
void s4ui_close(void) {}
void s4ui_tick(uint32_t now) { (void)now; }
void s4ui_draw(uint32_t now) { (void)now; }
bool s4ui_key(int key, uint32_t now) { (void)key; (void)now; return false; }
void *napp_mutex_new(void) { return &depth; }
void napp_mutex_free(void *m) { assert(m == &depth && depth == 0); }
void napp_mutex_take(void *m) { assert(m == &depth && depth++ == 0); }
void napp_mutex_give(void *m) { assert(m == &depth && --depth == 0); }
bool napp_prefs_load(void *p, unsigned n) { memset(p, 0xff, n); return true; }
void napp_prefs_save(const void *p, unsigned n)
{
    assert(p && n == 4 && !busy && !other_job);
    saves++;
}
int napp_job(void) { return busy ? NAPP_JOB_APP : other_job; }
bool napp_radio_running(void) { return busy; }
int napp_radio_start(void) { assert(!busy && !stopping_delay); starts++; busy = true; return 0; }
void napp_radio_stop(void) { stops++; stopping = true; if (busy && !pumping) stopping_delay = 2; }
uint32_t napp_ms(void) { return now; }
void napp_sleep_ms(uint32_t ms)
{
    assert(!depth && ms <= 100);
    now += ms;
    if (stopping_delay && --stopping_delay == 0) { busy = false; S4.running = false; }
    if (!pumping) return;
    if (change_offset) {
        change_offset = false;
        int before = saves;
        assert(app->cmd(2, (char *[]){"offset","-125"}) == 0 && saves == before);
        app->tick(now);
        assert(saves == before);
    }
    if ((int32_t)(now - until) >= 0) stopping = true;
}
void job_band(bool sub) { assert(sub); }
void job_frame(unsigned n) { assert(!depth && n <= 30); frames++; }
void clear(void) {}
void header(const char *title, const char *badge) { (void)badge; assert(!strcmp(title, "SENSORS")); }
int text(int x, int y, const char *s, bool inv) { (void)x; (void)y; (void)inv; assert(s); return 0; }
void node_emit(const char *fmt, ...)
{
    assert(!depth && lines < 160);
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(output[lines], sizeof(output[0]), fmt, ap);
    va_end(ap);
    assert(n >= 0 && n < (int)sizeof(output[0]) && !strchr(output[lines], '\n'));
    lines++;
}

int napp_lr_open(uint32_t hz)
{
    assert(!rx && opens < nvisit);
    active = itinerary[opens];
    assert(hz == expected[active].hz + offset * 1000);
    if (refuses) { refuses--; return -7; }
    opened_at[opens++] = now;
    step = sample = 0;
    return 0;
}
uint32_t napp_lr_hz(uint32_t hz) { return hz + 123; }
void napp_lr_rxpath(uint8_t out[2]) { out[0] = 0; out[1] = 4; }
int napp_lr_cmd(uint16_t op, const uint8_t *a, unsigned n)
{
    const bool fsk = expected[active].dev != 0;
    const unsigned bytes = expected[active].bytes, sync = expected[active].pattern;
    switch (op) {
    case 0x0207: assert(step++ == 0 && n == 1 && *a == (fsk ? 2 : 10)); break;
    case 0x0123: {   /* CalibFE: the cell holding hz and both neighbours, between type and frequency */
        const unsigned w = (expected[active].hz + offset * 1000) / 4000000u;
        assert(step == 1 && n == 6 && be(a, 2) == w && be(a + 2, 2) == w + 1 && be(a + 4, 2) == w - 1);
        break;
    }
    case 0x0111: break;   /* ClearErrors */
    case 0x0200:
        assert((step == 1 || (fsk && step == 4)) && n == 4);
        assert(be(a, 4) == expected[active].hz + offset * 1000 + 123);
        step++;
        break;
    case 0x0201: assert(step++ == 2 && n == 2 && a[0] == 0 && a[1] == 0); break;
    case 0x0240: case 0x0281:
        assert(step++ == 3 && op == (fsk ? 0x0240 : 0x0281) && n == (fsk ? 9u : 7u));
        assert(be(a,4) == expected[active].rate && !a[4] && a[5] == expected[active].bw);
        assert(be(a+6,n-6) == expected[active].dev);
        break;
    case 0x0241: assert(step++ == 5 && n == 7 && !memcmp(a,(uint8_t[]){0,32,0,0,0,bytes,0},7)); break;
    case 0x0244: assert(step++ == 6 && n == 9 && !memcmp(a,(uint8_t[]){0,0,0,0,0,0,sync>>8,sync,0x90},9)); break;
    case 0x0282: assert(step++ == 4 && n == 6 && !memcmp(a,(uint8_t[]){0,16,0,0,bytes,0},6)); break;
    case 0x0284: assert(step++ == 5 && n == 5 && !memcmp(a,(uint8_t[]){0,0,0,0,0x80},5)); break;
    case 0x0288: assert(step++ == 6 && n == 5 && !memcmp(a,(uint8_t[]){sync>>8,sync,expected[active].bits-1,0,0},5)); break;
    case 0x021a:
        assert(n == 1 && !rx);
        if (step == 7) { assert(*a == (fsk ? 0 : 13)); step++; }
        else assert(!*a);
        break;
    case 0x0116: assert(step >= 8 && !rx && n == 4 && be(a,n) == UINT32_MAX); break;
    case 0x020c: assert(!rx && n == 3 && be(a,n) == 0xffffff); rx = true; break;
    case 0x0128: assert(n == 1 && !*a); rx = false; break;
    default: assert(0 && "unexpected radio command");
    }
    return 0;
}

static void load_fifo(void)
{
    const lr433_vec_t *v = &VECS[expected[active].vec];
    memset(packet, 0, sizeof(packet));
    fifo_len = expected[active].bytes;
    read_at = 0;
    if (sample != 2) return; /* empty waveform for the undecoded burst */
    if (decode_remotes) {
        remote_wave_t w = {0};
        run_us(&w, false, 63);
        sync_pulse(&w, 204, 31);
        pwm_bits(&w, remote_word, 24, 204);
        sync_pulse(&w, 204, 31);
        memcpy(packet, w.fifo, sizeof(w.fifo));
    } else memcpy(packet, v->data, v->len);
    /* Two completed Ford frames filled the FIFO while the OLED drew. */
    if (active == 1) { memcpy(packet + 128, packet, 128); fifo_len = 256; }
}

int napp_lr_get(uint16_t op, uint8_t *b, unsigned n)
{
    assert(rx && !depth);
    memset(b, 0, n);
    switch (op) {
    case 0x0117:
        assert(n == 4);
        sample++;
        if (sample <= 3) { b[1] = 4; load_fifo(); }
        break;
    case 0x0212: /* first IRQ has a corrupt length and must be discarded */
        assert(n == 2); b[1] = sample == 1 ? 1 : expected[active].bytes; break;
    case 0x011c: assert(n == 2); b[0] = fifo_len >> 8; b[1] = fifo_len; break;
    case 0x020b: assert(n == 2); b[0] = 94; b[1] = 1; break;
    case 0x0247: case 0x0287:
        assert(n == 6 && op == (expected[active].dev ? 0x0247 : 0x0287));
        b[2]=64; b[3]=68; b[4]=5; break;
    default: assert(0 && "unexpected radio read");
    }
    return 0;
}
int napp_lr_fifo(uint8_t *buf, unsigned n)
{
    if (!n) { assert(!buf && !rx); fifo_len = 0; return 0; }
    assert(rx && n == expected[active].bytes && read_at + (int)n <= fifo_len);
    memcpy(buf, packet + read_at, n);
    read_at += n;
    return 0;
}

static void listen(const int *order, int count, unsigned duration)
{
    assert(busy);
    itinerary = order; nvisit = count; opens = 0;
    stopping = false; pumping = true; until = now + duration;
    app->radio(&stopping);
    pumping = busy = false;
    assert(opens == count && !rx && !S4.running && S4.current == -1);
    for (int i = 1; i < opens; i++) assert(opened_at[i] - opened_at[i-1] == 10000);
}

static void start(const char *plan)
{
    char expected_line[40];
    snprintf(expected_line, sizeof(expected_line), "OK sensors %s", plan);
    assert(app->cmd(2, (char *[]){"start",(char *)plan}) == 0);
    assert(!strcmp(output[lines-1], expected_line));
}

static bool saw(const char *s)
{
    for (unsigned i = 0; i < lines; i++) if (strstr(output[i], s)) return true;
    return false;
}

int main(void)
{
    assert(napp_main(0, NULL) == 0 && app && !strcmp(app->name,"SENSORS") && app->api == NAPP_API);
    assert(S4.plan == S4_ALL && !S4.offset_khz && S4.current == -1);
    assert(app->cmd(1,(char *[]){"plan"}) == 0 && lines == 7);
    assert(saw("S4 plan 433o 433.920 ook") && saw("S4 plan 315p 315.000 fsk"));
    assert(app->cmd(2,(char *[]){"start","bad"}) != 0 && !starts);
    assert(app->cmd(2,(char *[]){"offset","2001"}) != 0);

    other_job = NAPP_JOB_SURVEY;
    assert(!app->cmd(2,(char *[]){"offset","25"}) && !saves);
    other_job = 0; app->tick(now); assert(saves == 1);
    offset = 25;
    start("remotes");
    refuses = 1; decode_remotes = change_offset = true;
    listen((int[]){3},1,20100); /* singleton runs across two normal dwells */
    assert(S4.devices[0].cls == LR433_REMOTE && S4.devices[0].value == 10);
    assert(!strcmp(S4.devices[0].unit,"button") && S4.devices[0].battery == -1);
    assert(S4.sessions[3].rssi_now == -945 && S4.devices[0].rssi == -685);
    assert(S4.recent[0].ms == S4.devices[0].first_ms && S4.change == 1 && S4.count == 1);
    assert(saw("S4 REMOTE EV1527 id=12345 button=10 rssi=-68.5 sess=433o"));
    assert(!app->cmd(1,(char *[]){"stat"}));
    assert(!strcmp(output[lines-1],"S4 stat plan=remotes sess=- bursts=2 decoded=1 undecoded=1 devices=1"));
    assert(!app->cmd(1,(char *[]){"stop"}) && saw("OK sensors stop") && saves == 3);
    offset = -125; decode_remotes = false;
    start("all");
    listen((int[]){0,1,2,3,4,5,6,0},8,70060);
    assert(saw("S4 TPMS Ford id=45d30b69") && saw("rssi=-64.5 sess=315f"));
    assert(saw("S4 SENSOR Acurite-Tower id=12053 ch=C C=26.7 %=74"));
    assert(saw("S4 METER IDM id=11278109 consumption=339972"));
    assert(S4.sessions[1].decoded == 2 && S4.sessions[1].undecoded == 1);
    assert(S4.devices[1].count == 2 && S4.devices[1].last_ms != S4.devices[1].first_ms);
    start("wx"); listen((int[]){3,5},2,10060);
    start("tpms"); listen((int[]){0,1,2,4},4,30060);
    start("meters"); listen((int[]){6},1,20100);
    assert(S4.sessions[6].hz == 912475000 && frames > 0 && S4.count == S4_RECENT);
    assert(S4.recent[(S4.head + S4_RECENT - 1) % S4_RECENT].ms == S4.sessions[6].last_burst_ms - 10);
    /* An active old job needs two ticks to release its slot. */
    busy = S4.running = true; int before = starts;
    start("wx"); assert(starts == before + 1 && !stopping_delay);
    /* A second start beats the entry callback. The SDK holds its app lock
     * during cmd, so it must get that lock back before it can exit. */
    before = starts;
    assert(!app->cmd(2,(char *[]){"start","remotes"}) && starts == before);
    app->tick(now); assert(starts == before);
    bool late_stop = false;
    app->radio(&late_stop); /* observes cancellation even before the SDK flag */
    napp_sleep_ms(10); napp_sleep_ms(10); assert(!busy);
    app->tick(now); assert(starts == before + 1 && busy && saw("OK sensors remotes"));

    decode_remotes = true;
    for (unsigned i = 0; i < 26; i++) {
        if (i) start("remotes");
        remote_word = 0x12000A + i * 16;
        listen((int[]){3},1,50);
    }
    assert(S4.device_count == 24 && S4.count == S4_RECENT);
    for (unsigned i = 0; i < S4.count; i++) {
        char id[8]; snprintf(id,sizeof(id),"%05X",0x12000 + 10 + i);
        unsigned at = (S4.head + i) % S4_RECENT;
        assert(!strcmp(S4.devices[S4.recent[at].device].id,id));
    }
    start("meters");
    assert(!app->cmd(1,(char *[]){"stop"}));
    app->radio(&late_stop);
    assert(!S4.running && !rx);
    app->draw(now); app->close();
    return 0;
}
