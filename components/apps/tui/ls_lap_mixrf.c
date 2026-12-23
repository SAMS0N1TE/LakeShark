/* API 2.15 lap_mixrf_*: the keyboard's three radios for an app. ls_mixrf.c does
   the work on its own task; here is only who may ask and what comes back.
   Every call is on the screen task, inside an app callback. One app context
   at a time holds the radios, as LS_MIXRF_OWNER_APP_2: lap_edges_* on the
   same CC1101 is LS_MIXRF_OWNER_APP, so neither stops the other. */
#include "../../../app-sdk/include/lakeshark_app.h"
#include "ls_lap_api.h"
#include "ls_lap_context.h"
#include "ls_lap_radio.h"
#include "ls_mixrf.h"
#include "ls_mixrf_raw.h"
#include "esp_timer.h"
#include <stddef.h>
#include <string.h>

/* Readings are copied straight into the app's struct, then put on its clock
   and in its units where they lie, so the two must agree byte for byte. */
#define SAME(a, x, b, y) _Static_assert(offsetof(a, x) == offsetof(b, y), "lap_mixrf layout")
_Static_assert(sizeof(lap_mixrf_level_t) == sizeof(ls_mixrf_level_t) && sizeof(lap_mixrf_spectrum_t) == sizeof(ls_mixrf_spectrum_t) &&
               sizeof(lap_mixrf_burst_t) == sizeof(ls_mixrf_burst_t) && sizeof(lap_mixrf_row_t) == sizeof(ls_mixrf_row_t) &&
               sizeof(lap_mixrf_packet_t) == sizeof(ls_mixrf_packet_t) && sizeof(lap_mixrf_nfc_point_t) == sizeof(ls_mixrf_nfc_point_t),
               "lap_mixrf layout");
SAME(lap_mixrf_level_t, level, ls_mixrf_level_t, dbm2);
SAME(lap_mixrf_spectrum_t, bins, ls_mixrf_spectrum_t, bins);
SAME(lap_mixrf_spectrum_t, level, ls_mixrf_spectrum_t, dbm2);
SAME(lap_mixrf_burst_t, fsk, ls_mixrf_burst_t, fsk);
SAME(lap_mixrf_burst_t, count, ls_mixrf_burst_t, count);
SAME(lap_mixrf_burst_t, us, ls_mixrf_burst_t, us);
SAME(lap_mixrf_burst_t, total, ls_mixrf_burst_t, total);
SAME(lap_mixrf_burst_t, clipped, ls_mixrf_burst_t, clipped);
SAME(lap_mixrf_row_t, hit, ls_mixrf_row_t, hit);
SAME(lap_mixrf_packet_t, channel, ls_mixrf_packet_t, channel);
SAME(lap_mixrf_packet_t, length, ls_mixrf_packet_t, len);
SAME(lap_mixrf_packet_t, data, ls_mixrf_packet_t, data);
SAME(lap_mixrf_packet_t, crc, ls_mixrf_packet_t, crc);
SAME(lap_mixrf_nfc_point_t, card, ls_mixrf_nfc_point_t, card);
SAME(lap_mixrf_nfc_point_t, level, ls_mixrf_nfc_point_t, level);
SAME(lap_mixrf_nfc_point_t, result, ls_mixrf_nfc_point_t, result);
_Static_assert((int)LAP_MIXRF_SUBGHZ == (int)LS_MIXRF_SUBGHZ && (int)LAP_MIXRF_24G == (int)LS_MIXRF_24G &&
               (int)LAP_MIXRF_NFC == (int)LS_MIXRF_NFC && (int)LAP_MIXRF_CHANNELS == LS_MIXRF_CHANNELS, "lap_mixrf radios");

static LS_LAP_POOL struct {
    unsigned holder;            /* context + 1, 0 nobody */
    unsigned live;              /* LAP_MIXRF_*: started by the holder, not stopped since */
    uint32_t base;              /* boot ms when that app's clock was 0 */
    uint32_t since[3];          /* boot ms of each radio's last start */
    uint32_t looked;            /* boot ms of the last search that found nothing */
} mix;

