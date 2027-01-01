#include "ls_tune_to.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "ls_action_signal.h"
#include "ls_app.h"
#include "ls_falls_range.h"
#include "ls_freq_lora.h"
#include "ls_freqs.h"
#include "ls_i18n.h"
#include "ls_lora.h"
#include "ls_picker.h"
#include "ls_radio_borrow_rules.h"
#include "ls_radio_borrow.h"
#include "radio_endpoint.h"
#include "ls_tui_screen.h"
#include "ls_slide.h"

enum { RUN_FREQS, RUN_CAPTURE, RUN_CHANNEL };
bool ls_freqs_tune_on(const ls_freq_t *e, ls_rsel_radio_t radio, char *msg, size_t n);

/* Offered between lo and hi (kHz), in the order they are shown; `likely`
   ones come before the plain receiver. */
static const struct {
    uint32_t lo, hi;
    uint8_t kind, mode, likely;
    const char *app, *label;
} OFFER[] = {
    { 1089000, 1091000, RUN_FREQS, LS_FM_ADSB, 1, "adsb", "ADS-B" },
    {  977000,  979000, RUN_FREQS, LS_FM_ADSB, 1, "adsb", "ADS-B" },
    {  161950,  162050, RUN_FREQS, LS_FM_AIS, 1, "fm", "AIS" },
    {  144350,  144850, RUN_FREQS, LS_FM_APRS, 1, "fm", "APRS" },
    {  129100,  131900, RUN_FREQS, LS_FM_ACARS, 1, "fm", "ACARS" },
    {  136600,  136990, RUN_FREQS, LS_FM_VDL2, 1, "fm", "VDL2" },
    {  929000,  932000, RUN_FREQS, LS_FM_POCSAG, 1, "fm", "PAGERS" },
    {  152000,  159000, RUN_FREQS, LS_FM_POCSAG, 0, "fm", "PAGERS" },
    {  450000,  470000, RUN_FREQS, LS_FM_POCSAG, 0, "fm", "PAGERS" },
    {  763000,  775000, RUN_FREQS, LS_FM_P25, 1, "p25", "P25" },
    {  851000,  869000, RUN_FREQS, LS_FM_P25, 1, "p25", "P25" },
    {  935000,  940000, RUN_FREQS, LS_FM_P25, 1, "p25", "P25" },
    {  300000,  348000, RUN_FREQS, LS_FM_OOK, 1, "subghz", "SUB-GHZ" },
    {  433050,  434790, RUN_FREQS, LS_FM_OOK, 1, "subghz", "SUB-GHZ" },
    {  868000,  870000, RUN_FREQS, LS_FM_OOK, 1, "subghz", "SUB-GHZ" },
    {  902000,  928000, RUN_FREQS, LS_FM_LORA, 1, "labs", "LORA LABS" },
    {  863000,  870000, RUN_FREQS, LS_FM_LORA, 1, "labs", "LORA LABS" },
    {  433050,  434790, RUN_FREQS, LS_FM_LORA, 1, "labs", "LORA LABS" },
    { 2404000, 2481000, RUN_CHANNEL, 0, 1, "zigbee", "ZIGBEE" },
    { 2400000, 2483500, RUN_FREQS, LS_FM_LORA, 1, "labs", "LORA LABS" },
    {  902000,  928000, RUN_FREQS, LS_FM_OOK, 1, "subghz", "SUB-GHZ" },
    {  136000,  174000, RUN_FREQS, LS_FM_P25, 0, "p25", "P25" },
    {  380000,  520000, RUN_FREQS, LS_FM_P25, 0, "p25", "P25" },
    {  387000,  464000, RUN_FREQS, LS_FM_OOK, 0, "subghz", "SUB-GHZ" },
    {       0, 4200000, RUN_CAPTURE, 0, 0, LS_TUNE_TO_DISSECT, "DISSECT" },
};
_Static_assert(sizeof(LS_TUNE_TO_DISSECT) <= sizeof(((ls_tune_to_t *)0)->app), "app id");

static int band_mode(uint32_t khz)
{
    if (khz < 1800) return LS_FM_AM;
    if (khz < 10000) return LS_FM_LSB;
    if (khz >= 26960 && khz <= 27410) return LS_FM_AM;
    if (khz < 29500) return LS_FM_USB;
    if (khz >= 87500 && khz <= 108000) return LS_FM_WFM;
    if (khz >= 108000 && khz < 137000) return LS_FM_AM;
    if (khz >= 225000 && khz < 400000) return LS_FM_AM;
    return LS_FM_NFM;
}

static ls_rsel_job_t job_of(int mode)
{
    switch (mode) {
    case LS_FM_P25: return LS_RSEL_P25;
    case LS_FM_POCSAG: return LS_RSEL_PAGER;
    case LS_FM_ACARS: case LS_FM_VDL2: return LS_RSEL_ACARS;
    case LS_FM_ADSB: return LS_RSEL_ADSB;
    case LS_FM_OOK: case LS_FM_FSK: return LS_RSEL_SUBGHZ_READ;
    case LS_FM_LORA: return LS_RSEL_LABS;
    default: return LS_RSEL_FM;
    }
}

