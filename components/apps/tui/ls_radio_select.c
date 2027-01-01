/* See ls_radio_select.h. The tables of who can do what, the defaults, and
   the one picker. The board is asked through ls_rsel_hw, so this file is the
   same on the bench as on the device. */
#include "ls_radio_select.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_lora.h"
#include "fm_lr_dsp.h"
#include "ls_picker.h"
#include "ls_action_signal.h"
#include "ls_slide.h"
#include "settings.h"

/* ------------------------------------------------------------ the board -- */

/* The board, as last asked. Presence changes when a dongle is plugged in or
   a co-processor answers, so a quarter of a second old is fresh enough, and
   it spares a frame from copying the wireless snapshot for every button. */
#define HW_FRESH_US 250000
static EXT_RAM_BSS_ATTR ls_rsel_hw_t s_hw;
static int64_t s_hw_us;
static bool s_hw_have;

static const ls_rsel_hw_t *hw(void)
{
    const int64_t now = esp_timer_get_time();
    if (!s_hw_have || now - s_hw_us >= HW_FRESH_US || now < s_hw_us) {
        /* Asked into a copy and stored whole: FIND's worker names its radio
           too, and must not catch the table half filled. */
        ls_rsel_hw_t fresh;
        memset(&fresh, 0, sizeof(fresh));
        ls_rsel_hw(&fresh);
        s_hw = fresh;
        s_hw_us = now;
        s_hw_have = true;
    }
    return &s_hw;
}

void ls_rsel_forget(void) { s_hw_have = false; }

static bool radio_ok(ls_rsel_radio_t r) { return r >= 0 && r < LS_RSEL_RADIOS; }
static bool job_ok(ls_rsel_job_t j) { return j >= 0 && j < LS_RSEL_JOBS; }
/* The three radios that live on the T-MixRF keyboard board. */
static bool is_mixrf(ls_rsel_radio_t r)
{
    return r == LS_RSEL_CC1101 || r == LS_RSEL_NRF24 || r == LS_RSEL_NFC;
}

/* ------------------------------------------------------------- names -- */

const char *ls_rsel_name(ls_rsel_radio_t r)
{
    static const char *const NAME[LS_RSEL_RADIOS] = {
        "RTL-SDR", "HackRF", NULL, "CC1101", "nRF24", "NFC", "Wi-Fi", "Bluetooth", "GPS", "split",
        "1090 LR + 978 RTL" };
    if (!radio_ok(r)) return "none";
    if (r != LS_RSEL_LORA) return NAME[r];
    /* The socket takes either part, and the name on the button should be
       the one on the chip. ls_lora calls an SX1262 "SX126x" because the
       driver covers the family; this board fits the SX1262. */
    const ls_rsel_hw_t *h = hw();
    if (!h->present[LS_RSEL_LORA]) return "LoRa";
    if (h->lora_lr20xx && h->lora_name && h->lora_name[0]) return h->lora_name;
    return "SX1262";
}

bool ls_rsel_heard(ls_rsel_radio_t r)
{
    return !ls_rsel_absent(r) && !(r == LS_RSEL_GPS && hw()->gps_unheard);
}

const char *ls_rsel_absent(ls_rsel_radio_t r)
{
    if (!radio_ok(r)) return "No such radio";
    const ls_rsel_hw_t *h = hw();
    if (r == LS_RSEL_P25_SPLIT)
        return "LR IQ helper missing; use an RTL dongle";
    if (r == LS_RSEL_ADSB_DUAL) {
        if (!h->present[LS_RSEL_SDR_RTL]) return "Dual mode needs an RTL-SDR";
        if (!h->present[LS_RSEL_LORA] || !(h->lora_caps & LS_LORA_CAP_MODES_RX))
            return "Needs LR2021: SX1262 has no Mode S";
        return NULL;
    }
    if (h->present[r]) return NULL;
    /* The keyboard board is probed when something first asks for one of
       its radios, so once it is on they count as there before that answer:
       choosing one is what starts the probe, and the app says what it found.
       With no keyboard there is nothing to probe. */
    if (is_mixrf(r) && h->mixrf_unknown && h->mixrf_seen) return NULL;
    switch (r) {
    case LS_RSEL_SDR_RTL:    return "Plug an RTL-SDR into the USB-A port";
    case LS_RSEL_SDR_HACKRF: return "Plug a HackRF into the USB-A port";
    case LS_RSEL_LORA:       return "No LoRa chip answered at boot";
    case LS_RSEL_CC1101:
    case LS_RSEL_NRF24:
    case LS_RSEL_NFC:        return "Needs the T-MixRF keyboard board";
    case LS_RSEL_WIFI:       return "Co-processor is not answering";
    case LS_RSEL_BLE:        return "Off: turn it on in RADIOS";
    case LS_RSEL_GPS:        return "No GPS on this board";
    default:                 return "Not fitted";
    }
}

