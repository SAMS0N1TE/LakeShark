/* The keyboard's three radios on the PC: one made-up set of readings behind
   the MIXRF screen, REC, FIND and an SDK app's lap_mixrf_* calls.

   Everything is worked out from the clock (esp_timer) and the settings asked
   for, never from chance, so the same run gives the same picture. On the air:
     sub-GHz   a noise floor near -103 dBm that breathes, and carriers that
               come and go every half second: 315.000, 432.600, 433.920,
               434.420, 868.350, 906.880, 915.000 and 922.300 MHz
     pulses    a fixed-code remote on the listened frequency every 4 s (OOK),
               or a 2-FSK frame when the profile asks for FSK
     2.4 GHz   two busy Wi-Fi channels (6 and 11), a hopper, three beacons
     packets   one 8-byte payload with a counter every 740 ms
     NFC       nothing, until told otherwise
   Ownership is the firmware's own (ls_mixrf_control.h), and so are the
   limits (ls_mixrf_live.h). It is not RF: no level here is a prediction.

   LSSIM_MIXRF, or the script step "mixrf=WORD", picks a state: card (a card
   lies on the loop; card:NAME[,NAME] says which), reader (another reader's field), none (no keyboard),
   busy (REC holds the CC1101), blank (nothing read yet), wait (the probe has
   not finished). An empty word goes back to the usual air. */
#include "ls_mixrf.h"
#include "ls_mixrf_control.h"
#include "ls_mixrf_live.h"
#include "ls_mixrf_raw.h"
#include "nfc_chip_fake.h"
#include "esp_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ls_mixrf_status_t mix;
static cc_plan_t cc;
static packet_plan_t pipe;
static bool nfc_on, nfc_cards, have_tag;
static int sends;
static char word[64];
static bool scripted;
static uint8_t cc_reg[0x2f], nrf_reg[32], nrf_addr[7][5], nfc_reg[2][64], cc_state;    /* the chips, for lap_mixrf_spi */
static uint32_t cc_made, nrf_made;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static uint32_t rnd(uint32_t a, uint32_t b)
{
    uint32_t h = a * 2654435761u ^ b * 40503u;
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    return h;
}
static const char *state(void)
{
    const char *e = scripted ? word : getenv("LSSIM_MIXRF");
    return e ? e : "";
}
static bool is(const char *w)
{
    return !strcmp(state(), w);
}
/* card, or card:ntag216,iso15693: which tags lie there (nfc_chip_fake.h). */
static bool on_loop(void) { return is("card") || !strncmp(state(), "card:", 5); }

bool ls_mixrf_sim_command(const char *c)
{
    if (strncmp(c, "mixrf=", 6)) return false;
    snprintf(word, sizeof(word), "%s", c + 6);
    scripted = true;
    if (is("none")) { ls_mixrf_detached(&mix); nfc_on = nfc_cards = false; }
    else if (mix.ready) ls_mixrf_start();
    return true;
}
/* A test starts from a keyboard nobody has asked for yet. */
void ls_mixrf_sim_reset(void)
{
    memset(&mix, 0, sizeof(mix));
    nfc_on = nfc_cards = have_tag = scripted = false;
    word[0] = 0;
    sends = 0;
    cc_made = nrf_made = 0;
    memset(nfc_reg, 0, sizeof(nfc_reg));
}
int ls_mixrf_sim_sends(void) { return sends; }

/* ---- presence and status ---- */
bool ls_mixrf_start(void)
{
    if (is("wait")) { mix.busy = true; return true; }
    const bool fitted = !is("none");
    mix.busy = false;
    mix.ready = true;
    mix.keyboard = mix.power = mix.cc = mix.nfc = mix.nrf = fitted;
    mix.cc_version = 0x14; mix.nfc_identity = 0x2a;
    strcpy(mix.status, fitted ? "SIMULATED keyboard radios" : "Keyboard board not found");
    if (is("busy")) mix.cc_owner = LS_MIXRF_OWNER_REC;
    return true;
}
bool ls_mixrf_probe(void) { return ls_mixrf_start(); }
void ls_mixrf_snapshot(ls_mixrf_status_t *out)
{
    if (mix.receiving) mix.samples = now_ms() / 100;
    mix.nfc_field = nfc_on && is("reader");
    mix.card_present = nfc_cards && on_loop();
    if (mix.card_present) { mix.card_atqa = 0x0044; mix.card_polls = mix.card_hits = now_ms() / 480; }
    if (nfc_on || nfc_cards) mix.nfc_samples = now_ms() / 240;
    if (out) *out = mix;
}
void ls_mixrf_diagnostics(void) {}

