/* See ls_lap_cell.h. Read only and receive only: an app starts and stops the
 * board's own search and copies what the book holds. */
#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_lap_cell.h"
#include "ls_lap_api.h"
#include "ls_lap_context.h"
#include "ls_lap_radio.h"
#include "../../lakeshark/apps/cell/cell_core.h"
#include "ls_textpack.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(lap_cell_band_t) == 36 && sizeof(lap_cell_status_t) == 100 &&
               sizeof(lap_cell_net_t) == 6 && sizeof(lap_cell_t) == 120 && sizeof(lap_cell_level_t) == 8, "lap_cell_* is app ABI");

#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
#include "../../lakeshark/apps/cell/cell_monitor.h"
#include "../../lakeshark/apps/cell/cell_store.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "radio_endpoint.h"
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static void lk(void) { portENTER_CRITICAL(&mux); }
static void ulk(void) { portEXIT_CRITICAL(&mux); }
static uint32_t ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
#define ROWS_ALLOC(b) heap_caps_malloc((b), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

bool ls_lap_cell_be_request(int band, uint32_t hz)
{
    cell_monitor_init();                /* its worker, once; the stack is in PSRAM */
    if (hz) return cell_monitor_request_channel(hz);
    return cell_monitor_request(band < 0 ? CELL_LTE_ALL : CELL_LTE, band < 0 ? 0 : (unsigned)band, false);
}
void ls_lap_cell_be_stop(void) { cell_monitor_stop(); }
/* The registry may be busy, with the dongle waking or another app reading:
   what it said last holds then, and only the first answer is waited for. */
static bool receiver_here(void)
{
    static volatile bool asked, here;
    ls_radio_endpoint_info_t info;
    const ls_radio_err_t rc = ls_radio_endpoint_get_within(LS_RADIO_ENDPOINT_RTL_USB, &info, asked ? 0 : 20);
    if (rc == LS_RADIO_ERR_BUSY) return !asked || here;
    here = rc == LS_RADIO_OK && info.present;
    asked = true;
    return here;
}
void ls_lap_cell_be_state(ls_lap_cell_state_t *out)
{
    static EXT_RAM_BSS_ATTR cell_status_t s[2];         /* the screen's and the worker's */
    cell_status_t *c = &s[ls_lap_api_inside() ? 0 : 1];
    cell_monitor_get(c);
    memset(out, 0, sizeof(*out));
    out->receiver = receiver_here();
    out->busy = c->busy;
    if (!c->lte && c->busy) { snprintf(out->text, sizeof(out->text), "CELL WATCH is measuring power"); return; }
    out->failed = c->failed;
    out->phase = !c->busy ? LAP_CELL_IDLE : c->phase == CELL_PH_OCCUPANCY ? LAP_CELL_POWER :
                 c->phase == CELL_PH_MIB ? LAP_CELL_READING : LAP_CELL_LISTENING;
    out->band = (uint8_t)c->band;
    out->hz = c->frequency;
    out->elapsed_ms = c->scan_ms;
    out->step = (uint16_t)c->tune; out->steps = (uint16_t)c->tunes;
    out->found = (uint16_t)c->lte_count;
    snprintf(out->text, sizeof(out->text), "%.63s", c->message);
}
unsigned ls_lap_cell_be_list(int order, int show, cell_entry_t *out, unsigned max) { return cell_store_list(order, show, out, max); }
unsigned ls_lap_cell_be_levels(uint16_t id, cell_sample_t *out, unsigned max) { return cell_store_levels(id, out, max); }
uint32_t ls_lap_cell_be_revision(void) { return cell_store_revision(); }
uint32_t ls_lap_cell_be_uptime(void) { return cell_store_uptime(); }
cell_counts_t ls_lap_cell_be_counts(void) { return cell_store_counts(0); }
#else
uint32_t ls_lap_av_now(void);
static void lk(void) {}
static void ulk(void) {}
static uint32_t ms(void) { return ls_lap_av_now(); }
#define ROWS_ALLOC(b) malloc(b)
#endif

