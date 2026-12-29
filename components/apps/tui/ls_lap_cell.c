/* See ls_lap_cell.h. Read only and receive only: an app starts and stops the
 * board's own search and copies what the book holds. */
#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_lap_cell.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if CONFIG_LS_C6_SDR
#include "c6_client.h"
#include "c6_sdr.h"
#include "../../lakeshark/apps/cell/cell_c6.h"
#endif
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
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static void lk(void) { portENTER_CRITICAL(&mux); }
static void ulk(void) { portEXIT_CRITICAL(&mux); }
static uint32_t ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
#define ROWS_ALLOC(b) heap_caps_malloc((b), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

bool ls_lap_cell_be_request(int band, uint32_t hz)
{
    cell_monitor_init();                /* its worker, once; the stack is in PSRAM */
    if (hz) return cell_monitor_request_app(CELL_LTE_CHANNEL,0,hz);
#if CONFIG_LS_C6_SDR
    if (band == LAP_CELL_C6_LTE || band == LAP_CELL_C6_NR)
        return cell_monitor_request_app(band == LAP_CELL_C6_NR ? CELL_C6_NR : CELL_C6, 0, 0);
#endif
    return cell_monitor_request_app(band < 0 ? CELL_LTE_COMMON : CELL_LTE, band < 0 ? 0 : (unsigned)band, 0);
}
void ls_lap_cell_be_stop(void) { cell_monitor_stop_app(); }
void ls_lap_cell_be_state(ls_lap_cell_state_t *out)
{
    static EXT_RAM_BSS_ATTR cell_status_t s[2];         /* the screen's and the worker's */
    cell_status_t *c = &s[ls_lap_api_inside() ? 0 : 1];
    cell_monitor_get(c);
    memset(out, 0, sizeof(*out));
    if (cell_monitor_receiver_closing()) {
        out->busy = out->receiver = true;
        out->phase = LAP_CELL_WAITING;
        snprintf(out->text,sizeof(out->text),"Receiver closing");
        return;
    }
    out->receiver = cell_monitor_receiver() != CELL_RX_NONE;
#if CONFIG_LS_C6_SDR
    ls_c6_sdr_status_t rx;
    ls_c6_sdr_status(&rx);
    out->receiver |= rx.registered;
#endif
    out->busy = c->busy;
    if (!c->lte && c->busy) { snprintf(out->text, sizeof(out->text), "CELL WATCH is measuring power"); return; }
    out->failed = c->failed;
    if (c->no_decoder) out->receiver = false;       /* nobody holds it: waiting for a turn is no use */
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
static struct { atomic_bool on, stopping; uint32_t seq, again_ms; bool wait; } run;
static void (*wake_io)(void);
void ls_lap_cell_set_wake(void (*wake)(void)) { wake_io = wake; }

bool ls_lap_cell_wanted(void) { return want.on; }

static bool may(void) { return ls_lap_granted() & LAP_CAP_RADIO_RX; }

/* An app's band index counts the rows an RTL-SDR reaches, in the table's order:
   the first eleven are the rows themselves, and a new one only adds an index. */
static int row_of(int index)
{
    for (unsigned r = 0; index >= 0 && r < cell_band_total; r++) if (cell_row_rtl(r) && !index--) return (int)r;
    return -1;
}
static int index_of(int row)
{
    int n = 0;
    if (row < 0 || !cell_row_rtl((unsigned)row)) return -1;
    while (row--) n += cell_row_rtl((unsigned)row);
    return n;
}
int lap_cell_bands(lap_cell_band_t *out, int max)
{
    if (!ls_lap_api_inside() || !out || max <= 0) return LAP_RX_EINVAL;
    int n = 0;
    while (n < max && row_of(n) >= 0) n++;
    if (!ls_lap_api_readable(out, sizeof(*out) * (size_t)n)) return LAP_RX_EINVAL;
    for (int at = 0; at < n; at++) {
        const int i = row_of(at);
        unsigned first, last;
        cell_band_earfcns((unsigned)i, &first, &last);
        lap_cell_band_t *o = &out[at];
        memset(o, 0, sizeof(*o));
        o->size = sizeof(*o); o->version = 1;
        o->band = cell_bands[i].band; o->index = (uint16_t)at;
        o->low_hz = cell_bands[i].low; o->high_hz = cell_bands[i].high;
        o->first_earfcn = first; o->last_earfcn = last;
        snprintf(o->region, sizeof(o->region), "%s",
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
        bool high = false;
#if CONFIG_LS_C6_SDR
        high = cell_c6_lte_hz(hz);
#endif
        if (!high && (row < 0 || !cell_row_rtl((unsigned)row) || !cell_hz_to_earfcn((unsigned)row, hz, NULL))) return LAP_RX_ERANGE;
        band = row;
    } else {
        if (band == LAP_CELL_C6_LTE || band == LAP_CELL_C6_NR) {
#if !CONFIG_LS_C6_SDR
            return LAP_RX_ENODEV;
#endif
        } else if (band != LAP_CELL_ALL_BANDS && (band = row_of(band)) < 0) return LAP_RX_ERANGE;
    }
    ls_lap_cell_state_t s;
    ls_lap_cell_be_state(&s);
    if (!s.receiver) return LAP_RX_ENODEV;
    const int me = (int)ls_lap_context_index();
    int rc = LAP_RX_OPENING;
    lk();
    if (want.slot >= 0 && want.slot != me && want.on) rc = LAP_RX_EBUSY;
    else {
        want.slot = me; want.on = true; want.band = band; want.hz = hz;
        want.keep = (hz && hz < 1950000000u) || (flags & LAP_CELL_KEEP_GOING);
        want.ended = LAP_RX_OPENING; want.seq++;
    }
    ulk();
    if (rc == LAP_RX_OPENING && wake_io) wake_io();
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
    lap_c6_stop();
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
    if (ls_lap_cell_be_request(band, hz)) {
        lk();
        const bool abandoned = want.seq != seq;
        run.seq = seq; run.stopping = abandoned; run.on = true;
        ulk();
        if (abandoned) ls_lap_cell_be_stop();
    }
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
    out->band = (int16_t)(s.busy ? index_of(s.band) : -1);
    out->hz = s.busy ? s.hz : 0;
    out->step = s.step; out->steps = s.steps;
    out->percent = s.steps ? (uint8_t)(s.step >= s.steps ? 100 : s.step * 100u / s.steps) : 0;
    out->found = s.found;
    out->elapsed_ms = s.elapsed_ms;
    out->cells = (uint16_t)c.total; out->named = (uint16_t)c.named; out->check = (uint16_t)c.why;
    out->serial = ls_lap_cell_be_revision();
    snprintf(out->text, sizeof(out->text), "%s", s.receiver ? s.text : "Plug in an RTL-SDR, or fit an LR2021");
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
    if (!(e->sources & CELL_BY_NR) && (own >= 0 || cell_bands_at(e->hz, -1, &row, 1))) {
        if (own >= 0) row = (unsigned)own;
        o->band = cell_bands[row].band;
        if (cell_hz_to_earfcn(row, e->hz, &ch)) o->earfcn = ch;
    }
    if(e->named && e->band)o->band=e->band;
    o->rb = e->n_rb; o->ports = e->ports;
    o->flags = (uint8_t)((e->named ? LAP_CELL_NAMED : 0) | (e->tdd ? LAP_CELL_TDD : 0) | (e->barred ? LAP_CELL_BARRED : 0) |
                         (e->fix ? LAP_CELL_POS : 0) | (e->sources & CELL_BY_HACKRF ? LAP_CELL_HIGH_RATE : 0) | (e->sources & CELL_BY_C6 ? LAP_CELL_C6 : 0) | (e->sources & CELL_BY_NR ? LAP_CELL_NR : 0));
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

#if !defined(ESP_PLATFORM) && !CONFIG_LS_C6_SDR
#include "ls_lap_c6_sim.h"
#endif

int lap_c6_start(const lap_c6_plan_t *plan)
{
    if(!ls_lap_api_inside() || !may())return LAP_RX_EACCES;
    if(!plan || !ls_lap_api_readable(plan,sizeof(*plan)))return LAP_RX_EINVAL;
#if CONFIG_LS_C6_SDR || !defined(ESP_PLATFORM)
    return ls_c6_request((int)ls_lap_context_index(),plan);
#else
    return LAP_RX_ENODEV;
#endif
}
int lap_c6_read(int16_t *iq,unsigned cap,lap_c6_look_t *out)
{
    if(!ls_lap_api_inside() || !may())return LAP_RX_EACCES;
    if(!iq || !out || cap<LAP_C6_PAIRS || !ls_lap_api_readable(iq,4*LAP_C6_PAIRS) ||
       !ls_lap_api_readable(out,sizeof(*out)))return LAP_RX_EINVAL;
#if CONFIG_LS_C6_SDR || !defined(ESP_PLATFORM)
    return ls_c6_poll((int)ls_lap_context_index(),iq,out);
#else
    return LAP_RX_ENODEV;
#endif
}
int lap_c6_tx(const lap_c6_tx_t *p)
{
    if(!ls_lap_api_inside() || !(ls_lap_granted() & LAP_CAP_RADIO_TX))return LAP_RX_EACCES;
    if(!p || !ls_lap_api_readable(p,sizeof(*p)))return LAP_RX_EINVAL;
    lap_c6_tx_t plan=*p;
    if(plan.listen && !may())return LAP_RX_EACCES;
#if CONFIG_LS_C6_SDR || !defined(ESP_PLATFORM)
    return ls_c6_send((int)ls_lap_context_index(),&plan);
#else
    return LAP_RX_ENODEV;
#endif
}
int lap_c6_result(lap_c6_result_t *out)
{
    if(!ls_lap_api_inside() || !(ls_lap_granted() & LAP_CAP_RADIO_TX))return LAP_RX_EACCES;
    if(!out || !ls_lap_api_readable(out,sizeof(*out)))return LAP_RX_EINVAL;
#if CONFIG_LS_C6_SDR || !defined(ESP_PLATFORM)
    return ls_c6_result((int)ls_lap_context_index(),out);
#else
    return LAP_RX_ENODEV;
#endif
}
void lap_c6_stop(void)
{
#if CONFIG_LS_C6_SDR || !defined(ESP_PLATFORM)
    ls_c6_close((int)ls_lap_context_index());
#endif
}
