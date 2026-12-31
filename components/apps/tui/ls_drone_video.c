/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_drone_video.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "ls_i18n.h"
#include "../../lakeshark/radio/c6_client.h"

/* Seven looks of 16 MHz, 12 apart: every 10 MHz channel lies in one of them by more than two thirds. */
#define SWEEP_HZ 2408000000u
#define SWEEP_STEP 12000000u
#define SWEEP_STEPS 7
#define BAND_LO 2400.f
#define BAND_HI 2483.5f
/* What a sampler folds in at 16 MS/s lands within 16 MHz of the band's edges: cells begin at 2496 and end at 2400. */
#define SURE_LO 2418.f
#define SURE_HI 2474.f
#define WHOLE 10.5f                     /* the C6's filter rounds the edges of a 16 MS/s look: 20 MHz read 11 to 14.5 there */
#define KEEP_US 60000000                /* the watch forgets its entries after as long */
#define GAIN 42                         /* the C6's step the 2.4 GHz looks were proven on */

static void plan(ls_dv_search_t *s, ls_dv_phase_t phase, uint32_t centre)
{
    s->phase = phase;
    s->plan = phase == LS_DV_SCAN ? (ls_dv_plan_t){ SWEEP_HZ, 16000000, SWEEP_STEP, SWEEP_STEPS }
                                  : (ls_dv_plan_t){ centre, phase == LS_DV_WIDE ? 40000000 : 16000000, 0, 1 };
    s->serial++;
    if (phase == LS_DV_SCAN) s->centred = false;
    lap_ofdm_visit_begin(&s->visit);
}
/* The next thing to do: the contacts of before first, for their level, then the band. */
static void next(ls_dv_search_t *s)
{
    while (s->again) {
        const unsigned i = (unsigned)__builtin_ctz(s->again);
        s->again &= s->again - 1;
        s->tried = 0;
        s->centred = false;
        plan(s, LS_DV_STAY, (uint32_t)lrintf(s->c[i].mhz) * 1000000u);
        return;
    }
    s->centred = false;
    if (s->phase != LS_DV_SCAN || s->plan.steps != SWEEP_STEPS) plan(s, LS_DV_SCAN, 0);
}
void ls_dv_turn(ls_dv_search_t *s, int64_t now)
{
    s->until = now + LS_DV_LISTEN_US;
    s->turn++;
    s->tried = s->again = 0;
    for (int i = 0; i < LS_DV_CONTACTS; i++) {
        if (s->c[i].turns && now - s->c[i].last_us > KEEP_US) s->c[i] = (ls_dv_contact_t){ 0 };
        if (s->c[i].turns) s->again |= 1u << i;
    }
    plan(s, LS_DV_SCAN, 0);
    next(s);
}
/* A visit under way is brought to its end, for as long again at the most. */
bool ls_dv_over(const ls_dv_search_t *s, int64_t now)
{
    return now >= s->until + (s->phase == LS_DV_SCAN ? 0 : LS_DV_LISTEN_US / 2);
}

int ls_dv_channel_mhz(float width)
{
    static const uint8_t MHZ[] = { 10, 15, 20, 40 };
    int best = 0;
    for (int i = 1; i < 4; i++) if (fabsf(MHZ[i] * .9f - width) < fabsf(MHZ[best] * .9f - width)) best = i;
    return MHZ[best];
}

/* The sweep's steps whose looks a signal reaches. */
static unsigned steps_of(float mhz, float width)
{
    unsigned m = 0;
    for (int i = 0; i < SWEEP_STEPS; i++)
        if (fabsf((float)(SWEEP_HZ / 1000000u + (unsigned)i * (SWEEP_STEP / 1000000u)) - mhz) < 8 + width / 2) m |= 1u << i;
    return m;
}