/* -------------------------------------------------------- capabilities -- */

/* What a radio is, for the jobs it is plainly the wrong kind of radio for. */
static const char *not_a_receiver(ls_rsel_radio_t r)
{
    switch (r) {
    case LS_RSEL_NRF24: return "2.4 GHz energy survey only";
    case LS_RSEL_NFC:   return "Reads tags a few centimetres away";
    case LS_RSEL_WIFI:  return "A network link, not a receiver";
    case LS_RSEL_BLE:   return "A device link, not a receiver";
    case LS_RSEL_GPS:   return "Hears satellites only";
    default:            return NULL;
    }
}

static bool is_sdr(ls_rsel_radio_t r) { return r == LS_RSEL_SDR_RTL || r == LS_RSEL_SDR_HACKRF; }

/* Whether the LoRa chip has the capability `cap`. An absent chip reports
   no capabilities at all, and that is ls_rsel_absent's to say, so an absent
   chip passes here. */
static bool lora_has(uint32_t cap)
{
    const ls_rsel_hw_t *h = hw();
    return !h->present[LS_RSEL_LORA] || (h->lora_caps & cap);
}

static uint32_t s_fm_hz = 155000000;
static bool s_fm_nfm = true;
void ls_rsel_fm_context(uint32_t hz, bool nfm) { s_fm_hz = hz; s_fm_nfm = nfm; }
bool ls_rsel_sx_iq(void) { return hw()->sx_iq; }
const char *ls_rsel_cant(ls_rsel_job_t job, ls_rsel_radio_t r)
{
    if (!job_ok(job) || !radio_ok(r)) return "Not a radio for this";
    if (r == LS_RSEL_P25_SPLIT) return "LR IQ helper missing; use an RTL dongle";
    if (r == LS_RSEL_ADSB_DUAL) return job == LS_RSEL_ADSB ? NULL : "Dual mode is for ADS-B";
    const char *kind = not_a_receiver(r);
    switch (job) {
    case LS_RSEL_FM:
        if (is_sdr(r)) return NULL;
        if (r == LS_RSEL_LORA) {
            if (hw()->lora_lr20xx
                    ? (s_fm_hz < FM_LR_MIN_HZ || s_fm_hz > LS_LORA_RX_EXT_MAX_HZ)
                    : (s_fm_hz < LS_LORA_RX_MIN_HZ || s_fm_hz > LS_LORA_RX_NARROW_MAX_HZ))
                return hw()->lora_lr20xx ? "85-2740 MHz" : "LoRa tunes 150-960 MHz";
            if (!hw()->lora_lr20xx) return !hw()->sx_iq ? "NFM IQ needs LR2021" : s_fm_nfm ? NULL : "SX1262: NFM and data modes only";
            if (!s_fm_nfm) return "LR IQ: WFM 87.5-108, NFM AM and data";
            return NULL;
        }
        return kind ? kind : "No IQ stream to demodulate audio";
    case LS_RSEL_PAGER:
        /* The LoRa chip's FSK demodulator with the paging decoder behind
           it: POCSAG, which is two-level FSK, and not FLEX. */
        if (is_sdr(r)) return NULL;
        if (r == LS_RSEL_LORA) return lora_has(LS_LORA_CAP_FSK) ? NULL : "No FSK receiver on this chip";
        return kind ? kind : "No pager decoder for this radio";
    case LS_RSEL_ACARS:
        if (is_sdr(r)) return NULL;
        /* The LR2021 tunes the 129-137 MHz ACARS band since its range was measured. */
        if (r == LS_RSEL_LORA && hw()->lora_lr20xx) return NULL;
        return kind ? kind : "No AM receiver for 131 MHz";
    case LS_RSEL_P25:
        /* T-Display SX1262 feeds C4FM directly from its slope detector. */
        if (is_sdr(r)) return NULL;
        if (r == LS_RSEL_LORA && hw()->sx_iq && !strcmp(ls_rsel_name(r), "SX1262")) return NULL;
        if (r == LS_RSEL_LORA) return !strcmp(ls_rsel_name(LS_RSEL_LORA), "LR2021") ? NULL : "P25 IQ needs the LR2021";
        return kind ? kind : "No IQ stream to decode P25";
    case LS_RSEL_ADSB:
        if (is_sdr(r)) return NULL;
        if (r == LS_RSEL_LORA) return lora_has(LS_LORA_CAP_MODES_RX) ? NULL : "No Mode S receiver on this chip";
        return kind ? kind : "Cannot tune 1090 MHz";
    case LS_RSEL_SUBGHZ_READ:
        if (is_sdr(r) || r == LS_RSEL_CC1101) return NULL;
        if (r == LS_RSEL_LORA) return lora_has(LS_LORA_CAP_FSK) ? NULL : "No FSK receiver on this chip";
        return kind;
    case LS_RSEL_SUBGHZ_SWEEP:
        if (r == LS_RSEL_LORA) return NULL;
        if (is_sdr(r)) return "ANALYZER sweeps with the LoRa chip";
        return kind ? kind : "ANALYZER sweeps with the LoRa chip";
    case LS_RSEL_REC:
        /* Raw pulses from the RTL-SDR and the CC1101, FSK captures from the
           LoRa chip, a track from the GPS, and receiver data from the rest. */
        if (r == LS_RSEL_LORA) return lora_has(LS_LORA_CAP_FSK) ? NULL : "No FSK receiver on this chip";
        return NULL;
    case LS_RSEL_WATERFALL:
        /* The SDRs and the LoRa chip draw a spectrum; the rest show what
           they measure. */
        return NULL;
    case LS_RSEL_LABS:
        /* SPECTRUM on the other radios (and the LoRa chip) is the RF LAB app. */
        return r == LS_RSEL_LORA ? NULL : "LoRa only; RF LAB shows other bands";
    case LS_RSEL_JOURNAL:
        /* GPS is the entry with no radio attached: position and motion. */
        return NULL;
    case LS_RSEL_FIND:
    case LS_RSEL_FIND2:
        if (r == LS_RSEL_NFC) return "Reaches a few cm: hold it to the tag";
        if (r == LS_RSEL_GPS) return "Not a DF radio: GPS places bearings";
        return NULL;
    case LS_RSEL_CELL:
        if (r == LS_RSEL_SDR_RTL) return NULL;
        if (r == LS_RSEL_SDR_HACKRF) return "Use HIGH RATE for the HackRF";
        /* An LR2021 hands over the middle 513 kHz of a carrier as samples:
           enough for the cell search. The other LoRa chips give packets only. */
        if (r == LS_RSEL_LORA) return !strcmp(ls_rsel_name(LS_RSEL_LORA), "LR2021") ? NULL : "Cells need the LR2021 or an RTL-SDR";
        return kind ? kind : "Cannot hear the LTE bands";
    case LS_RSEL_MIXRF:
        if (r == LS_RSEL_CC1101 || r == LS_RSEL_NRF24 || r == LS_RSEL_NFC) return NULL;
        return "Not on the T-MixRF keyboard board";
    case LS_RSEL_EXPERIMENT:
        return r == LS_RSEL_LORA ? NULL : "Experiments run on the LoRa chip";
    default:
        return "Not a radio for this";
    }
}

