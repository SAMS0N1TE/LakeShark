#ifndef LS_DMR_VIEW_H
#define LS_DMR_VIEW_H
#include "ls_talk_view.h"
#include "call_archive.h"
#include "dmr_app.h"
#include "dmr_listen.h"
#include "dmr_voice.h"
#include "ls_motion.h"

static dmr_listen_t s_dmr_filter = {.colour_code = -1};
static dmr_watch_t s_dmr_snapshot;
/* The decoder shown is DMR: VFO, WATERFALL and TALK are its views. */
static bool s_dmr;
static tui_rect s_dmr_bar;
static const char *const dmr_slots[] = {"BOTH", "1", "2"};
static double dmr_slot_get(const ls_opt_t *o) { (void)o; return s_dmr_filter.slot; }
static void dmr_slot_set(const ls_opt_t *o, double v)
{ (void)o; if (v >= 0 && v <= 2) s_dmr_filter.slot = (unsigned)v; }
static void dmr_slot_show(const ls_opt_t *o, char *out, size_t n)
{ (void)o; snprintf(out, n, "%s", dmr_slots[s_dmr_filter.slot]); }
/* MUTED is the default and the promise. The other setting hands the
   encrypted-flagged payload to the vocoder: with no key, or the wrong one,
   that is noise; with a matching Basic Privacy key set below it is the
   actual speech, descrambled. Hence NOISE/DECODED - which of the two you
   get depends on the key. The archive still refuses the call unless
   "Record BP decoded" below is on as well. */
static const char *const dmr_enc_names[] = {"MUTED", "NOISE/DECODED"};
static int dmr_enc_get(const ls_opt_t *o)
{ (void)o; return s_dmr_filter.hear_encrypted ? 1 : 0; }
static void dmr_enc_set(const ls_opt_t *o, int v)
{ (void)o; s_dmr_filter.hear_encrypted = v != 0;
  settings_set_dmr_hear_encrypted(v != 0); }
/* DMR Basic Privacy key, 0..255. BP is a fixed scramble, not encryption; key
   0 is off. Reversing it is what a handset does, not key recovery. */
static double dmr_bp_get(const ls_opt_t *o) { (void)o; return (double)dmr_voice_bp_key(); }
static void dmr_bp_set(const ls_opt_t *o, double v)
{ (void)o; if (v >= 0 && v <= 255) { dmr_voice_set_bp_key((unsigned)v);
                                     settings_set_dmr_bp_key((uint8_t)v); } }
static void dmr_bp_show(const ls_opt_t *o, char *out, size_t n)
{ (void)o; unsigned k = dmr_voice_bp_key(); if (k) snprintf(out, n, "KEY %u", k); else snprintf(out, n, "OFF"); }
static double dmr_cc_get(const ls_opt_t *o) { (void)o; return s_dmr_filter.colour_code; }
static void dmr_cc_set(const ls_opt_t *o, double v)
{ (void)o; if (v >= -1 && v <= 15) s_dmr_filter.colour_code = (int)v; }
static void dmr_cc_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    if (s_dmr_filter.colour_code < 0) snprintf(out, n, "ANY");
    else snprintf(out, n, "%d", s_dmr_filter.colour_code);
}
static void dmr_allow_show(const ls_opt_t *o, char *out, size_t n)
{ (void)o; snprintf(out, n, "%s", s_dmr_filter.text[0] ? s_dmr_filter.text : "ANY"); }
static const char *dmr_allow_get(const ls_opt_t *o) { (void)o; return s_dmr_filter.text; }
static void dmr_allow_set(const ls_opt_t *o, const char *text)
{
    (void)o;
    if (!dmr_listen_allow(&s_dmr_filter, text)) {
        ls_notice_t note = {.title = "DMR FILTER", .body = "Use up to 16 IDs, 1..16777215, separated by spaces or commas", .hue = TUI_YELLOW};
        ls_notify_post_quiet(&note);
    }
}
/* Its own switch, not P25's: the two receivers share a radio but not a
   reason to be archived together. */