/* What the app wants, set on the screen task, and what the worker did of it. */
static struct {
    int slot;                   /* whose, -1 nobody's */
    bool on, keep;
    int band; uint32_t hz;
    uint32_t seq;
    int ended;                  /* of the last search: 0 done, or a LAP_RX_E* */
} want = { .slot = -1 };
static struct { bool on, stopping; uint32_t seq, again_ms; bool wait; } run;       /* worker's */
static void (*wake_io)(void);
void ls_lap_cell_set_wake(void (*wake)(void)) { wake_io = wake; }

bool ls_lap_cell_wanted(void) { return want.on; }

static bool may(void) { return ls_lap_granted() & LAP_CAP_RADIO_RX; }

int lap_cell_bands(lap_cell_band_t *out, int max)
{
    if (!ls_lap_api_inside() || !out || max <= 0) return LAP_RX_EINVAL;
    int n = (int)cell_band_count < max ? (int)cell_band_count : max;
    if (!ls_lap_api_readable(out, sizeof(*out) * (size_t)n)) return LAP_RX_EINVAL;
    for (int i = 0; i < n; i++) {
        unsigned first, last;
        cell_band_earfcns((unsigned)i, &first, &last);
        memset(&out[i], 0, sizeof(out[i]));
        out[i].size = sizeof(out[i]); out[i].version = 1;
        out[i].band = cell_bands[i].band; out[i].index = (uint16_t)i;
        out[i].low_hz = cell_bands[i].low; out[i].high_hz = cell_bands[i].high;
        out[i].first_earfcn = first; out[i].last_earfcn = last;
        snprintf(out[i].region, sizeof(out[i].region), "%s",
                 cell_bands[i].band == 28 ? "APT 700" : cell_bands[i].band == 20 ? "Europe" :
                 cell_bands[i].band == 8 ? "Europe+" : cell_bands[i].band == 5 ? "Americas" : "US");
    }
    return n;
}

int lap_cell_start(int band, uint32_t hz, uint32_t flags)
{
    if (!ls_lap_api_inside() || (flags & ~(uint32_t)LAP_CELL_KEEP_GOING)) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    if (hz) {
        const int row = cell_band_for_hz(hz);
        if (row < 0 || row >= (int)cell_band_count || !cell_hz_to_earfcn((unsigned)row, hz, NULL)) return LAP_RX_ERANGE;
        band = row;
    } else if (band < LAP_CELL_ALL_BANDS || band >= (int)cell_band_count) return LAP_RX_ERANGE;
    ls_lap_cell_state_t s;
    ls_lap_cell_be_state(&s);
    if (!s.receiver) return LAP_RX_ENODEV;
    const int me = (int)ls_lap_context_index();
    int rc = LAP_RX_OPENING;
    lk();
    if (want.slot >= 0 && want.slot != me && want.on) rc = LAP_RX_EBUSY;
    else {
        want.slot = me; want.on = true; want.band = band; want.hz = hz;
        want.keep = hz || (flags & LAP_CELL_KEEP_GOING);
        want.ended = LAP_RX_OPENING; want.seq++;
    }
    ulk();
    if (!rc && wake_io) wake_io();
    return rc;
}

void lap_cell_stop(void)
{
    if (!ls_lap_api_inside()) return;
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index() && want.on;
    if (mine) { want.on = false; want.seq++; }
    ulk();
    if (mine && wake_io) wake_io();
}

void ls_lap_cell_end(void)
{
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index();
    const bool running = mine && run.on && !run.stopping;
    if (mine) { want.slot = -1; want.on = false; want.seq++; }
    ulk();
    /* The slot is not served again after this, so the worker is not asked. */
    if (running) ls_lap_cell_be_stop();
}