/* Why a radio cannot be used for the job now, or NULL. What it cannot do
   comes first: plugging in a radio that could not do the job would not
   help. */
static const char *why_not(ls_rsel_job_t job, ls_rsel_radio_t r)
{
    const char *why = ls_rsel_cant(job, r);
    return why ? why : ls_rsel_absent(r);
}

static bool usable(ls_rsel_job_t job, ls_rsel_radio_t r)
{
    return radio_ok(r) && !why_not(job, r);
}

/* The two dongles are listed only once there has been one, and the three
   keyboard-board radios only once the keyboard board has been on. A board
   that never has them should not be offered rows that can only say "plug
   one in". One that was here this boot and has dropped off stays, with its
   reason, while it comes back. */
static bool unlisted(ls_rsel_radio_t r)
{
    const ls_rsel_hw_t *h = hw();
    if (is_sdr(r)) return !h->present[r] && !h->sdr_seen[r == LS_RSEL_SDR_HACKRF];
    if (is_mixrf(r)) return !h->present[r] && !h->mixrf_seen;
    return false;
}

/* Whether any radio at all can do the job now. When none can - CELL and
   ACARS are the SDRs' without an LR2021, MIX-RF the keyboard
   board's - the absent rows are the only sentence that helps, so they stay. */
static bool job_has_radio(ls_rsel_job_t job)
{
    for (int i = 0; i < LS_RSEL_RADIOS; i++)
        if (i != LS_RSEL_ADSB_DUAL && usable(job, (ls_rsel_radio_t)i)) return true;
    return false;
}

