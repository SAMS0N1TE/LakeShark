/* lap_cell_* on the PC: made-up cells in a real book (cell_book.c), found
 * by a walk that keeps the board's pace. Nothing is received. The levels
 * swing with the simulated compass, so an app can be turned around.
 * LAPSIM_RADIO=none, or a kind that is not an RTL-SDR, leaves the receiver out;
 * LAPSIM_SCRIPT cellrx=0|1 unplugs and plugs it, cellair=0|1 leaves no mast to hear. */
#include "ls_lap_cell.h"
#include "ls_lap_sys.h"
#include "../../components/lakeshark/apps/cell/cell_core.h"
#include "../../app-sdk/include/lakeshark_app.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint32_t ls_lap_av_now(void);

static const struct { uint32_t hz; uint16_t pci; int16_t level; uint16_t az; uint8_t rb, ports; uint16_t mcc, mnc, tac; uint32_t eci; } MASTS[] = {
    { 740000000, 95, -742, 40, 50, 4, 310, 410, 4120, 17945873 },
    { 740000000, 235, -896, 300, 50, 4, 310, 410, 4120, 17945872 },
    { 763000000, 266, -811, 40, 50, 4, 313, 100, 4120, 17946029 },
    { 751000000, 140, -787, 205, 50, 4, 311, 480, 24680, 12929282 },
    { 732500000, 207, -958, 120, 25, 2, 311, 580, 13570, 76876801 },
    { 886500000, 140, -871, 205, 50, 4, 311, 480, 24680, 12929307 },
    { 623000000, 212, -902, 260, 100, 2, 310, 260, 11305, 30771234 },
    { 881500000, 61, -1012, 120, 0, 0, 0, 0, 0, 0 },
};
#define MASTS_N (sizeof(MASTS) / sizeof(MASTS[0]))
#define LOOK_MS 400u
static cell_entry_t room[CELL_BOOK_MAX];
static cell_sample_t levels[CELL_BOOK_SAMPLES];
static cell_book_t book;
static bool deaf;
static struct { bool on, stop, all, out; int row; uint32_t hz, t0, last, looks; uint16_t step, steps, found; } S;

static cell_book_t *the_book(void)
{
    if (!book.max) { cell_book_init(&book, room, CELL_BOOK_MAX); cell_book_samples(&book, levels, CELL_BOOK_SAMPLES); }
    return &book;
}