/* The LoRa chip's own reach for a job that ls_rsel only asks "which chip". */
static bool chip_reaches(int mode, uint32_t hz)
{
    const uint32_t caps = ls_lora_caps();
    if (mode == LS_FM_LORA) return ls_lora_packet_rx_hz_ok(caps, hz) && hz <= 2500000000u;
    return ls_lora_rx_range_ok(caps, hz, hz);
}

/* The radio `mode` would run on: the one that heard the signal when it can do
   the job, else the one the app would take. LS_RSEL_NONE when none can. */
static ls_rsel_radio_t radio_for(int mode, uint32_t hz, ls_rsel_radio_t heard)
{
    const ls_rsel_job_t job = job_of(mode);
    const bool narrow = ls_freq_lora_carries(mode, hz);
    if (heard == LS_RSEL_SDR_RTL || heard == LS_RSEL_SDR_HACKRF || heard == LS_RSEL_LORA) {
        const bool here = !ls_rsel_absent(heard);
        ls_rsel_fm_context(hz, narrow);
        const bool can = here && !ls_rsel_cant(job, heard);
        ls_rsel_fm_context(155000000, true);
        if (can && (heard != LS_RSEL_LORA || (mode != LS_FM_OOK && mode != LS_FM_LORA) || chip_reaches(mode, hz))) return heard;
    }
    const ls_rsel_radio_t r = ls_rsel_hears(job, hz, narrow);
    if (r == LS_RSEL_LORA && (mode == LS_FM_OOK || mode == LS_FM_LORA) && !chip_reaches(mode, hz)) return LS_RSEL_NONE;
    return r;
}

/* A sweep owned by FALLS closes when the destination opens. */
static const char *holder(ls_rsel_radio_t r)
{
    static ls_rsel_hw_t hw;
    if (r != LS_RSEL_SDR_RTL && r != LS_RSEL_SDR_HACKRF) return NULL;
    ls_rsel_hw(&hw);
    const char *o = hw.sdr_owner[r == LS_RSEL_SDR_HACKRF];
    const ls_borrow_owner_t owner = ls_borrow_owner(o);
    return owner == LS_BORROW_OTHER || ls_radio_borrow_protected(o) ? o : NULL;
}

static bool add(ls_tune_to_t *out, int *n, int max, int kind, int mode, const char *app, const char *label,
                uint32_t hz, ls_rsel_radio_t heard)
{
    if (*n >= max || !ls_app_by_id(app)) return false;
    ls_tune_to_t t = { .kind = (uint8_t)kind, .mode = (uint8_t)mode };
    ls_rsel_radio_t r = heard;
    if (kind == RUN_FREQS) {
        r = radio_for(mode, hz, heard);
        if (r == LS_RSEL_NONE) return false;
    } else if (kind == RUN_CHANNEL) {
        r = LS_RSEL_LORA;
        if (ls_rsel_absent(r) || strcmp(ls_rsel_name(r), "LR2021")) return false;
    } else {
        /* DISSECT captures with whichever receiver covers it. */
        r = radio_for(LS_FM_NFM, hz, heard);
        if (r == LS_RSEL_NONE || (r != LS_RSEL_LORA && hz > 1766000000u)) return false;
    }
    snprintf(t.app, sizeof(t.app), "%s", app);
    snprintf(t.label, sizeof(t.label), "%s", label);
    snprintf(t.id, sizeof(t.id), "%s:%s", app, kind == RUN_FREQS ? ls_freq_mode_name(mode) : "");
    for (int i = 0; i < *n; i++) if (!strcmp(out[i].id, t.id)) return false;
    const char *who = holder(r);
    /* A tray key has eleven characters under its name, ten on the square screen. */
    if (who) {
        snprintf(t.detail, sizeof(t.detail), "busy: %.5s", who);
        snprintf(t.why, sizeof(t.why), "%s is in use by %s", ls_rsel_name(r), who);
    } else if (kind == RUN_CHANNEL)
        snprintf(t.detail, sizeof(t.detail), "channel %u", (unsigned)((hz - 2405000000u + 2500000u) / 5000000u + 11));
    else if (!strcmp(label, "RECEIVER")) snprintf(t.detail, sizeof(t.detail), ls_tui_is_square() ? "%s" : "%s %.7s", ls_freq_mode_name(mode), ls_rsel_name(r));
    else snprintf(t.detail, sizeof(t.detail), "%s", ls_rsel_name(r));
    t.busy = who != NULL;
    out[(*n)++] = t;
    return true;
}

static void receiver(ls_tune_to_t *out, int *n, int max, int mode, uint32_t hz, ls_rsel_radio_t heard)
{
    if (hz > 1766000000u) return;
    add(out, n, max, RUN_FREQS, mode, "fm", "RECEIVER", hz, heard);
}