/* ---- requests ---- */
ls_mixrf_answer_t ls_mixrf_cc_start(ls_mixrf_owner_t owner, uint32_t hz, uint32_t step, uint8_t bins,
                                    bool pulses, ls_mixrf_profile_t profile)
{
    cc_plan_t p = { .hz = hz, .step = step, .bins = bins, .pulses = pulses, .profile = profile };
    if (!cc_plan_valid(&p)) return LS_MIXRF_RANGE;
    if (!ls_mixrf_cc_request(&mix, owner, true, hz, false))
        return ls_mixrf_refused(&mix, mix.cc, mix.cc_owner, owner, false);
    cc = p;
    mix.sweeping = bins != 0;
    mix.receiving = true;
    mix.capturing = mix.capture_requested = pulses;
    mix.frequency = hz;
    mix.rssi = -78;
    snprintf(mix.status, sizeof(mix.status), bins ? "SIMULATED keyboard radios" : "SIMULATED: listening on %.3f MHz", hz / 1e6);
    return LS_MIXRF_OK;
}
ls_mixrf_answer_t ls_mixrf_nrf_start(ls_mixrf_owner_t owner, uint8_t channel, uint32_t address, uint8_t width, bool crc)
{
    const packet_plan_t p = { address, channel, width, crc };
    if (width && !packet_valid(p)) return LS_MIXRF_RANGE;
    if (!mix.nrf || mix.busy || !ls_mixrf_claim(&mix.scan_owner, owner, true))
        return ls_mixrf_refused(&mix, mix.nrf, mix.scan_owner, owner, false);
    pipe = p;
    mix.scan_requested = true;
    mix.packets = width != 0;
    mix.scanning = !width;
    mix.channel = channel;
    mix.sweeps = 12; mix.energy_hits = 82;
    for (int i = 0; i < LS_MIXRF_CHANNELS; i++)
        mix.occupancy[i] = (i >= 10 && i < 22) ? 160 : (i >= 55 && i < 62) ? 90 : 0;
    return LS_MIXRF_OK;
}
ls_mixrf_answer_t ls_mixrf_nfc_start(ls_mixrf_owner_t owner, bool cards)
{
    if (!mix.nfc || mix.busy || !ls_mixrf_claim(&mix.nfc_owner, owner, true))
        return ls_mixrf_refused(&mix, mix.nfc, mix.nfc_owner, owner, false);
    nfc_on = true; nfc_cards = cards;
    mix.nfc_requested = mix.nfc_watching = true;
    mix.card_requested = mix.card_scanning = cards;
    return LS_MIXRF_OK;
}
static mixrf_raw_t raw;
void ls_mixrf_release(ls_mixrf_owner_t owner, unsigned radios)
{
    if (owner == LS_MIXRF_OWNER_APP_2) raw_drop(&raw, radios);
    if ((radios & LS_MIXRF_SUBGHZ) && mix.cc_owner == owner) {
        ls_mixrf_cc_request(&mix, owner, false, 0, false);
        mix.sweeping = mix.receiving = mix.capturing = false;
    }
    if ((radios & LS_MIXRF_24G) && mix.scan_owner == owner) {
        mix.scan_owner = LS_MIXRF_OWNER_NONE;
        mix.scan_requested = mix.scanning = mix.packets = false;
    }
    if ((radios & LS_MIXRF_NFC) && mix.nfc_owner == owner) {
        mix.nfc_owner = LS_MIXRF_OWNER_NONE;
        nfc_on = nfc_cards = false;
        mix.nfc_requested = mix.nfc_watching = mix.card_requested = mix.card_scanning = false;
    }
}
void ls_mixrf_stop(void) { ls_mixrf_release(LS_MIXRF_OWNER_MONITOR, LS_MIXRF_SUBGHZ | LS_MIXRF_24G | LS_MIXRF_NFC); }

