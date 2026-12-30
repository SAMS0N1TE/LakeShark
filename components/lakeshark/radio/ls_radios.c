#include "ls_radios.h"

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef LS_RADIOS_LOCAL
#include "ls_board.h"
#define LS_RADIOS_LOCAL LS_LORA_RADIOS
#if defined(CONFIG_LS_LRB) && CONFIG_LS_LRB
#define LS_RADIOS_LRB 1
#endif
#endif
#ifndef LS_RADIOS_LRB
#define LS_RADIOS_LRB 0
#endif
#if LS_RADIOS_LRB
#include "lrb.h"
#ifndef LS_RADIOS_B_OPS
extern const ls_radio_lora_t lrb_mesh_ops;
#define LS_RADIOS_B_OPS (&lrb_mesh_ops)
#endif
#endif
#ifndef LS_RADIOS_B_OPS
#define LS_RADIOS_B_OPS NULL
#endif

#define LS_RADIOS_REMOTE 1
#define LS_RADIOS_N (LS_RADIOS_LOCAL + LS_RADIOS_REMOTE)
#define BG_QUIET_US LS_RADIO_BG_QUIET_US
#define BG_DROP_US  LS_RADIO_BG_DROP_US

typedef struct {
    ls_radio_holders_t fg, bg, svc;
    ls_radio_claims_t claims;
    volatile bool hold, acked, hold_fg, hold_bg, hold_svc, blocked, front, bg_allowed;
    volatile int64_t want_until;
} lease_t;

struct ls_radio {
    lease_t l;
    ls_radio_job_t job;
    uint8_t index;
};

typedef struct {
    const char *name, *bus;
    bool remote;
    const ls_radio_lora_t *lora;
} radio_decl_t;

#if LS_RADIOS_LOCAL > 0
static const ls_radio_lora_t s_socket = {
    .configure = ls_lora_configure, .cfg = ls_lora_cfg, .receive = ls_lora_receive,
    .is_receiving = ls_lora_is_receiving, .is_transmitting = ls_lora_is_transmitting,
    .send = ls_lora_send, .send_done = ls_lora_send_done, .poll = ls_lora_poll,
    .rssi_inst = ls_lora_rssi_inst, .airtime_ms = ls_lora_airtime_ms, .park = ls_lora_park,
    .present = ls_lora_present, .chip_name = ls_lora_chip_name, .fsk_active = ls_lora_fsk_active,
    .modes_active = ls_lora_modes_active, .ook_active = ls_lora_ook_active, .scanning = ls_lora_scanning,
    .rx_peek = ls_lora_rx_peek, .rx_no_crc = ls_lora_rx_no_crc, .rx_hop = ls_lora_rx_hop,
};
#endif

static const radio_decl_t DECL[LS_RADIOS_N] = {
#if LS_RADIOS_LOCAL == 1
    { "LORA", "SPI2", false, &s_socket },
#elif LS_RADIOS_LOCAL == 2
    { "LORA A", "SPI2", false, &s_socket },
    { "LORA B", "SPI3", false, LS_RADIOS_B_OPS },
#endif
    { "NODE", "BLE", true, NULL },
};

static EXT_RAM_BSS_ATTR ls_radio_t s_radios[LS_RADIOS_N];
static bool s_ready;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

typedef struct { bool (*running)(void); void (*wake)(void); } occupant_t;
static occupant_t s_occupant[LS_RADIO_JOBS];

static void radios_init(void)
{
    memset(s_radios, 0, sizeof(s_radios));
    for (int i = 0; i < LS_RADIOS_N; i++) {
        s_radios[i].index = (uint8_t)i;
        s_radios[i].l.bg_allowed = true;
    }
#if LS_RADIOS_LOCAL > 0
    s_radios[0].job = LS_RADIO_JOB_MESHCORE;
#endif
    s_ready = true;
}

static ls_radio_t *radios(void)
{
    if (!s_ready) {
        portENTER_CRITICAL(&s_lock);
        if (!s_ready) radios_init();
        portEXIT_CRITICAL(&s_lock);
    }
    return s_radios;
}

void ls_radios_reset(void)
{
    portENTER_CRITICAL(&s_lock);
    radios_init();
    portEXIT_CRITICAL(&s_lock);
}

int ls_radio_count(void) { return LS_RADIOS_N; }

ls_radio_t *ls_radio_at(int i) { return i >= 0 && i < LS_RADIOS_N ? &radios()[i] : NULL; }

ls_radio_t *ls_radio_main(void) { return LS_RADIOS_LOCAL > 0 ? &radios()[0] : NULL; }

int ls_radio_index(const ls_radio_t *r) { return r ? r->index : -1; }

const char *ls_radio_name(const ls_radio_t *r) { return r ? DECL[r->index].name : "none"; }