static uint32_t boot_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static unsigned me(void) { return ls_lap_context_index() + 1; }
static int allowed(void)
{
    return !ls_lap_api_inside() ? LAP_RX_EINVAL : !(ls_lap_granted() & LAP_CAP_RADIO_RX) ? LAP_RX_EACCES : 0;
}
static unsigned held(const ls_mixrf_status_t *s)
{
    return (s->cc_owner == LS_MIXRF_OWNER_APP_2 ? LAP_MIXRF_SUBGHZ : 0) | (s->scan_owner == LS_MIXRF_OWNER_APP_2 ? LAP_MIXRF_24G : 0) |
           (s->nfc_owner == LS_MIXRF_OWNER_APP_2 ? LAP_MIXRF_NFC : 0);
}

/* 0: go on and ask the driver. The first call has the keyboard looked for;
   a board where nothing answered is looked at again every two seconds. */
static int start(void)
{
    const int no = allowed();
    if (no) return no;
    ls_mixrf_status_t s;
    ls_mixrf_snapshot(&s);
    if (mix.holder != me() && held(&s)) return LAP_RX_EBUSY;
    if (!s.busy && !(s.cc || s.nrf || s.nfc)) {
        const uint32_t t = boot_ms();
        if (s.ready && t - mix.looked < 2000) return LAP_RX_ENODEV;
        mix.looked = t;
        if (!ls_mixrf_start()) return LAP_RX_ENODEV;
    }
    if (mix.holder != me()) {
        mix.holder = me();
        mix.base = boot_ms() - lap_millis();
        mix.live = 0;
    }
    return 0;
}
static int started(int radio, uint32_t t, ls_mixrf_answer_t a)
{
    static const int8_t ERR[] = { [LS_MIXRF_OK] = 0, [LS_MIXRF_RANGE] = LAP_RX_ERANGE, [LS_MIXRF_PROBING] = LAP_RX_EAGAIN,
                                  [LS_MIXRF_ABSENT] = LAP_RX_ENODEV, [LS_MIXRF_BUSY] = LAP_RX_EBUSY };
    if (a == LS_MIXRF_OK) { mix.since[radio] = t; mix.live |= 1u << radio; }
    return ERR[a];
}

static int subghz(uint32_t hz, uint32_t step, int bins, bool pulses, const lap_mixrf_profile_t *p)
{
    if (p && (!ls_lap_api_inside() || !ls_lap_api_readable(p, sizeof(*p)))) return LAP_RX_EINVAL;
    const ls_mixrf_profile_t r = p ? (ls_mixrf_profile_t){ p->fsk != 0, p->bandwidth_khz, p->bitrate }
                                   : (ls_mixrf_profile_t){ false, 650, 3800 };
    const int no = start();
    const uint32_t t = boot_ms();
    return no ? no : started(0, t, ls_mixrf_cc_start(LS_MIXRF_OWNER_APP_2, hz, step, (uint8_t)bins, pulses, r));
}
int lap_mixrf_sweep(uint32_t first_hz, uint32_t step_hz, int bins, const lap_mixrf_profile_t *profile)
{
    if (bins < 2 || bins > LAP_MIXRF_BINS_MAX) { const int no = allowed(); return no ? no : LAP_RX_ERANGE; }
    return subghz(first_hz, step_hz, bins, false, profile);
}
int lap_mixrf_listen(uint32_t hz, bool pulses, const lap_mixrf_profile_t *profile) { return subghz(hz, 0, 0, pulses, profile); }