/* The screens' own calls, on the same three. */
bool ls_mixrf_listen(uint32_t hz, bool pulses, ls_mixrf_profile_t profile)
{ return ls_mixrf_cc_start(LS_MIXRF_OWNER_MONITOR, hz, 0, 0, pulses, profile) == LS_MIXRF_OK; }
bool ls_mixrf_sweep(uint32_t first_hz, uint32_t step_hz, uint8_t bins, ls_mixrf_profile_t profile)
{ return bins >= 2 && ls_mixrf_cc_start(LS_MIXRF_OWNER_MONITOR, first_hz, step_hz, bins, false, profile) == LS_MIXRF_OK; }
bool ls_mixrf_receive_owned(ls_mixrf_owner_t owner, bool on, uint32_t hz)
{
    if (on) return ls_mixrf_cc_start(owner, hz, 0, 0, owner == LS_MIXRF_OWNER_REC || owner == LS_MIXRF_OWNER_APP,
                                     (ls_mixrf_profile_t){ false, 650, 3800 }) == LS_MIXRF_OK;
    const bool ok = !mix.cc_owner || mix.cc_owner == owner;
    ls_mixrf_release(owner, LS_MIXRF_SUBGHZ);
    return ok;
}
bool ls_mixrf_receive(bool on, uint32_t hz) { return ls_mixrf_receive_owned(LS_MIXRF_OWNER_MONITOR, on, hz); }
bool ls_mixrf_capture(bool on, uint32_t hz) { return ls_mixrf_receive_owned(LS_MIXRF_OWNER_REC, on, hz); }
bool ls_mixrf_scan_owned(ls_mixrf_owner_t owner, bool on)
{
    if (on) return ls_mixrf_nrf_start(owner, 0, 0, 0, false) == LS_MIXRF_OK;
    const bool ok = !mix.scan_owner || mix.scan_owner == owner;
    ls_mixrf_release(owner, LS_MIXRF_24G);
    return ok;
}
bool ls_mixrf_scan(bool on) { return ls_mixrf_scan_owned(LS_MIXRF_OWNER_MONITOR, on); }
bool ls_mixrf_packets(uint8_t channel, uint32_t address, uint8_t width, bool crc)
{ return width && ls_mixrf_nrf_start(LS_MIXRF_OWNER_MONITOR, channel, address, width, crc) == LS_MIXRF_OK; }
bool ls_mixrf_nfc_auto(bool on)
{
    if (on) return ls_mixrf_nfc_start(LS_MIXRF_OWNER_MONITOR, true) == LS_MIXRF_OK;
    ls_mixrf_release(LS_MIXRF_OWNER_MONITOR, LS_MIXRF_NFC);
    return true;
}
bool ls_mixrf_nfc_watch(bool on)
{
    if (on) return ls_mixrf_nfc_start(LS_MIXRF_OWNER_MONITOR, false) == LS_MIXRF_OK;
    return ls_mixrf_nfc_auto(false);
}
bool ls_mixrf_card_scan(bool on)
{
    mix.card_polls = mix.card_tx = 12;
    return ls_mixrf_nfc_auto(on);
}
bool ls_mixrf_burst_send(int dbm) { (void)dbm; sends++; return true; }

/* ---- readings, newest first ---- */