static ls_dv_contact_t *keep(ls_dv_search_t *s, const lap_ofdm_say_t *say, unsigned bursts, int64_t now)
{
    ls_dv_contact_t *c = NULL, *old = s->c;
    for (int i = 0; i < LS_DV_CONTACTS; i++) {
        if (s->c[i].turns && fabsf(s->c[i].mhz - say->mhz) < 3) c = &s->c[i];
        if (s->c[i].last_us < old->last_us) old = &s->c[i];
    }
    if (!c) {
        c = old;
        *c = (ls_dv_contact_t){ .first_us = now, .key = (unsigned)say->mhz };
    }
    if (c->turn != s->turn) c->turns++;     /* twice in one turn is one turn */
    c->turn = s->turn;
    c->mhz = say->mhz; c->width = say->width; c->db = s->narrow.db;
    c->sync = s->narrow.burst;
    c->bursts += bursts;
    c->last_us = now;
    return c;
}

const ls_dv_contact_t *ls_dv_look(ls_dv_search_t *s, int16_t *iq, const lap_c6_look_t *l, int64_t now)
{
    if (l->rate_hz != s->plan.rate_hz || l->step >= s->plan.steps ||
        l->center_hz != s->plan.centre_hz + l->step * s->plan.step_hz) return NULL;     /* of the plan before */
    if (!lap_ofdm_look(&s->work, iq, l->pairs, l->rate_hz, &s->hit)) return NULL;
    s->looks++;
    if (s->phase == LS_DV_SCAN) {
        if (!s->hit.found || (s->tried >> l->step & 1)) return NULL;
        s->candidates++;
        s->tried |= 1u << l->step;
        plan(s, LS_DV_STAY, l->center_hz);
        return NULL;
    }
    lap_ofdm_visit_add(&s->visit, &s->hit, l->center_hz, now);
    const unsigned n = s->visit.looks;
    /* Chance found it: half the looks and hardly one bears it out. */
    if (n == LS_DV_LOOKS / 2 && s->visit.hits < 2) { next(s); return NULL; }
    if (n < LS_DV_LOOKS) return NULL;

    lap_ofdm_say_t say;
    const bool there = lap_ofdm_visit_says(&s->visit, &say);
    if (s->phase == LS_DV_STAY) {
        if (!there) { next(s); return NULL; }
        const uint32_t mid = (uint32_t)lrintf(say.mhz) * 1000000u;
        const bool whole = !say.cut && say.width < WHOLE && say.mhz > SURE_LO && say.mhz < SURE_HI;
        s->narrow = say;
        if (!whole) {
            /* Off to one side: once more with it in the middle. Still wider than the look, or near an edge: 40 MS/s,
             * with 4 dB more noise for the same signal. */
            const bool aside = say.cut && s->plan.centre_hz != mid && !s->centred;
            s->centred = aside;
            plan(s, aside ? LS_DV_STAY : LS_DV_WIDE, mid);
            return NULL;
        }
        s->visits++;
        const ls_dv_contact_t *c = keep(s, &say, say.hits, now);
        s->tried |= steps_of(say.mhz, say.width);
        next(s);
        return c->turns >= 2 ? c : NULL;
    }
    if (there) s->visits++;
    const float lo = say.mhz - say.width / 2, hi = say.mhz + say.width / 2;
    const ls_dv_contact_t *c = NULL;
    if (there && !say.cut && lo > BAND_LO - 1 && hi < BAND_HI + 1 &&
        fabsf(say.mhz - s->narrow.mhz) < (s->narrow.cut ? 8 : 2.5f) && say.width > s->narrow.width - 2) {
        c = keep(s, &say, s->narrow.hits + say.hits, now);
        s->tried |= steps_of(say.mhz, say.width);
    }
    next(s);
    return c && c->turns >= 2 ? c : NULL;
}

/* ------------------------------------------------------------ the worker */

typedef struct {
    ls_dv_search_t s;
    int16_t iq[2 * LAP_C6_PAIRS];
    ls_drone_video_state_t view;
    ls_drone_watch_status_t watch;
    ls_dv_contact_t c[LS_DV_CONTACTS];  /* the page's copy, as view, under the lock */
} run_t;
static run_t *R;
static int8_t s_want;                   /* 0 never touched, 1 on, -1 off */
static bool s_joined;                   /* on a network, or being one, since the page opened */