int ls_tune_to_list(uint32_t hz, ls_rsel_radio_t heard, const char *last, ls_tune_to_t *out, int max)
{
    static const uint8_t PLAIN[] = { LS_FM_NFM, LS_FM_AM, LS_FM_WFM, LS_FM_USB, LS_FM_LSB };
    const uint32_t khz = hz / 1000;
    int n = 0;
    for (int likely = 1; likely >= 0; likely--) {
        for (unsigned i = 0; i < sizeof(OFFER) / sizeof(OFFER[0]); i++)
            if (OFFER[i].likely == likely && khz >= OFFER[i].lo && khz <= OFFER[i].hi)
                add(out, &n, max, OFFER[i].kind, OFFER[i].mode, OFFER[i].app, OFFER[i].label, hz, heard);
        if (likely) receiver(out, &n, max, band_mode(khz), hz, heard);
    }
    for (unsigned i = 0; i < sizeof(PLAIN); i++) receiver(out, &n, max, PLAIN[i], hz, heard);
    for (int i = 1; last && last[0] && i < n; i++) {
        if (strcmp(out[i].id, last)) continue;
        const ls_tune_to_t t = out[i];
        memmove(&out[1], &out[0], sizeof(t) * (size_t)i);
        out[0] = t;
        break;
    }
    return n;
}

bool ls_tune_to_run(const ls_tune_to_t *t, uint32_t hz, ls_rsel_radio_t heard, char *msg, int n)
{
    const int from = ls_tui_screen_current();
    const ls_app_t *app = ls_app_by_id(t->app);
    if (!app) { snprintf(msg, (size_t)n, "%s is not in this build", t->label); return false; }
    if (t->busy) { snprintf(msg, (size_t)n, "%s", t->why); return false; }
    msg[0] = 0;
    bool ok;
    if (t->kind == RUN_CAPTURE) {
        ok = ls_action_capture_signal(hz);
        if (!ok) snprintf(msg, (size_t)n, "DISSECT is unavailable");
    } else if (t->kind == RUN_CHANNEL) {
        char ch[8];
        snprintf(ch, sizeof(ch), "ch %u", (unsigned)((hz - 2405000000u + 2500000u) / 5000000u + 11));
        ls_app_ask(ch);
        ok = ls_app_open_id(t->app);
    } else {
        const ls_rsel_radio_t r = radio_for(t->mode, hz, heard);
        ls_freq_t e = { .hz = hz, .mode = t->mode, .lat_e5 = LS_FREQ_NOWHERE, .lon_e5 = LS_FREQ_NOWHERE };
        ok = ls_freqs_tune_on(&e, r, msg, (size_t)n);
        if (ok && (r == LS_RSEL_SDR_RTL || r == LS_RSEL_SDR_HACKRF) && strcmp(t->app, "subghz")) {
            const ls_borrow_mode_t mode = !strcmp(t->app, "p25") ? LS_BORROW_P25 :
                !strcmp(t->app, "adsb") ? LS_BORROW_ADSB : LS_BORROW_FM;
            ls_radio_borrow_tune(r == LS_RSEL_SDR_HACKRF ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB,
                                 mode, ls_tui_screen_index_of(app->screen));
        }
    }
    if (ok) ls_tui_screen_back_to(ls_tui_screen_index_of(app->screen), from);
    return ok;
}

/* ------------------------------------------------------------ the list --- */

static EXT_RAM_BSS_ATTR ls_tune_to_t s_item[LS_TUNE_TO_MAX];
static int s_n;
static uint32_t s_hz;
static ls_rsel_radio_t s_heard;
static void (*s_here)(uint32_t);
static void (*s_said)(const char *);

static void picked(int i)
{
    if (i == 0) { if (s_here) s_here(s_hz); return; }
    if (i < 1 || i > s_n) return;
    const ls_tune_to_t *t = &s_item[i - 1];
    char msg[96];
    ls_fr_store_t *keep = ls_fr_store();
    if (!ls_tune_to_run(t, s_hz, s_heard, msg, sizeof(msg))) { if (s_said) s_said(msg); return; }
    snprintf(keep->app[ls_fr_band_of(s_hz)], sizeof(keep->app[0]), "%s", t->id);
    ls_fr_save();
}

void ls_tune_to_open(uint32_t hz, ls_rsel_radio_t heard, const char *here_name,
                     void (*here)(uint32_t hz), void (*said)(const char *text))
{
    char title[24];
    if (!hz) return;
    s_hz = hz;
    s_heard = heard;
    s_here = here;
    s_said = said;
    s_n = ls_tune_to_list(hz, heard, ls_fr_store()->app[ls_fr_band_of(hz)], s_item, LS_TUNE_TO_MAX);
    ls_fr_mhz(hz, title, sizeof(title) - 4);
    strcat(title, " MHz");
    ls_picker_open(title, picked);
    ls_picker_add("HERE", here_name);
    for (int i = 0; i < s_n; i++) {
        ls_picker_add(s_item[i].label, s_item[i].detail);
        if (s_item[i].busy) ls_picker_off(i + 1, true);
    }
}