/* The level at hz, dBm times two, at a moment. */
static int16_t level_at(uint32_t hz, uint32_t t)
{
    float v = -103.0f + (float)(rnd(hz / 1000, t / 90) % 90) / 15.0f;
    static const struct { uint32_t hz; float dbm, wide; uint16_t on; } S[] = {
        { 433920000, -52, 130, 55 }, { 434420000, -74, 90, 80 }, { 432600000, -83, 80, 100 },
        { 915000000, -61, 500, 60 }, { 906880000, -78, 600, 35 }, { 922300000, -86, 500, 90 },
        { 315000000, -58, 120, 50 }, { 868350000, -66, 120, 60 } };
    for (unsigned i = 0; i < sizeof(S) / sizeof(S[0]); i++) {
        if (rnd(t / 500, i) % 100 >= S[i].on) continue;
        const float d = ((float)hz - (float)S[i].hz) / 1000.0f / S[i].wide;
        const float at = S[i].dbm - d * d * 14.0f;
        if (at > v) v = at + (float)(rnd(t / 90, hz / 1000) % 30) / 15.0f;
    }
    return (int16_t)(v * 2);
}
bool ls_mixrf_spectrum(ls_mixrf_spectrum_t *o)
{
    if (!mix.sweeping || is("blank")) return false;
    o->ms = now_ms() / 330 * 330;
    o->first_hz = cc.hz; o->step_hz = cc.step; o->bins = cc.bins;
    for (int i = 0; i < cc.bins; i++) o->dbm2[i] = level_at(cc.hz + (uint32_t)i * cc.step, o->ms);
    return true;
}
bool ls_mixrf_level(unsigned age, ls_mixrf_level_t *o)
{
    if (age >= 128 || !mix.receiving || mix.sweeping || age > now_ms() / 100 || is("blank")) return false;
    o->ms = (now_ms() / 100 - age) * 100;
    o->hz = cc.hz;
    o->dbm2 = level_at(cc.hz, o->ms);
    return true;
}
bool ls_mixrf_burst(ls_mixrf_burst_t *o)
{
    /* The screens may look at a catch from before; an app only at its own. */
    if (is("blank") || (mix.cc_owner == LS_MIXRF_OWNER_APP_2 && !cc.pulses)) return false;
    memset(o, 0, sizeof(*o));
    static const uint32_t CODE = 0x5A3C96;
    const bool mine = cc.pulses && mix.receiving;
    o->ms = now_ms() / 4000 * 4000 - 1200;
    o->hz = mine ? cc.hz : 433920000;
    o->fsk = mine && cc.profile.fsk;
    if (o->fsk) {
        /* 9600 bit/s: a run of alternating bits, then the code, as tone runs */
        for (int i = 0; i < 24; i++) o->us[o->count++] = i & 1 ? -104 : 104;
        int run = 0;
        for (int i = 0; i < 25; i++) {
            const int bit = i < 24 ? (CODE >> (23 - i)) & 1 : 2;
            const int was = i ? (CODE >> (24 - i)) & 1 : bit;
            if (bit != was) { o->us[o->count] = (o->count & 1 ? -1 : 1) * 104 * run; o->count++; run = 0; }
            run++;
        }
    } else {
        /* a fixed-code remote: a long start, then 24 bits as long/short pairs */
        o->us[o->count++] = 350; o->us[o->count++] = -3500;
        for (int i = 0; i < 24; i++) {
            const bool one = (CODE >> (23 - i)) & 1;
            o->us[o->count++] = one ? 1050 : 350;
            o->us[o->count++] = one ? -350 : -1050;
        }
    }
    o->total = o->count;
    return true;
}
bool ls_mixrf_row(unsigned age, ls_mixrf_row_t *o)
{
    if (age >= 32 || !mix.scanning || age > now_ms() / 180 || is("blank")) return false;
    memset(o, 0, sizeof(*o));
    const uint32_t pass = now_ms() / 180 - age;
    o->ms = pass * 180;
    for (int c = 0; c < LS_MIXRF_CHANNELS; c++) {
        const uint32_t r = rnd(pass, (uint32_t)c) % 100;
        const int d6 = abs(c - 37), d11 = abs(c - 62);
        o->hit[c] = (d6 <= 9 && rnd(pass, 600) % 100 < 72 && r < 84) || (d11 <= 9 && rnd(pass, 1100) % 100 < 24 && r < 70) || r < 1;
    }
    o->hit[rnd(pass, 7) % 80] = 1; o->hit[rnd(pass, 9) % 80] = 1;
    if (rnd(pass, 3) % 3 == 0) o->hit[2] = 1;
    if (rnd(pass, 4) % 3 == 0) o->hit[26] = 1;
    if (rnd(pass, 5) % 3 == 0) o->hit[80] = 1;
    return true;
}
bool ls_mixrf_packet(unsigned age, ls_mixrf_packet_t *o)
{
    if (age >= 16 || !mix.packets || age > now_ms() / 740 || is("blank")) return false;
    memset(o, 0, sizeof(*o));
    static const uint8_t P[8] = { 0x01, 0x5a, 0x00, 0x17, 0x02, 0x64, 0x00, 0x9c };
    const uint32_t pass = now_ms() / 740 - age;
    o->ms = pass * 740; o->channel = pipe.channel; o->len = pipe.width; o->crc = pipe.crc;
    memcpy(o->data, P, pipe.width < 8 ? pipe.width : 8);
    if (pipe.width > 3) o->data[3] = (uint8_t)pass;
    return true;
}
bool ls_mixrf_nfc_point(unsigned age, ls_mixrf_nfc_point_t *o)
{
    if (age >= 64 || !nfc_on || age > now_ms() / 240 || is("blank")) return false;
    memset(o, 0, sizeof(*o));
    const uint32_t pass = now_ms() / 240 - age;
    o->ms = pass * 240;
    if (is("reader")) { o->level = age < 20; return true; }
    if (!nfc_cards) return true;
    o->card = true;
    const bool on = on_loop() && age < 26;
    o->level = (uint8_t)(on ? 11 + rnd(pass, 1) % 3 : rnd(pass, 2) % 2);
    o->result = on ? 3 : 0;
    return true;
}