bool ls_radio_remote(const ls_radio_t *r) { return r && DECL[r->index].remote; }

uint8_t ls_radio_via(const ls_radio_t *r)
{
    if (!r) return 0xFF;
    return DECL[r->index].remote ? (uint8_t)(LS_RADIO_VIA_REMOTE + r->index - LS_RADIOS_LOCAL) : r->index;
}

const ls_radio_lora_t *ls_radio_lora(const ls_radio_t *r) { return r ? DECL[r->index].lora : NULL; }

const char *ls_radio_job_name(ls_radio_job_t job)
{
    static const char *const NAMES[LS_RADIO_JOBS] = { "none", "MeshCore", "MESHTASTIC" };
    return job >= 0 && job < LS_RADIO_JOBS ? NAMES[job] : "none";
}

void ls_radio_job_bind(ls_radio_job_t job, bool (*running)(void), void (*wake)(void))
{
    if (job <= LS_RADIO_JOB_NONE || job >= LS_RADIO_JOBS) return;
    s_occupant[job].running = running;
    s_occupant[job].wake = wake;
}

static bool occupant_running(const ls_radio_t *r)
{
    const occupant_t *o = &s_occupant[r->job];
    return r->job != LS_RADIO_JOB_NONE && o->running && o->running();
}

static void wake(const ls_radio_t *r)
{
    const occupant_t *o = &s_occupant[r->job];
    if (occupant_running(r) && o->wake) o->wake();
}

static bool job_fits(const ls_radio_t *r, ls_radio_job_t job)
{
    if (job == LS_RADIO_JOB_NONE) return true;
    if (!DECL[r->index].lora) return false;
    return job != LS_RADIO_JOB_MESHTASTIC || r->index == 0;
}

ls_radio_job_t ls_radio_job(const ls_radio_t *r) { return r ? r->job : LS_RADIO_JOB_NONE; }

esp_err_t ls_radio_assign(ls_radio_t *r, ls_radio_job_t job)
{
    if (!r || job < LS_RADIO_JOB_NONE || job >= LS_RADIO_JOBS) return ESP_ERR_INVALID_ARG;
    if (!job_fits(r, job)) return ESP_ERR_NOT_SUPPORTED;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < LS_RADIOS_N && job != LS_RADIO_JOB_NONE; i++)
        if (s_radios[i].job == job && &s_radios[i] != r) s_radios[i].job = LS_RADIO_JOB_NONE;
    r->job = job;
    portEXIT_CRITICAL(&s_lock);
    return ESP_OK;
}

ls_radio_t *ls_radio_for_job(ls_radio_job_t job)
{
    if (job <= LS_RADIO_JOB_NONE || job >= LS_RADIO_JOBS) return NULL;
    ls_radio_t *all = radios();
    for (int i = 0; i < LS_RADIOS_N; i++)
        if (all[i].job == job) return &all[i];
    return NULL;
}

static uintptr_t current(void) { return (uintptr_t)xTaskGetCurrentTaskHandle(); }

static bool wants(const lease_t *l)
{
    return l->front || !l->bg_allowed ||
           (l->want_until && esp_timer_get_time() < l->want_until);
}

static void update(lease_t *l)
{
    l->hold_fg = l->fg.count != 0;
    l->hold_bg = l->bg.count != 0;
    l->hold_svc = l->svc.count != 0;
    l->hold = l->hold_fg || l->hold_bg || l->hold_svc || l->blocked;
    if (!l->hold) l->acked = false;
}

static bool bg_newer(lease_t *l, uintptr_t task, uint32_t mine, int64_t now)
{
    for (unsigned i = 0; i < l->bg.count; i++)
        if (l->bg.task[i] != task &&
            ls_radio_claims_peek(&l->claims, l->bg.task[i], now, BG_QUIET_US) > mine)
            return true;
    return false;
}

static void bg_reap(lease_t *l, int64_t now)
{
    const bool asked = l->hold_fg || l->blocked || wants(l);
    for (unsigned i = l->bg.count; i-- > 0 && (asked || l->bg.count > 1);)
        if (!ls_radio_claims_peek(&l->claims, l->bg.task[i], now, BG_QUIET_US)) {
            ls_radio_claims_drop(&l->claims, l->bg.task[i], now);
            ls_radio_holders_set(&l->bg, l->bg.task[i], false);
        }
    update(l);
}

static bool paused(const ls_radio_t *r)
{
    if (!occupant_running(r)) return true;
    const ls_radio_lora_t *lora = DECL[r->index].lora;
    return r->l.acked && (!lora || lora->send_done());
}

bool ls_radio_held(ls_radio_t *r)
{
    if (!r) return false;
    const uintptr_t task = current();
    portENTER_CRITICAL(&s_lock);
    bg_reap(&r->l, esp_timer_get_time());
    const bool owns = ls_radio_holders_owns(&r->l.fg, task) && !r->l.hold_bg && !r->l.hold_svc;
    portEXIT_CRITICAL(&s_lock);
    return owns && paused(r);
}