bool ls_lap_cell_service(void)
{
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index();
    const bool on = want.on, keep = want.keep;
    const int band = want.band; const uint32_t hz = want.hz, seq = want.seq;
    ulk();
    if (!mine || (!on && !run.on)) return false;
    ls_lap_cell_state_t s;
    ls_lap_cell_be_state(&s);
    if (run.on && s.busy) {
        if (run.seq != seq && !run.stopping) { ls_lap_cell_be_stop(); run.stopping = true; }
        return true;
    }
    if (run.on) {
        run.on = false;
        if (run.seq == seq) {
            const int ended = s.failed ? (s.receiver ? LAP_RX_EBUSY : LAP_RX_ENODEV) : 0;
            run.wait = ended != 0; run.again_ms = ms() + 3000;
            lk();
            if (want.seq == seq) { want.ended = ended; if (!keep) want.on = false; }
            ulk();
            if (!keep) return false;
        }
    }
    if (!on || s.busy) return on;               /* another search is letting go */
    if (run.wait && run.seq == seq && (int32_t)(ms() - run.again_ms) < 0) return true;
    run.wait = false;
    if (ls_lap_cell_be_request(band, hz)) { run.on = true; run.stopping = false; run.seq = seq; }
    return true;
}

uint32_t lap_cell_serial(void) { return ls_lap_api_inside() && may() ? ls_lap_cell_be_revision() : 0; }

int lap_cell_status(lap_cell_status_t *out)
{
    if (!ls_lap_api_inside() || !ls_lap_api_readable(out, sizeof(*out))) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    ls_lap_cell_state_t s;
    ls_lap_cell_be_state(&s);
    const cell_counts_t c = ls_lap_cell_be_counts();
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out); out->version = 1;
    lk();
    const bool mine = want.slot == (int)ls_lap_context_index();
    const bool on = mine && want.on;
    out->ended = (int16_t)(mine ? want.ended : 0);
    ulk();
    out->mine = on;
    out->receiver = s.receiver;
    out->state = s.phase;
    if (on && !s.busy) out->state = LAP_CELL_WAITING;
    out->band = s.busy ? s.band : -1;
    out->hz = s.busy ? s.hz : 0;
    out->step = s.step; out->steps = s.steps;
    out->percent = s.steps ? (uint8_t)(s.step >= s.steps ? 100 : s.step * 100u / s.steps) : 0;
    out->found = s.found;
    out->elapsed_ms = s.elapsed_ms;
    out->cells = (uint16_t)c.total; out->named = (uint16_t)c.named; out->check = (uint16_t)c.why;
    out->serial = ls_lap_cell_be_revision();
    snprintf(out->text, sizeof(out->text), "%s", s.receiver ? s.text : "Plug in an RTL-SDR to search");
    return 0;
}

static void copy_net(lap_cell_net_t *o, const lte_plmn_t *p)
{
    o->mcc = p->mcc; o->mnc = p->mnc; o->mnc_digits = p->mnc_digits; o->reserved = 0;
}
static void copy_cell(lap_cell_t *o, const cell_entry_t *e, uint32_t up)
{
    memset(o, 0, sizeof(*o));
    o->size = sizeof(*o); o->version = 1;
    o->id = e->id; o->pci = e->pci; o->hz = e->hz;
    unsigned row, ch;
    o->earfcn = UINT32_MAX;
    const int own = e->band ? cell_band_row(e->band, e->hz) : -1;
    if (own >= 0 || cell_bands_at(e->hz, -1, &row, 1)) {
        if (own >= 0) row = (unsigned)own;
        o->band = cell_bands[row].band;
        if (cell_hz_to_earfcn(row, e->hz, &ch)) o->earfcn = ch;
    }
    o->rb = e->n_rb; o->ports = e->ports;
    o->flags = (uint8_t)((e->named ? LAP_CELL_NAMED : 0) | (e->tdd ? LAP_CELL_TDD : 0) | (e->barred ? LAP_CELL_BARRED : 0) |
                         (e->fix ? LAP_CELL_POS : 0) | (e->sources & CELL_BY_HACKRF ? LAP_CELL_HIGH_RATE : 0));
    if (e->named) {
        o->nets = e->plmns < LAP_CELL_NETS ? e->plmns : LAP_CELL_NETS;
        for (int i = 0; i < o->nets; i++) copy_net(&o->net[i], &e->plmn[i]);
        o->area = e->tac; o->cell_id = e->eci;
    }
    cell_entry_name(e, o->name, sizeof(o->name));
    o->check = e->why;
    o->level_tenths = e->level10 == CELL_LEVEL_NONE ? INT16_MIN : e->level10;
    o->best_tenths = e->best10 == CELL_LEVEL_NONE ? INT16_MIN : e->best10;
    o->looks = e->looks;
    o->first_unix = e->first; o->last_unix = e->last;
    o->age_s = e->heard ? up - e->heard : UINT32_MAX;
    if (e->fix) { o->lat = e->lat6 / 1e6; o->lon = e->lon6 / 1e6; }
}