static int dmr_record_get(const ls_opt_t *o)
{ (void)o; return call_archive_option(CALL_OPT_DMR) ? 1 : 0; }
static void dmr_record_set(const ls_opt_t *o, int v)
{ (void)o; call_archive_set_option(CALL_OPT_DMR, v ? 1 : 0); }
/* A call flagged encrypted is never written, which is the promise the DMR
   screen makes. This is the one exception, and it is off until asked for:
   the operator has set a Basic Privacy key, heard speech rather than a
   rasp, and says so. Nothing in the bits confirms the key, so the firmware
   cannot decide this on its own. Needs "Encrypted audio" on DECODED, a key
   other than 0, and "Record calls" on. Voice whose link control never
   checks out is covered too, and filed as TG 0. Kept across restarts with
   the rest of the archive's switches. */
static int dmr_record_bp_get(const ls_opt_t *o)
{ (void)o; return call_archive_option(CALL_OPT_DMR_BP) ? 1 : 0; }
static void dmr_record_bp_set(const ls_opt_t *o, int v)
{ (void)o; call_archive_set_option(CALL_OPT_DMR_BP, v ? 1 : 0); }
static const ls_opt_t OPT_DMR_FILTER[] = {
    {.label = "Slot", .kind = LS_OPT_LEVEL, .num = dmr_slot_get,
     .set_num = dmr_slot_set, .lo = 0, .hi = 2, .step = 1,
     .unit = "0 BOTH / 1 / 2", .show = dmr_slot_show},
    {.label = "Colour code", .kind = LS_OPT_LEVEL, .num = dmr_cc_get,
     .set_num = dmr_cc_set, .lo = -1, .hi = 15, .step = 1,
     .unit = "-1 ANY / 0..15", .show = dmr_cc_show},
    {.label = "Talkgroup allow list", .kind = LS_OPT_TEXT, .text = dmr_allow_get,
     .set_text = dmr_allow_set, .max = 127, .show = dmr_allow_show},
};
static const ls_opt_ctx_t CTX_DMR_FILTER = {
    .name = "FILTER", .job = LS_RSEL_P25, LS_OPT_ROWS(OPT_DMR_FILTER)};
/* PAGE is this page; RADIO draws the same receiver as a handheld (portrait)
   or a mobile radio's faceplate (landscape): ls_dmr_radio.h. */
static bool s_dmr_radio;
static const char *const dmr_look_names[] = {"PAGE", "RADIO"};
static int dmr_look_get(const ls_opt_t *o) { (void)o; return s_dmr_radio ? 1 : 0; }
static void dmr_look_set(const ls_opt_t *o, int v) { (void)o; s_dmr_radio = v != 0; }
/* The radio's glass: INVERT is a backlit LCD; FLASH blinks it on a new call. */
static bool s_wk_invert, s_wk_flash = true;
static const char *const dmr_glass_names[] = {"NORMAL", "INVERT"};
static int dmr_invert_get(const ls_opt_t *o) { (void)o; return s_wk_invert ? 1 : 0; }
static void dmr_invert_set(const ls_opt_t *o, int v) { (void)o; s_wk_invert = v != 0; }
static int dmr_flash_get(const ls_opt_t *o) { (void)o; return s_wk_flash ? 1 : 0; }
static void dmr_flash_set(const ls_opt_t *o, int v) { (void)o; s_wk_flash = v != 0; }
static const ls_opt_t OPT_DMR_GLASS[] = {
    {.label = "Look", .kind = LS_OPT_TOGGLE, .names = dmr_look_names,
     .get = dmr_look_get, .set = dmr_look_set},
    {.label = "Display", .kind = LS_OPT_TOGGLE, .names = dmr_glass_names,
     .get = dmr_invert_get, .set = dmr_invert_set},
    {.label = "Flash on a new call", .kind = LS_OPT_TOGGLE,
     .get = dmr_flash_get, .set = dmr_flash_set},
};
static const ls_opt_ctx_t CTX_DMR_GLASS = {
    .name = "RADIO LOOK", .job = LS_RSEL_P25, LS_OPT_ROWS(OPT_DMR_GLASS)};
