/* A session that was just closed still holds its radio for a moment. The board says
   "busy" then, and nobody else has it: it is waited for, and only a radio that stays
   busy is called that. The clock starts at different places, zero and the wrap too. */
#include "../lib/lap_listen.h"
#include "../apps/burst/trial_page.h"
#include <stdio.h>
#include <string.h>

static uint32_t now, free_at;
static int open_h, serial, whys, opened_gain;
uint32_t lap_millis(void) { return now; }
int lap_rx_open(int i, const lap_rx_config_t *c)
{
    (void)i;
    if (open_h || (int32_t)(now - free_at) < 0) return LAP_RX_EBUSY;
    opened_gain = c->gain_tenths_db;
    return open_h = ++serial;
}
static uint32_t lets_go;
void lap_rx_close(int h) { if (h == open_h) { open_h = 0; free_at = now + lets_go; } }
int lap_rx_status(int h, lap_rx_status_t *o) { memset(o, 0, sizeof(*o)); o->state = h == open_h ? LAP_RX_RUNNING : LAP_RX_EINVAL; return 0; }
static uint32_t seen_at, held_to;       /* the list is empty before the one, the radio is somebody's until the other */
int lap_radio_list(lap_radio_info_t *o, int max)
{
    (void)max;
    memset(o, 0, sizeof(*o));
    if ((int32_t)(now - seen_at) < 0) return 0;
    o->busy = (int32_t)(now - held_to) < 0;
    o->present = true; o->features = LAP_RXF_IQ | LAP_RXF_RATE; o->min_hz = 1; o->max_hz = 2000000000u; o->min_rate = 225001; o->max_rate = 3200000;
    snprintf(o->name, sizeof(o->name), "RTL-SDR");
    return 1;
}
int lap_radio_info2(int i, lap_radio_info2_t *o, size_t n) { (void)i; (void)o; (void)n; return LAP_RX_ENODEV; }
int lap_rx_read(int h, int16_t *iq, int n, lap_iq_meta_t *m) { (void)h; (void)iq; (void)n; (void)m; return 0; }
int lap_rx_tune(int h, uint64_t hz) { (void)h; (void)hz; return 0; }
bool lap_picker_open(const char *t, void (*f)(int)) { (void)t; (void)f; return false; }
bool lap_picker_add(const char *a, const char *b) { (void)a; (void)b; return false; }
void lap_picker_select(int i) { (void)i; }
const char *lap_rx_why(char *out, size_t n, int err, int radio) { (void)err; (void)radio; whys++; snprintf(out, n, "held by another app"); return out; }

static int bad;
#define OK(x) do { if (!(x)) { printf("FAIL %d: %s (clock %lu, lets go after %lu)\n", __LINE__, #x, (unsigned long)now, (unsigned long)lets_go); bad++; } } while (0)

static void page(uint32_t start, uint32_t after)
{
    static trial_t t;
    now = seen_at = held_to = start; free_at = now; open_h = 0; whys = 0; lets_go = after;
    trial_init(&t, "x", "X", "", "", "");
    t.nradios = lap_radio_list(t.radios, LAP_RADIOS_MAX);
    t.on = trial_open(&t, 433920000u, 250000);
    OK(t.on && t.h > 0 && trial_live(&t));
    t.on = trial_open(&t, 433920000u, 1000000);         /* another filter: closed and opened in one go */
    OK(t.on && !t.why[0]);
    t.cfg.gain_tenths_db = 200;
    const uint32_t from = now;
    bool live = false;
    while (!(live = trial_live(&t)) && t.on && now - from < 10000) { OK(!t.why[0]); now += 40; }
    if (after < TRIAL_SETTLE_MS) { OK(live && !whys && now - from <= after + 40); OK(!after || opened_gain == 200); }
    else { OK(!live && !t.on && whys == 1 && t.why[0]); OK(now - from <= TRIAL_SETTLE_MS + 80); }
    /* STOP while it waits: it does not come back by itself */
    trial_close(&t); free_at = now; lets_go = 500;
    t.on = trial_open(&t, 433920000u, 250000); OK(t.h > 0);
    t.on = trial_open(&t, 433920000u, 1000000); OK(t.on && t.settling);
    trial_close(&t); t.on = false;
    now += 2000; OK(!trial_live(&t) && !open_h);
}
/* Opened with no radio in the list yet, or with one somebody still holds: it starts by itself. */
static void late(uint32_t start, uint32_t listed, uint32_t held)
{
    static trial_t t;
    now = start; seen_at = start + listed; held_to = start + held; free_at = now; open_h = 0; lets_go = 0;
    trial_init(&t, "x", "X", "", "", "");
    t.nradios = lap_radio_list(t.radios, LAP_RADIOS_MAX);
    t.on = trial_open(&t, 433920000u, 250000);
    OK(!t.on && t.want && t.why[0]);
    while (!t.on && now - start < 20000) {
        now += 40;
        if (trial_due(&t)) t.on = trial_open(&t, 433920000u, 250000);
        if (!t.on) OK(t.why[0]);
    }
    OK(trial_live(&t) && !t.why[0] && !t.want);
    OK(now - start <= (listed > held ? listed : held) + 1100);
    trial_close(&t); t.on = false;                      /* STOP: it stays stopped */
    for (int i = 0; i < 100; i++) { now += 40; OK(!trial_due(&t)); }
    static lap_listen_t r;
    now = start; free_at = now; open_h = 0;
    lap_listen_init(&r, 433920000u, 250000);
    bool live = false;
    while (!(live = lap_listen_step(&r)) && now - start < 20000) now += 40;
    OK(live);
    seen_at = held_to = now;
}
static void listen(uint32_t start, uint32_t after)
{
    static lap_listen_t r;
    now = seen_at = held_to = start; free_at = now; open_h = 0; whys = 0; lets_go = after;
    lap_listen_init(&r, 433920000u, 250000);
    for (int i = 0; i < 3; i++, now += 40) lap_listen_step(&r);
    OK(r.run_ms);
    lap_listen_off(&r); lap_listen_on(&r);
    const uint32_t from = now;
    bool live = false;
    while (!(live = lap_listen_step(&r)) && now - from < 10000) { if (now - from < 4000) OK(!r.why[0]); now += 40; }
    if (after < 4000) OK(live && !whys && now - from <= after + 120);
    else OK(!live && whys && r.why[0]);
}
int main(void)
{
    static const uint32_t START[] = { 0, 1, 5000, 0x7FFFFF00u, 0xFFFFFF00u }, AFTER[] = { 0, 1, 39, 300, 1500, 3900, 600000 };
    for (int i = 0; i < 5; i++) for (int k = 0; k < 7; k++) { page(START[i], AFTER[k]); listen(START[i], AFTER[k]); }
    static const uint32_t LATE[][2] = { {40, 0}, {700, 0}, {5000, 0}, {0, 300}, {0, 9000}, {500, 3000} };
    for (int i = 0; i < 5; i++) for (int k = 0; k < 6; k++) late(START[i], LATE[k][0], LATE[k][1]);
    /* A release more than half a clock cycle ago must not hide a real
       busy answer. The clock values above already exercise a fresh wrap. */
    static lap_listen_t busy;
    now = seen_at = held_to = 0x90000000u;
    free_at = now + 5000;
    open_h = whys = 0;
    lap_listen_init(&busy, 433920000u, 250000);
    busy.let_go_ms = 1;
    OK(!lap_listen_step(&busy) && whys == 1 && busy.why[0]);
    puts(bad ? "FAILED" : "ok: 70 changes and 30 late radios, busy is only said of a radio that stays busy");
    return bad != 0;
}