int lap_cells(lap_cell_t *out, int max, size_t size, uint32_t view)
{
    const uint32_t order = view & 3u, show = view >> 4;
    if (!ls_lap_api_inside() || max <= 0 || size < sizeof(lap_cell_t) || size > 1024 || (view & ~0x33u) ||
        order > CELL_ORDER_CHANNEL || show > CELL_SHOW_WHY) return LAP_RX_EINVAL;
    if (max > CELL_BOOK_MAX) max = CELL_BOOK_MAX;
    if (!ls_lap_api_readable(out, size * (size_t)max)) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    cell_entry_t *rows = ROWS_ALLOC(sizeof(*rows) * (size_t)max);
    if (!rows) return LAP_RX_ENOMEM;
    const unsigned n = ls_lap_cell_be_list((int)order, (int)show, rows, (unsigned)max);
    const uint32_t up = ls_lap_cell_be_uptime();
    for (unsigned i = 0; i < n; i++) copy_cell((lap_cell_t *)((char *)out + i * size), &rows[i], up);
    free(rows);
    return (int)n;
}

int lap_cell_levels(uint32_t id, lap_cell_level_t *out, int max)
{
    if (!ls_lap_api_inside() || max <= 0 || id > UINT16_MAX) return LAP_RX_EINVAL;
    if (max > 1024) max = 1024;
    if (!ls_lap_api_readable(out, sizeof(*out) * (size_t)max)) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    cell_sample_t *rows = ROWS_ALLOC(sizeof(*rows) * (size_t)max);
    if (!rows) return LAP_RX_ENOMEM;
    const unsigned n = ls_lap_cell_be_levels((uint16_t)id, rows, (unsigned)max);
    const uint32_t up = ls_lap_cell_be_uptime();
    for (unsigned i = 0; i < n; i++)
        out[i] = (lap_cell_level_t){ .age_s = up - rows[i].uptime_s,
                                     .level_tenths = rows[i].level10 == CELL_LEVEL_NONE ? INT16_MIN : rows[i].level10 };
    free(rows);
    return (int)n;
}

int lap_cell_check_text(uint32_t id, uint32_t bit, char *out, size_t cap)
{
    if (!ls_lap_api_inside() || !bit || (bit & (bit - 1)) || bit > CELL_WHY_NEIGHBOURS || !cap || cap > 1024 ||
        !ls_lap_api_readable(out, cap)) return LAP_RX_EINVAL;
    if (!may()) return LAP_RX_EACCES;
    out[0] = 0;
    cell_entry_t *rows = ROWS_ALLOC(sizeof(*rows) * CELL_BOOK_MAX);
    if (!rows) return LAP_RX_ENOMEM;
    int rc = 0;
    const unsigned n = ls_lap_cell_be_list(CELL_ORDER_NEWEST, CELL_SHOW_WHY, rows, CELL_BOOK_MAX);
    for (unsigned i = 0; i < n; i++)
        if (rows[i].id == id && (rows[i].why & bit)) { cell_why_text(&rows[i], bit, out, cap); rc = 1; break; }
    free(rows);
    return rc;
}

const char *lap_cell_operator(uint16_t mcc, uint16_t mnc, int mnc_digits)
{
    const lte_plmn_t p = { .mcc = mcc, .mnc = mnc, .mnc_digits = (uint8_t)mnc_digits };
    return cell_operator(&p);
}