static int nrf(uint8_t channel, uint32_t address, uint8_t width, bool crc)
{
    const int no = start();
    const uint32_t t = boot_ms();
    return no ? no : started(1, t, ls_mixrf_nrf_start(LS_MIXRF_OWNER_APP_2, channel, address, width, crc));
}
int lap_mixrf_activity(void) { return nrf(0, 0, 0, false); }
int lap_mixrf_packets(int channel, uint32_t address, int width, bool crc)
{
    /* The rest of the limits are the driver's; these two would be cut short. */
    if (channel < 0 || channel > 255 || width < 1 || width > 255) { const int no = allowed(); return no ? no : LAP_RX_ERANGE; }
    return nrf((uint8_t)channel, address, (uint8_t)width, crc);
}
int lap_mixrf_nfc(bool cards)
{
    const int no = start();
    const uint32_t t = boot_ms();
    return no ? no : started(2, t, ls_mixrf_nfc_start(LS_MIXRF_OWNER_APP_2, cards));
}
void lap_mixrf_stop(unsigned radios)
{
    if (!ls_lap_api_inside() || mix.holder != me()) return;
    mix.live &= ~radios;
    ls_mixrf_release(LS_MIXRF_OWNER_APP_2, radios & LAP_MIXRF_ALL);
}
/* ---- API 2.17: the chips themselves ---- */
_Static_assert(LAP_MIXRF_SPI_MAX == LS_MIXRF_RAW_MAX, "lap_mixrf_spi");
int lap_mixrf_spi(unsigned radio, const uint8_t *tx, int n)
{
    const int no = allowed();
    if (no) return no;
    if (n < 1 || n > LAP_MIXRF_SPI_MAX || (radio != LAP_MIXRF_SUBGHZ && radio != LAP_MIXRF_24G && radio != LAP_MIXRF_NFC)) return LAP_RX_ERANGE;
    if (!ls_lap_api_readable(tx, (size_t)n)) return LAP_RX_EINVAL;
    if (!mixrf_raw_ok(radio, tx, (unsigned)n)) return LAP_RX_EACCES;
    const int t = mix.holder == me() && (mix.live & radio) ? ls_mixrf_raw(radio, tx, (unsigned)n) : -1;
    return t > 0 ? t : t ? LAP_RX_EBUSY : LAP_RX_EAGAIN;
}
int lap_mixrf_spi_result(int ticket, uint8_t *rx, int cap)
{
    const int no = allowed();
    if (no) return no;
    if (cap < 1 || !ls_lap_api_readable(rx, (size_t)cap)) return LAP_RX_EINVAL;
    const int n = mix.holder == me() ? ls_mixrf_raw_result(ticket, rx, (unsigned)cap) : -1;
    return n > 0 ? n : n ? LAP_RX_EIO : LAP_RX_EAGAIN;
}
/* The app closed, for any reason. */
void ls_lap_mixrf_end(void)
{
    if (mix.holder != me()) return;
    mix.holder = mix.live = 0;
    ls_mixrf_release(LS_MIXRF_OWNER_APP_2, LAP_MIXRF_ALL);
}

/* ---- reads ---- */
static int readable(void *out, size_t n)
{
    const int no = allowed();
    return no ? no : ls_lap_api_readable(out, n) ? 0 : LAP_RX_EINVAL;
}
/* Every reading starts with its boot ms. One from before the app's own start
   (the MIXRF screen's, another app's) is not the app's to see. */
static int kept(int radio, void *out, size_t n, bool copied)
{
    uint32_t ms;
    if (copied) memcpy(&ms, out, sizeof(ms));
    if (!copied || mix.holder != me() || !(mix.live & 1u << radio) || (int32_t)(ms - mix.since[radio]) < 0) {
        memset(out, 0, n);
        return 0;
    }
    ms -= mix.base;
    memcpy(out, &ms, sizeof(ms));
    return 1;
}
#define READ(radio, out, call) \
    int got = readable(out, sizeof(*(out))); \
    if (got) return got; \
    got = kept(radio, out, sizeof(*(out)), call)

int lap_mixrf_spectrum(lap_mixrf_spectrum_t *out)
{
    ls_mixrf_spectrum_t *o = (void *)out;
    READ(0, out, ls_mixrf_spectrum(o));
    if (got) for (int i = 0; i < LAP_MIXRF_BINS_MAX; i++) o->dbm2[i] = i < o->bins ? (int16_t)(o->dbm2[i] * 5) : INT16_MIN;
    return got;
}
int lap_mixrf_level(unsigned age, lap_mixrf_level_t *out)
{
    ls_mixrf_level_t *o = (void *)out;
    READ(0, out, ls_mixrf_level(age, o));
    if (got) o->dbm2 *= 5;
    return got;
}
int lap_mixrf_burst(lap_mixrf_burst_t *out)
{
    READ(0, out, ls_mixrf_burst((void *)out));
    return got;
}
int lap_mixrf_row(unsigned age, lap_mixrf_row_t *out)
{
    READ(1, out, ls_mixrf_row(age, (void *)out));
    return got;
}
int lap_mixrf_packet(unsigned age, lap_mixrf_packet_t *out)
{
    READ(1, out, ls_mixrf_packet(age, (void *)out));
    return got;
}
int lap_mixrf_nfc_point(unsigned age, lap_mixrf_nfc_point_t *out)
{
    READ(2, out, ls_mixrf_nfc_point(age, (void *)out));
    return got;
}