void ls_lap_cell_sim_rtl_broadcast(uint32_t hz, const cell_heard_t *heard)
{
    const cell_place_t at = { .hz = hz, .uptime_s = ls_lap_av_now()/1000 + 1, .source = CELL_BY_RTL };
    cell_book_look(the_book(), &at, heard, 1, NULL);
}
static bool receiver(void)
{
    const char *r = getenv("LAPSIM_RADIO");
    return !S.out && !(r && strcmp(r, "sim") && strcmp(r, "rtl"));
}
bool ls_lap_cell_sim_step(const char *c)
{
    int v;
    if (sscanf(c, "cellair=%d", &v) == 1) { deaf = !v; return true; }
    if (sscanf(c, "cellrx=%d", &v) != 1) return false;
    S.out = !v;
    return true;
}
static void look(uint32_t hz, uint32_t now)
{
    cell_heard_t heard[4]; lte_sib1_t sib[4];
    unsigned n = 0;
    lap_motion_t m;
    memset(&m, 0, sizeof(m)); m.heading = -1;
    ls_lap_sys_host_t *h = ls_lap_sys_host();
    if (h->motion) m = h->m;
    for (unsigned i = 0; i < MASTS_N && n < 4 && !deaf; i++) {
        if (MASTS[i].hz != hz) continue;
        float l = MASTS[i].level + 15.0f * sinf((float)(S.looks + i * 7) * 0.35f);
        if (m.heading >= 0) l += 80.0f * cosf((m.heading - MASTS[i].az) * 0.0174533f);
        memset(&sib[n], 0, sizeof(sib[n]));
        sib[n].plmns = MASTS[i].mcc ? 1 : 0;
        sib[n].plmn[0] = (lte_plmn_t){ .mcc = MASTS[i].mcc, .mnc = MASTS[i].mnc, .mnc_digits = 3 };
        sib[n].cell_id = MASTS[i].eci; sib[n].tac = MASTS[i].tac;
        heard[n] = (cell_heard_t){ .pci = MASTS[i].pci, .level10 = (int16_t)l, .n_rb = MASTS[i].rb, .ports = MASTS[i].ports,
                                   .mib_sure = MASTS[i].rb != 0, .sib1 = MASTS[i].mcc ? &sib[n] : NULL };
        n++;
    }
    const uint32_t up = now / 1000 + 1;
    const cell_place_t at = { .hz = hz, .unix_s = 1766448000u + up, .uptime_s = up, .source = CELL_BY_HACKRF, .fix = true,
                              .lat6 = 40307900, .lon6 = -73454400 };
    cell_book_look(the_book(), &at, heard, n, NULL);
    S.found = (uint16_t)(S.found + n);
    S.looks++;
}
static int next_row(int r)
{
    uint8_t rows[32];
    const unsigned n = cell_region_walk(cell_region(), CELL_REACH_RTL, rows);
    for (unsigned i = 0; i < n; i++) if (r == (i ? rows[i-1] : -1)) return rows[i];
    return -1;
}
/* The channels of a band that carry anything here, and one that does not. */
static unsigned channels(int row, uint32_t *out)
{
    unsigned n = 0;
    for (unsigned i = 0; i < MASTS_N; i++) {
        bool have = MASTS[i].hz < cell_bands[row].low || MASTS[i].hz >= cell_bands[row].high;
        for (unsigned k = 0; k < n; k++) have = have || out[k] == MASTS[i].hz;
        if (!have) out[n++] = MASTS[i].hz;
    }
    out[n++] = cell_bands[row].low + 5000000;
    return n;
}
static void advance(void)
{
    const uint32_t now = ls_lap_av_now();
    uint32_t ch[MASTS_N + 1];
    while (S.on && now - S.last >= LOOK_MS) {
        S.last += LOOK_MS;
        if (S.stop || !receiver()) { S.on = false; break; }
        if (S.hz) { S.step = S.steps = 1; S.found = 0; look(S.hz, S.last); continue; }
        S.steps = (uint16_t)channels(S.row, ch);
        if (S.step < S.steps) look(ch[S.step++], S.last);
        else if (S.all && next_row(S.row) >= 0) { S.row = next_row(S.row); S.step = 0; }
        else S.on = false;
    }
}
bool ls_lap_cell_be_request(int band, uint32_t hz)
{
    if (S.on) return false;
    const bool out = S.out;
    memset(&S, 0, sizeof(S));
    S.out = out; S.on = true; S.all = band < 0 && !hz; S.hz = hz;
    S.row = hz ? cell_band_for_hz(hz) : band < 0 ? next_row(-1) : band;
    S.t0 = S.last = ls_lap_av_now();
    return true;
}
void ls_lap_cell_be_stop(void) { S.stop = true; }
void ls_lap_cell_be_state(ls_lap_cell_state_t *o)
{
    advance();
    memset(o, 0, sizeof(*o));
    uint32_t ch[MASTS_N + 1];
    o->receiver = receiver(); o->busy = S.on; o->failed = !S.on && S.t0 && !receiver();
    o->band = (uint8_t)S.row; o->step = S.step; o->steps = S.steps; o->found = S.found;
    o->elapsed_ms = S.last - S.t0;
    if (S.on) {
        const unsigned n = channels(S.row, ch);
        o->hz = S.hz ? S.hz : ch[S.step < n ? S.step : n - 1];
        o->phase = !S.looks ? LAP_CELL_POWER : ls_lap_av_now() - S.last > LOOK_MS / 2 ? LAP_CELL_READING : LAP_CELL_LISTENING;
    }
    snprintf(o->text, sizeof(o->text), "%s", S.on ? "Simulated cells, nothing is received" : S.looks ? "Search done" : "Ready");
}
unsigned ls_lap_cell_be_list(int order, int show, cell_entry_t *out, unsigned max)
{
    static uint16_t index[CELL_BOOK_MAX];
    unsigned n = cell_book_list(the_book(), order, show, index, CELL_BOOK_MAX);
    if (n > max) n = max;
    for (unsigned i = 0; i < n; i++) out[i] = book.cell[index[i]];
    return n;
}
unsigned ls_lap_cell_be_levels(uint16_t id, cell_sample_t *out, unsigned max) { return cell_book_levels(the_book(), id, out, max); }
uint32_t ls_lap_cell_be_revision(void) { advance(); return book.revision; }
uint32_t ls_lap_cell_be_uptime(void) { return ls_lap_av_now() / 1000 + 1; }
cell_counts_t ls_lap_cell_be_counts(void) { return cell_book_counts(the_book(), 0); }