#ifdef ESP_PLATFORM
#include <stdatomic.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_wireless.h"
extern bool ls_wifi_running(void), ls_wifi_sta_connected(void);
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static atomic_bool s_quit, s_parked, s_holds;
static void take(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void give(void) { xSemaphoreGive(s_lock); }
static bool wifi_on(void) { return ls_wifi_running() || ls_wifi_sta_connected(); }
bool ls_drone_video_holds(void) { return atomic_load(&s_holds); }
#else
static void take(void) { }
static void give(void) { }
static bool wifi_on(void) { return getenv("LSSIM_WIFI_ON") != NULL; }
bool ls_drone_video_holds(void) { return false; }
#endif

/* A turn may cost the connection. That it is gone then does not start the next one. */
bool ls_drone_video_on(void)
{
    if (wifi_on()) s_joined = true;
    return s_want > 0 || (!s_want && !s_joined);
}
void ls_drone_video_set(bool on) { s_want = on ? 1 : -1; }
bool ls_drone_video_running(void) { return R != NULL; }

static void say(run_t *r, bool hears, const char *why)
{
    take();
    r->view.hears = hears;
    snprintf(r->view.reason, sizeof(r->view.reason), "%s", why);
    give();
}
static void one_look(run_t *r, const lap_c6_look_t *l)
{
    const int64_t now = esp_timer_get_time();
    const ls_dv_contact_t *c = ls_dv_look(&r->s, r->iq, l, now);
    const uint32_t mhz = l->center_hz / 1000000u, half = l->rate_hz / 2000000u;
    take();
    r->view.last_us = now;
    r->view.looks = r->s.looks;
    r->view.lo_mhz = mhz - half;
    r->view.hi_mhz = mhz + half;
    memcpy(r->c, r->s.c, sizeof(r->c));
    give();
    if (!c) return;
    char name[16];
    const uint64_t mid = (uint64_t)lrintf(c->mhz) * 1000000u;
    snprintf(name, sizeof(name), "%d MHz at %.0f", ls_dv_channel_mhz(c->width), (double)c->mhz);
    ls_drone_watch_video24(c->key, mid, c->db, name, now);
}
#ifdef ESP_PLATFORM
static int ask(run_t *r)
{
    const ls_dv_plan_t *p = &r->s.plan;
    const lap_c6_plan_t q = { .center_hz = p->centre_hz, .rate_hz = p->rate_hz, .step_hz = p->step_hz, .steps = p->steps,
                              .jitter_us = 500, .gain = GAIN };
    return ls_c6_request(C6_DRONES, &q);
}
static void rest(int64_t us)
{
    for (const int64_t until = esp_timer_get_time() + us; esp_timer_get_time() < until && !atomic_load(&s_quit);)
        vTaskDelay(pdMS_TO_TICKS(50));
}
static void listen(run_t *r)
{
    const char *bad = NULL;
    unsigned asked = 0;
    int64_t heard = esp_timer_get_time();
    ls_dv_turn(&r->s, heard);
    while (!atomic_load(&s_quit) && ls_drone_video_on()) {
        const int64_t now = esp_timer_get_time();
        if (ls_dv_over(&r->s, now)) break;
        if (asked != r->s.serial) {
            asked = r->s.serial;
            atomic_store(&s_holds, true);
            const int no = ask(r);
            if (no) { bad = no == LAP_RX_ENODEV ? "no C6 with I/Q" : "another app has the C6"; break; }
        }
        lap_c6_look_t l;
        const int n = ls_c6_poll(C6_DRONES, r->iq, &l);
        if (n < 0) { bad = n == LAP_RX_EBUSY ? "the C6 is busy" : "the C6 gives no samples"; break; }
        if (!n && now - heard > 2000000) { bad = "the C6 does not answer"; break; }
        if (n) {
            heard = now;
            one_look(r, &l);
            if (!r->view.hears) say(r, true, "scanning");
        }
        vTaskDelay(1);                   /* always: the idle task of this core has to run too */
    }
    ls_c6_close(C6_DRONES);
    atomic_store(&s_holds, false);
    if (bad) say(r, false, bad);
}
static void worker(void *arg)
{
    run_t *r = arg;
    while (!atomic_load(&s_quit)) {
        const bool known = ls_drone_watch_status(&r->watch), watch = !known || r->watch.enabled;
        const bool rid = !known || (r->watch.sources >> LS_DW_RID & 1);
        if (!watch || !ls_drone_video_on()) {
            say(r, false, watch ? s_want ? "off" : "off, it would pause Wi-Fi" : "watch off");
            rest(200000);
            continue;
        }
        listen(r);
        /* Wi-Fi and Remote ID have the C6 for three quarters of the time. */
        rest(rid || s_joined || !r->view.hears ? LS_DV_REST_US : 500000);
    }
    atomic_store(&s_parked, true);
    for (;;) vTaskSuspend(NULL);         /* deleted from outside: this code may be unloaded after that */
}
void ls_drone_video_start(void)
{
    if (R) return;
    if (!s_lock && !(s_lock = xSemaphoreCreateMutex())) return;
    run_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!r) return;
    s_joined = false;
    atomic_store(&s_quit, false);
    atomic_store(&s_parked, false);
    if (xTaskCreatePinnedToCoreWithCaps(worker, "drone_video", 6144, r, 1, &s_task, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) { heap_caps_free(r); return; }
    R = r;
}
void ls_drone_video_stop(void)
{
    if (!R) return;
    atomic_store(&s_quit, true);
    while (!atomic_load(&s_parked) || eTaskGetState(s_task) != eSuspended) vTaskDelay(1);
    vTaskDeleteWithCaps(s_task);
    heap_caps_free(R);
    R = NULL;
    vSemaphoreDelete(s_lock);
    s_lock = NULL;
}
#else
/* The simulator has no tasks: some looks at every reading of the state, and no rests. */
int lssim_dv_look(const ls_dv_plan_t *p, int16_t *iq, lap_c6_look_t *l) __attribute__((weak));
void ls_drone_video_start(void)
{
    s_joined = false;
    if (!R) R = calloc(1, sizeof(*R));
    if (R) ls_dv_turn(&R->s, esp_timer_get_time());
}
void ls_drone_video_stop(void) { free(R); R = NULL; }
static void turn(run_t *r)
{
    if (!ls_drone_video_on()) { say(r, false, s_want ? "off" : "off, it would pause Wi-Fi"); return; }
    if (!lssim_dv_look) { say(r, false, "the C6 gives no samples"); return; }
    for (int i = 0; i < 12; i++) {
        lap_c6_look_t l;
        if (ls_dv_over(&r->s, esp_timer_get_time())) ls_dv_turn(&r->s, esp_timer_get_time());
        if (!lssim_dv_look(&r->s.plan, r->iq, &l)) { say(r, false, "the C6 gives no samples"); return; }
        one_look(r, &l);
    }
    say(r, true, "scanning");
}
#endif

void ls_drone_video_state(ls_drone_video_state_t *out)
{
    *out = (ls_drone_video_state_t){ 0 };
    if (!R) return;
#ifndef ESP_PLATFORM
    turn(R);
#endif
    take();
    *out = R->view;
    give();
}

void ls_drone_video_reason(uint64_t centre_hz, char *out, size_t n)
{
    out[0] = 0;
    ls_dv_contact_t c = { 0 };
    if (R) {
        take();
        for (int i = 0; i < LS_DV_CONTACTS; i++)
            if (R->c[i].turns && fabs(R->c[i].mhz - centre_hz / 1e6) < 3) c = R->c[i];
        give();
    }
    if (!c.turns) { snprintf(out, n, "%s", ls_tr("15 kHz OFDM, as video links use")); return; }
    snprintf(out, n, ls_tr(c.sync ? "short 15 kHz OFDM bursts, %u in %d s" : "15 kHz OFDM, %u bursts in %d s"), c.bursts, (int)((c.last_us - c.first_us + 500000) / 1000000));
}