/* ---- the chips' registers (lap_mixrf_spi) ----
   Their datasheets' reset values with the worker's own settings over them, as
   a reader would find them; the readings among them follow the made-up air. */
static void chips(void)
{
    static const uint8_t CC[0x2f] = { 0x0d, 0x2e, 0x2e, 0x47, 0xd3, 0x91, 0xff, 0x04, 0x32, 0x00, 0x00, 0x06, 0x00, 0x10, 0xb0, 0x71,
        0x57, 0x83, 0x30, 0x22, 0xf8, 0x35, 0x07, 0x30, 0x18, 0x16, 0x6c, 0x43, 0x40, 0x91, 0x87, 0x6b,
        0xf8, 0x56, 0x11, 0xe9, 0x2a, 0x00, 0x1f, 0x41, 0x00, 0x59, 0x7f, 0x3f, 0x81, 0x35, 0x09 };
    const uint32_t key = cc.hz ^ cc.profile.bps ^ (cc.profile.fsk ? 1u << 31 : 0u);
    if (mix.receiving && cc_made != key) {
        cc_made = key;
        memcpy(cc_reg, CC, sizeof(CC));
        const uint32_t f = (uint32_t)(((uint64_t)cc.hz << 16) / 26000000);
        cc_reg[0x0d] = (uint8_t)(f >> 16); cc_reg[0x0e] = (uint8_t)(f >> 8); cc_reg[0x0f] = (uint8_t)f;
        if (cc.profile.fsk) cc_reg[0x12] = 0x00;
        if (cc_plan_valid(&cc)) { cc_reg[0x10] = cc.regs.mdmcfg4; cc_reg[0x11] = cc.regs.mdmcfg3; cc_reg[0x15] = cc.regs.deviatn; }
        cc_state = 0x0d;
    }
    const uint32_t at = 1 + (pipe.channel | (uint32_t)pipe.width << 8 | (mix.packets ? 1u << 16 : 0u));
    if ((mix.scanning || mix.packets) && nrf_made != at) {
        nrf_made = at;
        memset(nrf_reg, 0, sizeof(nrf_reg));
        nrf_reg[0] = 0x0f; nrf_reg[3] = 1; nrf_reg[4] = 3; nrf_reg[6] = 7;
        nrf_reg[5] = pipe.channel; nrf_reg[2] = mix.packets; nrf_reg[0x11] = pipe.width;
        nrf_reg[0x0c] = 0xc3; nrf_reg[0x0d] = 0xc4; nrf_reg[0x0e] = 0xc5; nrf_reg[0x0f] = 0xc6;
        memset(nrf_addr, 0xe7, sizeof(nrf_addr)); memset(nrf_addr[1], 0xc2, 5);
        for (int i = 0; i < 3; i++) nrf_addr[0][i] = (uint8_t)(pipe.address >> 8 * i);
    }
    if (nfc_on && !nfc_reg[0][0x3f]) {
        nfc_reg[0][0x00] = 0x07; nfc_reg[0][0x02] = 0x81; nfc_reg[0][0x03] = 0x08; nfc_reg[0][0x0a] = 0x80;
        nfc_reg[0][0x0b] = 0x08; nfc_reg[0][0x0c] = 0x2d; nfc_reg[0][0x0e] = 0x55; nfc_reg[0][0x28] = 0x70;
        nfc_reg[0][0x2a] = 0x09; nfc_reg[0][0x2b] = 0x08; nfc_reg[0][0x31] = 0x10; nfc_reg[0][0x3f] = 0x2a;
        nfc_reg[1][0x0c] = 0x51;
    }
}
static uint8_t cc_status(unsigned reg)
{
    const uint32_t t = now_ms();
    switch (reg) {
    case 0x31: return 0x14;                                             /* VERSION */
    case 0x32: return (uint8_t)(int8_t)(rnd(t / 90, 5) % 7 - 3);        /* FREQEST */
    case 0x33: return (uint8_t)(rnd(t / 90, 6) % 60 + 20);              /* LQI */
    case 0x34: return (uint8_t)((level_at(cc.hz, t) / 2 + 74) * 2);     /* RSSI */
    case 0x35: return cc_state;                                         /* MARCSTATE */
    default: return 0;
    }
}
static void chip(unsigned radio, uint8_t *b, unsigned n)
{
    uint8_t rx[LS_MIXRF_RAW_MAX] = { 0 };
    chips();
    if (radio == LS_MIXRF_SUBGHZ) {
        const unsigned reg = b[0] & 0x3f;
        rx[0] = cc_state == 1 ? 0x0f : 0x1f;
        if (reg >= 0x30 && reg < 0x3e && !(b[0] & 0x40)) { if (reg == 0x34) cc_state = 0x0d; if (reg == 0x36) cc_state = 1; }
        for (unsigned i = 1; i < n; i++) {
            const unsigned r = reg + i - 1;
            if (reg >= 0x3e) rx[i] = 0;
            else if (reg >= 0x30) rx[i] = cc_status(reg);
            else if (b[0] & 0x80) rx[i] = cc_reg[r];
            else { rx[i] = rx[0]; cc_reg[r] = b[i]; }
        }
    } else if (radio == LS_MIXRF_24G) {
        const unsigned reg = b[0] & 0x1f;
        const int a = reg == 0x0a ? 0 : reg == 0x0b ? 1 : reg == 0x10 ? 6 : -1;
        nrf_reg[0x07] = 0x0e; nrf_reg[0x17] = 0x11;
        if (mix.scanning) nrf_reg[5] = (uint8_t)(now_ms() / 2 % LS_MIXRF_CHANNELS);
        nrf_reg[0x09] = mix.scanning && level_at(2400000 + nrf_reg[5], now_ms()) > -196;
        rx[0] = 0x0e;
        for (unsigned i = 1; i < n && b[0] < 0x40; i++) {
            uint8_t *r = a < 0 ? &nrf_reg[reg] : &nrf_addr[a][(i - 1) % 5];
            if (b[0] & 0x20) *r = b[i]; else rx[i] = *r;
        }
    } else {
        const unsigned at = b[0] == 0xfb, reg = b[at] & 0x3f;
        for (unsigned i = at + 1; i < n && b[0] != 0x9f; i++) {
            uint8_t *r = &nfc_reg[at][(reg + i - at - 1) & 63];
            if (b[at] & 0x40) rx[i] = *r; else *r = b[i];
        }
    }
    memcpy(b, rx, n);
}
int ls_mixrf_raw(unsigned radio, const uint8_t *tx, unsigned n)
{
    const ls_mixrf_owner_t o = radio == LS_MIXRF_SUBGHZ ? mix.cc_owner : radio == LS_MIXRF_24G ? mix.scan_owner : mix.nfc_owner;
    return o == LS_MIXRF_OWNER_APP_2 ? raw_put(&raw, radio, tx, n) : -1;
}
/* The worker's turn comes when somebody asks: a result is never there at once. */
int ls_mixrf_raw_result(int ticket, uint8_t *rx, unsigned cap)
{
    const int got = raw_take(&raw, ticket, rx, cap);
    int i;
    while ((i = raw_next(&raw)) >= 0) { chip(raw.e[i].radio, raw.e[i].b, raw.e[i].n); raw.e[i].state = RAW_DONE; }
    return got;
}