bool ls_radio_hold(ls_radio_t *r, bool on)
{
    if (!r) return false;
    const uintptr_t task = current();
    portENTER_CRITICAL(&s_lock);
    if (on && r->l.blocked && !ls_radio_holders_owns(&r->l.fg, task)) {
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    const bool accepted = ls_radio_holders_set(&r->l.fg, task, on);
    update(&r->l);
    portEXIT_CRITICAL(&s_lock);
    wake(r);
    return accepted && (!on || ls_radio_held(r));
}

void ls_radio_hold_end(ls_radio_t *r, void *task)
{
    if (!r || !task) return;
    portENTER_CRITICAL(&s_lock);
    ls_radio_holders_set(&r->l.fg, (uintptr_t)task, false);
    update(&r->l);
    portEXIT_CRITICAL(&s_lock);
    wake(r);
}

bool ls_radio_hold_bg(ls_radio_t *r, bool on)
{
    if (!r) return false;
    lease_t *l = &r->l;
    const uintptr_t task = current();
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    const uint32_t mine = on ? ls_radio_claims_touch(&l->claims, task, now, BG_QUIET_US, true) : 0;
    const bool take = on && !l->hold_fg && !l->blocked && !wants(l) &&
                      !bg_newer(l, task, mine, now) &&
                      !ls_radio_claims_dropped(&l->claims, task, now, BG_DROP_US);
    const bool accepted = ls_radio_holders_set(&l->bg, task, take);
    if (!on) {
        const uint32_t had = ls_radio_claims_peek(&l->claims, task, now, BG_QUIET_US);
        ls_radio_claims_release(&l->claims, task, now, had && bg_newer(l, task, had, now));
    }
    bg_reap(l, now);
    const bool owns = take && l->bg.count == 1 && ls_radio_holders_owns(&l->bg, task) && !l->hold_svc;
    portEXIT_CRITICAL(&s_lock);
    wake(r);
    return accepted && (!on || (owns && paused(r)));
}

static bool svc_contested(const ls_radio_t *r)
{
    const lease_t *l = &r->l;
    return l->hold_fg || l->hold_bg || l->blocked ||
           (occupant_running(r) && (l->front ||
                                    (l->want_until && esp_timer_get_time() < l->want_until)));
}

bool ls_radio_hold_svc(ls_radio_t *r, bool on)
{
    if (!r) return false;
    const uintptr_t task = current();
    portENTER_CRITICAL(&s_lock);
    const bool take = on && !svc_contested(r);
    const bool accepted = ls_radio_holders_set(&r->l.svc, task, take);
    update(&r->l);
    const bool owns = take && ls_radio_holders_owns(&r->l.svc, task);
    portEXIT_CRITICAL(&s_lock);
    wake(r);
    return accepted && (!on || (owns && paused(r)));
}

bool ls_radio_held_svc(ls_radio_t *r)
{
    if (!r) return false;
    const uintptr_t task = current();
    portENTER_CRITICAL(&s_lock);
    const bool owns = ls_radio_holders_owns(&r->l.svc, task) && !svc_contested(r);
    portEXIT_CRITICAL(&s_lock);
    return owns && paused(r);
}

bool ls_radio_svc_yield(ls_radio_t *r) { return r && svc_contested(r); }

bool ls_radio_wanted(ls_radio_t *r)
{
    if (!r) return false;
    lease_t *l = &r->l;
    if (l->hold_fg || l->blocked || wants(l)) return true;
    const uintptr_t task = current();
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    bool holds = false;
    for (unsigned i = 0; i < l->bg.count; i++) holds |= l->bg.task[i] == task;
    const uint32_t mine = ls_radio_claims_touch(&l->claims, task, now, BG_QUIET_US, holds);
    const bool newer = ls_radio_claims_dropped(&l->claims, task, now, BG_DROP_US) ||
                       (mine && bg_newer(l, task, mine, now));
    portEXIT_CRITICAL(&s_lock);
    return newer;
}

bool ls_radio_bg(ls_radio_t *r) { return r && r->l.hold_bg; }
bool ls_radio_held_fg(ls_radio_t *r) { return r && r->l.hold_fg; }
bool ls_radio_svc_holds(ls_radio_t *r) { return r && r->l.hold_svc; }

void ls_radio_front(ls_radio_t *r, bool on)
{
    if (!r) return;
    r->l.front = on;
    wake(r);
}

bool ls_radio_front_wanted(ls_radio_t *r) { return r && r->l.front; }

void ls_radio_bg_allow(ls_radio_t *r, bool on)
{
    if (!r) return;
    if (on) r->l.want_until = 0;
    if (r->l.bg_allowed == on) return;
    r->l.bg_allowed = on;
    wake(r);
}

bool ls_radio_bg_allowed(ls_radio_t *r) { return !r || r->l.bg_allowed; }

void ls_radio_block(ls_radio_t *r, bool on)
{
    if (!r) return;
    portENTER_CRITICAL(&s_lock);
    r->l.blocked = on;
    update(&r->l);
    portEXIT_CRITICAL(&s_lock);
    wake(r);
}

bool ls_radio_blocked(ls_radio_t *r) { return r && r->l.blocked; }

bool ls_radio_occupied(ls_radio_t *r) { return r && occupant_running(r); }
bool ls_radio_claimed(ls_radio_t *r) { return r && r->l.hold; }
void ls_radio_paused(ls_radio_t *r, bool p) { if (r) r->l.acked = p; }
bool ls_radio_occupant_paused(ls_radio_t *r) { return r && r->l.acked; }

void ls_radio_want_for(ls_radio_t *r, int64_t us)
{
    if (r) r->l.want_until = us > 0 ? esp_timer_get_time() + us : 0;
}

int64_t ls_radio_want_until(ls_radio_t *r) { return r ? r->l.want_until : 0; }

void ls_radio_holders_copy(ls_radio_t *r, ls_radio_holders_t *fg, ls_radio_holders_t *bg)
{
    if (fg) memset(fg, 0, sizeof(*fg));
    if (bg) memset(bg, 0, sizeof(*bg));
    if (!r) return;
    portENTER_CRITICAL(&s_lock);
    if (fg) *fg = r->l.fg;
    if (bg) *bg = r->l.bg;
    portEXIT_CRITICAL(&s_lock);
}

void ls_radio_reap(ls_radio_t *r)
{
    if (!r || !r->l.hold_bg) return;
    portENTER_CRITICAL(&s_lock);
    bg_reap(&r->l, esp_timer_get_time());
    portEXIT_CRITICAL(&s_lock);
}

__attribute__((weak)) bool ls_radio_remote_up(int n, char *name, size_t len)
{
    (void)n;
    if (name && len) name[0] = '\0';
    return false;
}

static const char *mode_of(const ls_radio_lora_t *lora)
{
    return lora->modes_active() ? "Mode S" : lora->ook_active() ? "OOK" :
           lora->fsk_active() ? "FSK" : lora->scanning() ? "scan" : "LoRa";
}

void ls_radio_info(ls_radio_t *r, ls_radio_info_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!r) return;
    const radio_decl_t *d = &DECL[r->index];
    snprintf(out->name, sizeof(out->name), "%s", d->name);
    snprintf(out->bus, sizeof(out->bus), "%s", d->bus);
    out->via = ls_radio_via(r);
    out->remote = d->remote;
    out->job = r->job;
    out->occupied = occupant_running(r);
    portENTER_CRITICAL(&s_lock);
    const uintptr_t owner = r->l.bg.count ? r->l.bg.task[0] : r->l.fg.count ? r->l.fg.task[0] :
                            r->l.svc.count ? r->l.svc.task[0] : 0;
    out->held = r->l.hold;
    out->blocked = r->l.blocked;
    snprintf(out->owner, sizeof(out->owner), "%s", owner ? pcTaskGetName((TaskHandle_t)owner) :
             out->occupied ? ls_radio_job_name(r->job) : "none");
    portEXIT_CRITICAL(&s_lock);
    if (d->lora && (!r->index || r->job != LS_RADIO_JOB_NONE)) {
        snprintf(out->chip, sizeof(out->chip), "%s", d->lora->chip_name());
        out->present = d->lora->present();
        out->receiving = d->lora->is_receiving();
        out->transmitting = d->lora->is_transmitting();
        snprintf(out->mode, sizeof(out->mode), "%s", mode_of(d->lora));
        return;
    }
    if (d->remote) {
        char name[16];
        out->present = ls_radio_remote_up(r->index - LS_RADIOS_LOCAL, name, sizeof(name));
        snprintf(out->chip, sizeof(out->chip), "%s", out->present && name[0] ? name : "none");
        snprintf(out->mode, sizeof(out->mode), "%s", out->present ? "app on" : "off");
        return;
    }
#if LS_RADIOS_LRB
    out->present = lrb_ready();
    snprintf(out->chip, sizeof(out->chip), "%s", out->present ? "LR2021" : "none");
    out->receiving = lrb_uat_running();
    snprintf(out->mode, sizeof(out->mode), "%s", out->receiving ? "UAT" : "idle");
    if (!owner && out->receiving) snprintf(out->owner, sizeof(out->owner), "UAT for AIR");
#else
    snprintf(out->chip, sizeof(out->chip), "none");
    snprintf(out->mode, sizeof(out->mode), "idle");
#endif
}