static const ls_opt_t OPT_DMR[] = {
    {.label = "Receive filters", .kind = LS_OPT_MENU, .sub = &CTX_DMR_FILTER},
    {.label = "Encrypted audio", .kind = LS_OPT_TOGGLE, .names = dmr_enc_names,
     .get = dmr_enc_get, .set = dmr_enc_set},
    {.label = "Basic Privacy key", .kind = LS_OPT_LEVEL, .num = dmr_bp_get,
     .set_num = dmr_bp_set, .lo = 0, .hi = 255, .step = 1,
     .unit = "0 OFF / 1..255", .show = dmr_bp_show},
    {.label = "Record calls", .kind = LS_OPT_TOGGLE,
     .get = dmr_record_get, .set = dmr_record_set},
    {.label = "Record BP decoded", .kind = LS_OPT_TOGGLE,
     .get = dmr_record_bp_get, .set = dmr_record_bp_set},
    {.label = "Look", .kind = LS_OPT_TOGGLE, .names = dmr_look_names,
     .get = dmr_look_get, .set = dmr_look_set},
    {.label = "Radio display", .kind = LS_OPT_MENU, .sub = &CTX_DMR_GLASS},
    LS_CALLS_MENU,
};
static const ls_opt_ctx_t CTX_DMR = {
    .name = "DMR", .job = LS_RSEL_P25, LS_OPT_ROWS(OPT_DMR)};

static void dmr_hold(void)
{
    if (s_dmr_filter.hold) { s_dmr_filter.hold = 0; return; }
    /* The talkgroup picked in the lanes, else the call on the air. */
    if (ls_talk_picked()) { s_dmr_filter.hold = ls_talk_picked(); return; }
    dmr_watch_get(&s_dmr_snapshot);
    int64_t now = esp_timer_get_time();
    for (unsigned i = 0; i < 2; ++i) {
        const dmr_call_t *c = &s_dmr_snapshot.call[i];
        if (c->active && now >= c->last_us && now - c->last_us <= 1500000 &&
            dmr_listen_matches(&s_dmr_filter, i + 1, c)) {
            s_dmr_filter.hold = c->lc.destination;
            return;
        }
    }
}
static void dmr_talk_hold(uint32_t tg) { s_dmr_filter.hold = tg; }
static ls_talk_ask_t dmr_ask(void)
{
    return (ls_talk_ask_t){.sys = LS_TALK_DMR, .held = s_dmr_filter.hold, .hold = dmr_talk_hold};
}

/* What the receiver has, read once a frame. */
static bool s_dmr_have, s_dmr_sync;
static unsigned s_dmr_heard;                /* the slot listened to, 0 for none  */
static void dmr_tick(void)
{
    static uint32_t bursts;
    static int64_t burst_us;
    const int64_t now = esp_timer_get_time();
    memset(&s_dmr_snapshot, 0, sizeof(s_dmr_snapshot));
    s_dmr_have = dmr_watch_get(&s_dmr_snapshot);
    if (s_dmr_snapshot.bursts != bursts) { bursts = s_dmr_snapshot.bursts; burst_us = now; }
    s_dmr_sync = s_dmr_have && bursts && now - burst_us < 500000 && dmr_watch_verdict(&s_dmr_snapshot) == DMR_VERDICT_DMR;
    /* The audio path selects its slot with the filter shown here, so hand
       the page's copy down before reading back what it chose. */
    dmr_app_set_filter(&s_dmr_filter);
    s_dmr_heard = dmr_listen_select(&s_dmr_filter, &s_dmr_snapshot, now);
}
/* The call to put a name to: the one heard, else one that is on the air. */
static const dmr_call_t *dmr_live(unsigned *slot)
{
    const int64_t now = esp_timer_get_time();
    for (unsigned i = 0; i < 3; i++) {
        const unsigned n = i ? i : s_dmr_heard;
        if (!n) continue;
        const dmr_call_t *c = &s_dmr_snapshot.call[n - 1];
        if (c->active && c->have_lc && now - c->last_us <= DMR_CALL_TIMEOUT_US) { *slot = n; return c; }
    }
    *slot = 0;
    return NULL;
}
static int dmr_chips(ls_radio_chip_t *chip)
{
    static char cc[8], bp[8];
    unsigned slot;
    const dmr_call_t *c = dmr_live(&slot);
    int n = 0;
    chip[n++] = (ls_radio_chip_t){"DMR", true, TUI_CYAN};
    chip[n++] = (ls_radio_chip_t){s_dmr_sync ? "SYNC" : "NO SYNC", s_dmr_sync, TUI_GREEN};
    if (s_dmr_sync) {
        snprintf(cc, sizeof(cc), "CC %u", (unsigned)(s_dmr_snapshot.colour_code & 15u));
        chip[n++] = (ls_radio_chip_t){cc, true, TUI_BLUE};
    }
    if (c && c->encrypted) {
        const unsigned key = s_dmr_filter.hear_encrypted ? dmr_voice_bp_key() : 0;
        if (key) snprintf(bp, sizeof(bp), "BP %u", key & 255u);
        chip[n++] = (ls_radio_chip_t){key ? bp : "ENC", true, key ? TUI_MAGENTA : TUI_RED};
    }
    return n;
}