/* ------------------------------------------------------------ defaults -- */

/* Each job's own order: what it falls back to, best first. Radios that are
   not listed can still be chosen; they are only never picked for you. */
#define ORDER_MAX LS_RSEL_RADIOS
typedef struct { uint8_t n; uint8_t r[ORDER_MAX]; } order_t;

static const order_t ORDER[LS_RSEL_JOBS] = {
    [LS_RSEL_FM]           = { 3, { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_LORA } },
    [LS_RSEL_PAGER]        = { 3, { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_LORA } },
    [LS_RSEL_ACARS]        = { 3, { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_LORA } },
    [LS_RSEL_P25]          = { 3, { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_LORA } },
    [LS_RSEL_ADSB]         = { 3, { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_LORA } },
    [LS_RSEL_SUBGHZ_READ]  = { 3, { LS_RSEL_SDR_RTL, LS_RSEL_LORA, LS_RSEL_CC1101 } },
    [LS_RSEL_SUBGHZ_SWEEP] = { 1, { LS_RSEL_LORA } },
    [LS_RSEL_REC]          = { 9, { LS_RSEL_SDR_RTL, LS_RSEL_CC1101, LS_RSEL_LORA, LS_RSEL_GPS,
                                    LS_RSEL_SDR_HACKRF, LS_RSEL_NRF24, LS_RSEL_NFC, LS_RSEL_WIFI,
                                    LS_RSEL_BLE } },
    [LS_RSEL_WATERFALL]    = { 9, { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_LORA, LS_RSEL_CC1101,
                                    LS_RSEL_NRF24, LS_RSEL_NFC, LS_RSEL_WIFI, LS_RSEL_BLE,
                                    LS_RSEL_GPS } },
    [LS_RSEL_LABS]         = { 1, { LS_RSEL_LORA } },
    [LS_RSEL_JOURNAL]      = { 1, { LS_RSEL_GPS } },
    [LS_RSEL_FIND]         = { 7, { LS_RSEL_LORA, LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_CC1101,
                                    LS_RSEL_NRF24, LS_RSEL_WIFI, LS_RSEL_BLE } },
    [LS_RSEL_FIND2]        = { 7, { LS_RSEL_SDR_RTL, LS_RSEL_SDR_HACKRF, LS_RSEL_LORA, LS_RSEL_CC1101,
                                    LS_RSEL_NRF24, LS_RSEL_WIFI, LS_RSEL_BLE } },
    [LS_RSEL_CELL]         = { 2, { LS_RSEL_SDR_RTL, LS_RSEL_LORA } },
    [LS_RSEL_MIXRF]        = { 3, { LS_RSEL_CC1101, LS_RSEL_NRF24, LS_RSEL_NFC } },
    [LS_RSEL_EXPERIMENT]   = { 1, { LS_RSEL_LORA } },
};

static ls_rsel_radio_t fallback(ls_rsel_job_t job)
{
    const order_t *o = &ORDER[job];
    for (int i = 0; i < o->n; i++)
        if (usable(job, (ls_rsel_radio_t)o->r[i])) return (ls_rsel_radio_t)o->r[i];
    return o->n ? (ls_rsel_radio_t)o->r[0] : LS_RSEL_SDR_RTL;
}

/* ------------------------------------------------------------ choices -- */

static EXT_RAM_BSS_ATTR ls_rsel_radio_t (*s_track[LS_RSEL_JOBS])(void);