static uint8_t who(ls_mixrf_owner_t o, bool mine)
{
    static const uint8_t WHO[] = { [LS_MIXRF_OWNER_NONE] = LAP_MIXRF_FREE, [LS_MIXRF_OWNER_MONITOR] = LAP_MIXRF_SCREEN,
        [LS_MIXRF_OWNER_REC] = LAP_MIXRF_REC, [LS_MIXRF_OWNER_FIND] = LAP_MIXRF_FIND, [LS_MIXRF_OWNER_FIND_2] = LAP_MIXRF_FIND,
        [LS_MIXRF_OWNER_APP] = LAP_MIXRF_APP, [LS_MIXRF_OWNER_APP_2] = LAP_MIXRF_APP };
    return o == LS_MIXRF_OWNER_APP_2 && mine ? LAP_MIXRF_MINE : WHO[o];
}
int lap_mixrf_status(lap_mixrf_status_t *out, size_t size)
{
    if (size < offsetof(lap_mixrf_status_t, owner)) return LAP_RX_EINVAL;
    const int no = readable(out, size);
    if (no) return no;
    ls_mixrf_status_t s;
    ls_mixrf_snapshot(&s);
    const bool mine = mix.holder == me();
    const bool nfc = s.nfc_watching || s.card_scanning;
    lap_mixrf_status_t o = {
        .size = (uint16_t)(size < sizeof(o) ? size : sizeof(o)), .version = 1, .ready = s.ready,
        .present = (uint8_t)((s.cc ? LAP_MIXRF_SUBGHZ : 0) | (s.nrf ? LAP_MIXRF_24G : 0) | (s.nfc ? LAP_MIXRF_NFC : 0)),
        .mine = (uint8_t)(mine ? held(&s) : 0),
        .running = (uint8_t)((s.receiving ? LAP_MIXRF_SUBGHZ : 0) | (s.scanning || s.packets ? LAP_MIXRF_24G : 0) |
                             (nfc || s.nfc_suite ? LAP_MIXRF_NFC : 0)),
        .owner = { who(s.cc_owner, mine), who(s.scan_owner, mine), s.nfc_suite || s.tag_busy ? LAP_MIXRF_READER : who(s.nfc_owner, mine) },
        .mode = { !s.cc_owner ? LAP_MIXRF_IDLE : s.sweeping ? LAP_MIXRF_SWEEP : s.capture_requested ? LAP_MIXRF_PULSES : LAP_MIXRF_LISTEN,
                  !s.scan_owner ? LAP_MIXRF_IDLE : s.packets ? LAP_MIXRF_PACKETS : LAP_MIXRF_ACTIVITY,
                  !s.nfc_owner ? LAP_MIXRF_IDLE : s.card_requested ? LAP_MIXRF_CARDS : LAP_MIXRF_FIELD },
        .card = s.card_present, .field = s.nfc_field, .hz = s.frequency,
        .level = s.receiving && s.rssi > -200 ? (int16_t)(s.rssi * 10) : INT16_MIN, .atqa = s.card_atqa,
        .levels = s.samples, .bursts = s.raw_captures, .bursts_lost = s.raw_overflows, .rows = s.sweeps, .hits = s.energy_hits,
        .field_samples = s.nfc_samples, .field_arrivals = s.nfc_events, .card_polls = s.card_polls, .card_answers = s.card_hits };
    memcpy(o.text, s.status, sizeof(o.text));
    memcpy(out, &o, o.size);
    return 0;
}