/* The two lanes, where they were drawn, and a tap on them: a lane is heard
   alone, a second tap gives both back; its key holds its talkgroup. */
static tui_rect s_lanes;
static bool s_lane_keys;
static void dmr_lanes(tui_surface *sf, tui_rect r)
{
    /* Before anything on the channel was DMR, what is on the channel. */
    bool any = dmr_watch_verdict(&s_dmr_snapshot) == DMR_VERDICT_DMR || s_dmr_snapshot.bursts;
    for (int i = 0; i < ls_talk_count() && !any; i++) any = ls_talk_at(i)->sys == LS_TALK_DMR;
    if (!any) {
        ls_wf_source_select(LS_WF_SRC_P25);
        ls_wf_source_pump();
        ls_wf_draw_mini(sf, r);
        return;
    }
    ls_wf_source_release();
    r = ls_clear_side_camera(r);
    s_lanes = r;
    s_lane_keys = r.w >= 40 && !ls_tui_real_keys() && !ls_tui_compact();
    if (!ls_talk_slots(sf, r, &s_dmr_snapshot, &s_dmr_filter, s_dmr_heard)) {
        s_lanes.h = 0;
        if (r.h >= 5) ls_panel_notice(sf, r, "TIME SLOTS", "The TALK module is not on the board", "UPDATE brings it");
    }
}
static bool dmr_lane_touch(int col, int row)
{
    if (s_lanes.h <= 0 || !tui_rect_contains(s_lanes, col, row)) return false;
    for (unsigned n = 1; n <= 2; n++) {
        const tui_rect lane = ls_talk_slot_rect(s_lanes, n);
        const dmr_call_t *c = &s_dmr_snapshot.call[n - 1];
        if (!tui_rect_contains(lane, col, row)) continue;
        if (s_lane_keys && c->have_lc && c->group && tui_rect_contains(ls_talk_slot_hold(lane), col, row))
            s_dmr_filter.hold = s_dmr_filter.hold == c->lc.destination ? 0 : c->lc.destination;
        else s_dmr_filter.slot = s_dmr_filter.slot == n ? 0 : n;
    }
    return true;
}

#include "ls_dmr_radio.h"

/* NXDN's page and the handheld look; DMR's own page is P25's (scr_p25.c). */
static __attribute__((noinline)) bool draw_dmr(tui_surface *sf, tui_rect area)
{
    tui_rect wf;
    s_wk_shown = false;
    if (!(s_nxdn & 1) || !nxdn_view_draw(sf, area, s_hint, sizeof(s_hint), !(s_nxdn & 2), &wf)) {
        s_nxdn &= 2;
        if (!s_dmr_radio || !wk_fits(area)) return false;
        s_wk_shown = true;
        wf = dmr_radio(sf, area);
    }
    if (wf.h > 0) {
        ls_wf_source_select(LS_WF_SRC_P25);
        ls_wf_source_pump();
        ls_wf_draw_mini(sf, wf);
    } else ls_wf_source_release();
    return true;
}
#endif