ls_rsel_radio_t ls_rsel_get(ls_rsel_job_t job)
{
    if (!job_ok(job)) return LS_RSEL_NONE;
    const ls_rsel_radio_t saved = ls_rsel_saved(job);
    return radio_ok(saved) ? saved : fallback(job);
}

void ls_rsel_set(ls_rsel_job_t job, ls_rsel_radio_t r)
{
    if (!job_ok(job) || !radio_ok(r)) return;
    settings_set_radio_choice((int)job, (int)r);
}

ls_rsel_radio_t ls_rsel_resolved(ls_rsel_job_t job)
{
    if (!job_ok(job)) return LS_RSEL_NONE;
    const ls_rsel_radio_t saved = ls_rsel_receiver_choice(job);
    if (usable(job, saved)) return saved;
    return fallback(job);
}

ls_rsel_radio_t ls_rsel_hears(ls_rsel_job_t job, uint32_t hz, bool narrow)
{
    const uint32_t hz0 = s_fm_hz;
    const bool n0 = s_fm_nfm;
    s_fm_hz = hz;
    s_fm_nfm = narrow;
    const ls_rsel_radio_t r = ls_rsel_resolved(job);
    const bool ok = usable(job, r);
    s_fm_hz = hz0;
    s_fm_nfm = n0;
    return ok ? r : LS_RSEL_NONE;
}

ls_rsel_radio_t ls_rsel_effective(ls_rsel_job_t job)
{
    if (!job_ok(job)) return LS_RSEL_NONE;
    if (s_track[job]) {
        const ls_rsel_radio_t r = s_track[job]();
        if (radio_ok(r)) return r;
    }
    return ls_rsel_resolved(job);
}

void ls_rsel_track(ls_rsel_job_t job, ls_rsel_radio_t (*in_use)(void))
{
    if (job_ok(job)) s_track[job] = in_use;
}

void ls_rsel_untrack_in(const void *at, size_t n)
{
    for (int i = 0; i < LS_RSEL_JOBS; i++)
        if (s_track[i] && (uintptr_t)s_track[i] - (uintptr_t)at < n) s_track[i] = NULL;
}

ls_rsel_radio_t ls_rsel_sdr_held_by(const char *owner)
{
    if (!owner || !owner[0]) return LS_RSEL_NONE;
    const ls_rsel_hw_t *h = hw();
    for (int i = 0; i < 2; i++)
        if (!strncmp(h->sdr_owner[i], owner, sizeof(h->sdr_owner[i])))
            return i ? LS_RSEL_SDR_HACKRF : LS_RSEL_SDR_RTL;
    return LS_RSEL_NONE;
}

ls_btn_t ls_rsel_button(ls_rsel_job_t job)
{
    const ls_rsel_radio_t r = ls_rsel_effective(job);
    /* a square face never names a radio that is not there */
    const bool gone = ls_tui_is_square() && r != LS_RSEL_P25_SPLIT && ls_rsel_absent(r);
    return (ls_btn_t){ "RADIO", gone ? ls_tui_is_square() ? "NO RADIO" : "none here" : ls_rsel_name(r), 'r', false, false };
}

void ls_rsel_restart_sdr(void) { ls_rsel_hw_restart(); }

/* ------------------------------------------------------------- picker -- */

static ls_rsel_job_t s_open_job;
static void (*s_open_done)(ls_rsel_radio_t);
/* Rows an app adds below the radios, for what it records or shows that is
   not a radio of its own (REC's mesh traffic log). */
static const ls_rsel_extra_t *s_extra;
static int s_extra_n;
static void (*s_extra_done)(int);
static uint32_t s_capture_hz;
static int s_visible_radios;
static ls_rsel_radio_t s_open_current = LS_RSEL_NONE;
/* The radio on each picker row. Absent dongles are not listed, so a row
   is no longer its radio's number. */
static uint8_t s_row_radio[LS_RSEL_RADIOS];