/* ---- one tag, for the MIXRF screen ---- */
/* A module's own work goes to the made-up chip and the tags in front of it. */
static ls_mixrf_look_t nfc_look;
static fake_tag_t loop_tag[4];
static const char *loop_has(void)
{
    static char have[64];
    static bool first = true;
    const char *w = state(), *names = !strncmp(w, "card:", 5) ? w + 5 : "ntag215";
    if (!first && !strcmp(have, names)) return have;
    first = false;
    snprintf(have, sizeof(have), "%s", names);
    fake_reset();
    char t[64];
    snprintf(t, sizeof(t), "%s", have);
    int n = 0;
    for (char *p = strtok(t, ","); p && n < 4; p = strtok(NULL, ","), n++)
        if (fake_make(&loop_tag[n], p)) { loop_tag[n].uid[0] = (uint8_t)(loop_tag[n].uid[0] + n * 0x34); fake_put(&loop_tag[n]); }
    return have;
}
void ls_mixrf_nfc_look(ls_mixrf_look_t f) { nfc_look = f; }
bool ls_mixrf_nfc_job(ls_mixrf_job_t job)
{
    if (!mix.nfc) return false;
    loop_has();
    fake_tag_t *kept[8];
    memcpy(kept, fake.tag, sizeof(kept));
    if (!on_loop()) memset(fake.tag, 0, sizeof(fake.tag));
    job(&FAKE_IO);
    memcpy(fake.tag, kept, sizeof(kept));
    return true;
}
bool ls_mixrf_tag_read(void)
{
    have_tag = on_loop();
    strcpy(mix.status, have_tag ? "Tag read" : "No tag answered");
    return true;
}
bool ls_mixrf_tag_write(const uint8_t *ndef, size_t len) { (void)ndef; (void)len; return have_tag; }
bool ls_mixrf_tag(ls_mixrf_tag_t *o)
{
    if (!have_tag) return false;
    memset(o, 0, sizeof(*o));
    static const uint8_t UID[7] = { 0x04, 0xa1, 0x5c, 0x32, 0x7b, 0x1e, 0x80 };
    memcpy(o->uid, UID, 7);
    o->uid_len = 7; o->atqa = 0x0044; o->sak = 0; o->capacity = 492; o->writable = true; o->ms = now_ms();
    strcpy(o->type, "NTAG215");
    strcpy(o->status, "492 bytes, can be written");
    static const char URL[] = "example.com/trail/north-lake";
    static const char TXT[] = "Gate code changes Friday";
    uint8_t *m = o->ndef;
    size_t n = 0;
    m[n++] = 0x91; m[n++] = 1; m[n++] = (uint8_t)sizeof(URL); m[n++] = 'U'; m[n++] = 4;
    memcpy(m + n, URL, sizeof(URL) - 1); n += sizeof(URL) - 1;
    m[n++] = 0x51; m[n++] = 1; m[n++] = (uint8_t)(sizeof(TXT) + 2); m[n++] = 'T'; m[n++] = 2; m[n++] = 'e'; m[n++] = 'n';
    memcpy(m + n, TXT, sizeof(TXT) - 1); n += sizeof(TXT) - 1;
    o->len = (uint16_t)n;
    return true;
}