static void fill(ls_rsel_job_t job)
{
    const ls_rsel_radio_t now = s_open_current == LS_RSEL_NONE ? ls_rsel_effective(job) : s_open_current;
    const bool hide_absent = job_has_radio(job);
    s_visible_radios = 0;
    for (int i = 0; i < LS_RSEL_RADIOS; i++) {
        const ls_rsel_radio_t r = (ls_rsel_radio_t)i;
        if (r == LS_RSEL_ADSB_DUAL && (job != LS_RSEL_ADSB || ls_rsel_absent(r))) continue;
        if (hide_absent && unlisted(r)) continue;
        if (r == LS_RSEL_P25_SPLIT && ls_tui_is_square() && ls_rsel_absent(r)) continue;
        /* the keyboard board they live on does not fit this glass */
        if (is_mixrf(r) && job != LS_RSEL_MIXRF && ls_tui_is_square() && ls_rsel_absent(r)) continue;
        const char *why = why_not(job, r);
        if (!ls_picker_add(ls_rsel_name(r), why ? why : r == now ? "selected" : "ready")) break;
        ls_picker_off(s_visible_radios, why != NULL);
        if (r == now && ls_tui_is_square()) ls_picker_select(s_visible_radios);
        s_row_radio[s_visible_radios++] = (uint8_t)r;
    }
}

extern ls_act_status_t ls_action_call(const char *, const ls_args_t *, ls_val_t *, ls_cap_t)
    __attribute__((weak));

static void capture_pick(uint32_t hz)
{
    if (!ls_action_call || !ls_action_capture_signal(hz)) {
        ls_picker_open("CAPTURE", NULL);
        ls_picker_add("DISSECT is unavailable", NULL);
    }
}

static void picked(int index)
{
    const ls_rsel_job_t job = s_open_job;
    void (*done)(ls_rsel_radio_t) = s_open_done;
    if (index >= s_visible_radios && index < s_visible_radios + s_extra_n) {
        if (s_extra_done) s_extra_done(index - s_visible_radios);
        return;
    }
    if (s_capture_hz && index == s_visible_radios + s_extra_n) {
        capture_pick(s_capture_hz);
        return;
    }
    if (index < 0 || index >= s_visible_radios) return;
    const ls_rsel_radio_t r = (ls_rsel_radio_t)s_row_radio[index];
    const char *why = why_not(job, r);
    if (why) {
        /* The list stays up, with the reason above it: the choice is
           unchanged and the next tap can be a radio that works. */
        if (s_open_current == LS_RSEL_NONE)
            ls_rsel_open_with_capture(job, done, s_extra, s_extra_n, s_extra_done, s_capture_hz);
        else ls_rsel_open_current(job, s_open_current, done, s_capture_hz);
        ls_picker_select(index);
        char note[LS_PICKER_DETAIL + 16];
        snprintf(note, sizeof(note), "%s: %s", ls_rsel_name(r), why);
        ls_picker_note(note);
        return;
    }
    if (s_open_current == LS_RSEL_NONE) ls_rsel_set(job, r);
    if (done) done(r);
}

void ls_rsel_open(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen))
{
    ls_rsel_open_with(job, done, NULL, 0, NULL);
}

void ls_rsel_open_capture(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen), uint32_t hz)
{
    ls_rsel_open_with_capture(job, done, NULL, 0, NULL, hz);
}

void ls_rsel_open_with(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen),
                       const ls_rsel_extra_t *extra, int n, void (*extra_done)(int row))
{
    ls_rsel_open_with_capture(job, done, extra, n, extra_done, 0);
}

static void open_picker(ls_rsel_job_t job, ls_rsel_radio_t current, void (*done)(ls_rsel_radio_t chosen),
                        const ls_rsel_extra_t *extra, int n, void (*extra_done)(int row), uint32_t hz)
{
    if (!job_ok(job)) return;
    s_open_job = job;
    s_open_current = current;
    s_open_done = done;
    s_extra = extra;
    s_extra_n = extra && n > 0 ? n : 0;
    s_extra_done = extra_done;
    s_capture_hz = hz;
    ls_picker_open("RADIO", picked);
    fill(job);
    for (int i = 0; i < s_extra_n; i++) ls_picker_add(extra[i].label, extra[i].detail);
    if (hz) ls_picker_add("CAPTURE", "DISSECT");
}

void ls_rsel_open_with_capture(ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen),
                               const ls_rsel_extra_t *extra, int n, void (*extra_done)(int row), uint32_t hz)
{
    open_picker(job, LS_RSEL_NONE, done, extra, n, extra_done, hz);
}

void ls_rsel_open_current(ls_rsel_job_t job, ls_rsel_radio_t current,
                          void (*done)(ls_rsel_radio_t chosen), uint32_t hz)
{
    open_picker(job, current, done, NULL, 0, NULL, hz);
}

static ls_rsel_radio_t s_fixed_radio;
static void (*s_fixed_done)(ls_rsel_radio_t);
void ls_rsel_let_go(void)
{
    if (ls_picker_active()) return;
    s_open_done = NULL;
    s_extra = NULL; s_extra_n = 0; s_extra_done = NULL;
    s_capture_hz = 0;
    s_fixed_done = NULL;
}
static uint8_t s_fixed_row[LS_RSEL_RADIOS];
static int s_fixed_n;
static void fixed_picked(int index)
{
    const int radio = index >= 0 && index < s_fixed_n ? s_fixed_row[index] : -1;
    if (radio == (int)s_fixed_radio && !ls_rsel_absent(s_fixed_radio)) {
        if (s_fixed_done) s_fixed_done(s_fixed_radio);
        return;
    }
    ls_rsel_open_fixed(s_fixed_radio, s_fixed_done);
    ls_picker_select(index);
    ls_picker_note(radio == (int)s_fixed_radio ? ls_rsel_absent(s_fixed_radio) : "This app uses the protocol radio");
}
void ls_rsel_open_fixed(ls_rsel_radio_t radio, void (*done)(ls_rsel_radio_t))
{
    if (radio >= LS_RSEL_RADIOS) return;
    s_fixed_radio = radio; s_fixed_done = done;
    ls_picker_open("RADIO", fixed_picked);
    s_fixed_n = 0;
    int at = 0;
    for (int i = 0; i < LS_RSEL_RADIOS; i++) {
        if (i == LS_RSEL_ADSB_DUAL) continue;
        if (i != (int)radio && unlisted((ls_rsel_radio_t)i)) continue;
        const char *why = ls_rsel_absent((ls_rsel_radio_t)i);
        if (!ls_picker_add(ls_rsel_name((ls_rsel_radio_t)i), why ? why :
            i == (int)radio ? "protocol radio" : "not used by this protocol")) break;
        ls_picker_off(s_fixed_n, why || i != (int)radio);
        if (i == (int)radio) at = s_fixed_n;
        s_fixed_row[s_fixed_n++] = (uint8_t)i;
    }
    ls_picker_select(at);
}

/* --------------------------------------------------------- NO RTL-SDR -- */

ls_rsel_sdr_state_t ls_rsel_sdr_rule(bool present, bool seen, int64_t now_us, int64_t *since)
{
    if (present) { *since = 0; return LS_RSEL_SDR_HERE; }
    /* Never here this boot: missing since boot, once the USB host has had
       its time to find one. */
    if (!seen) return now_us < LS_RSEL_SDR_BOOT_GRACE_US ? LS_RSEL_SDR_STARTING : LS_RSEL_SDR_NONE;
    /* Here once: a replug or a recovery takes it off the bus for a while. */
    if (!*since) *since = now_us ? now_us : 1;
    return now_us - *since < LS_RSEL_SDR_GONE_AFTER_US ? LS_RSEL_SDR_STARTING : LS_RSEL_SDR_GONE;
}

static int64_t s_rtl_gone_since;
ls_rsel_sdr_state_t ls_rsel_sdr_missing(ls_rsel_job_t job)
{
    if (!job_ok(job) || ls_rsel_effective(job) != LS_RSEL_SDR_RTL) return LS_RSEL_SDR_HERE;
    const ls_rsel_hw_t *h = hw();
    return ls_rsel_sdr_rule(h->present[LS_RSEL_SDR_RTL], h->sdr_seen[0],
                            esp_timer_get_time(), &s_rtl_gone_since);
}

static tui_rect s_missing_hit;
static ls_rsel_job_t s_missing_job = LS_RSEL_JOBS;
static bool s_missing_offered;

const char *ls_rsel_sdr_need(bool hackrf)
{
    const ls_rsel_hw_t *h = hw();
    const bool w16 = h->present[LS_RSEL_LORA] && h->lora_name && !strcmp(h->lora_name, "W16");
    if (hackrf) return w16 ? "RTL-SDR or HackRF, not the W16" : "RTL-SDR or HackRF";
    return w16 ? "needs an RTL-SDR, not the W16" : "RTL-SDR";
}

int ls_rsel_sdr_missing_draw(tui_surface *sf, tui_rect a, int x, int y, int w, int rows,
                             ls_rsel_job_t job, const char *offer)
{
    s_missing_offered = false;
    s_missing_hit = tui_rect_make(0, 0, 0, 0);
    const ls_rsel_sdr_state_t st = ls_rsel_sdr_missing(job);
    if (rows <= 0 || w <= 0 || (st != LS_RSEL_SDR_NONE && st != LS_RSEL_SDR_GONE)) return 0;
    const uint8_t warn = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t tap = TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK);
    const char *lora = ls_rsel_name(LS_RSEL_LORA);
    /* The app's own way onto the LoRa chip (FM: NFM on it), when the chip
       cannot take the job as it is set now. */
    const char *cant = why_not(job, LS_RSEL_LORA);
    if (cant && offer) cant = NULL; else offer = NULL;
    s_missing_offered = offer != NULL;
    const char *head = st == LS_RSEL_SDR_GONE ? "RTL-SDR DROPPED OFF - replug it"
                                              : "NO RTL-SDR - plug one in";
    char line[128];
    if (rows >= 2) {
        tui_put_str(sf, a, x, y, head, warn);
        s_missing_job = job;
        if (!cant) {
            if (offer) snprintf(line, sizeof(line), "%s", offer);
            else snprintf(line, sizeof(line), "or tap here to use the %s", lora);
            if ((int)strlen(line) > w) line[w] = 0;
            tui_put_str(sf, a, x, y + 1, line, tap);
            s_missing_hit = tui_rect_make(x, y, w, 2);
            return 2;
        }
        /* Why the LoRa chip cannot stand in, wrapped at spaces over the
           rows there are; what does not fit is cut. */
        snprintf(line, sizeof(line), "%s: %s", lora, cant);
        const char *p = line;
        int used = 1;
        while (*p && used < rows) {
            int n = (int)strlen(p);
            if (n > w) {
                n = w;
                while (n > 0 && p[n] != ' ') n--;
                if (n == 0 || used + 1 == rows) n = w;
            }
            char part[128];
            snprintf(part, sizeof(part), "%.*s", n, p);
            tui_put_str(sf, a, x, y + used++, part, LS_ATTR_DIM);
            p += n;
            while (*p == ' ') p++;
        }
        return used;
    }
    /* One row: the whole sentence, a short one, or just what is missing. */
    if (offer) snprintf(line, sizeof(line), "%s, %s", head, offer);
    else snprintf(line, sizeof(line), "%s, or tap to use the %s", head, lora);
    if (cant || (int)strlen(line) > w) {
        if (offer) snprintf(line, sizeof(line), "NO RTL-SDR - %s", offer);
        else snprintf(line, sizeof(line), "NO RTL-SDR - tap to use %s", lora);
        if (cant || (int)strlen(line) > w) snprintf(line, sizeof(line), "%s", head);
    }
    if (job == LS_RSEL_FM && hw()->lora_lr20xx && s_fm_hz < FM_LR_MIN_HZ)
        snprintf(line, sizeof(line), "LR2021 min 85 MHz");
    if ((int)strlen(line) > w) line[w] = 0;
    tui_put_str(sf, a, x, y, line, cant ? warn : tap);
    if (!cant) s_missing_hit = tui_rect_make(x, y, w, 1);
    s_missing_job = job;
    return 1;
}

bool ls_rsel_sdr_missing_touch(int x, int y, ls_rsel_job_t job, void (*done)(ls_rsel_radio_t chosen),
                               void (*offer)(void))
{
    if (job != s_missing_job || s_missing_hit.w <= 0 || !tui_rect_contains(s_missing_hit, x, y))
        return false;
    s_missing_hit = tui_rect_make(0, 0, 0, 0);
    /* The app's offer moves its own settings; the saved radio is left as it
       is, and the receiver falls back to the chip by itself. */
    if (s_missing_offered) { if (offer) offer(); return true; }
    if (why_not(job, LS_RSEL_LORA)) return true;
    if (why_not(job, LS_RSEL_LORA)) return true;
    ls_rsel_set(job, LS_RSEL_LORA);
    if (done) done(LS_RSEL_LORA);
    return true;
}
