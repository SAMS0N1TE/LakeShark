#ifndef LS_DMR_VIEW_H
#define LS_DMR_VIEW_H
#include "call_archive.h"
#include "dmr_app.h"
#include "dmr_listen.h"
#include "dmr_voice.h"
#include "ls_motion.h"

static dmr_listen_t s_dmr_filter = {.colour_code = -1};
static dmr_watch_t s_dmr_snapshot;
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
static const char *dmr_cls(dmr_sync_class_t c)
{
    switch (c) {
    case DMR_SYNC_BS_VOICE: return "BSV";
    case DMR_SYNC_BS_DATA:  return "BSD";
    case DMR_SYNC_MS_VOICE: return "MSV";
    case DMR_SYNC_MS_DATA:  return "MSD";
    default:                return "-";
    }
}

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

static tui_rect dmr_page(tui_surface *sf, tui_rect area)
{
    memset(&s_dmr_snapshot, 0, sizeof(s_dmr_snapshot));
    bool have = dmr_watch_get(&s_dmr_snapshot);
    int64_t now = esp_timer_get_time();
    char line[80], hold[16];
    uint8_t cyan = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    uint8_t yellow = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    snprintf(hold, sizeof(hold), "%u", (unsigned)s_dmr_filter.hold);
    ls_btn_t buttons[] = {
        {.label="P25", .key='1'}, {.label="SLOT", .value=dmr_slots[s_dmr_filter.slot], .key='s'},
        {.label="HOLD", .value=s_dmr_filter.hold ? hold : "OFF", .key='h', .on=s_dmr_filter.hold != 0},
        {.label="VOICE", .value=dmr_app_voice() ? "ON" : "OFF", .key='v', .on=dmr_app_voice()},
        ls_rsel_button(LS_RSEL_P25), ls_opt_button(&CTX_DMR), {.label="NXDN", .key='n'},
    };
    int bar_h = ls_tui_is_wide() ? 3 : 10;
    if (bar_h > area.h) bar_h = area.h;
    s_dmr_bar = tui_rect_make(area.x, area.y + area.h - bar_h, area.w, bar_h);
    tui_rect body = tui_rect_make(area.x, area.y, area.w, area.h - bar_h);
    if (ls_tui_compact() && area.h >= 8) {
        /* Desk: the keys are the window's one toolbar, at the top. */
        s_dmr_bar = tui_rect_make(area.x, area.y, area.w, 1);
        body = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
    }
    ls_btn_bar_raised_slot(sf, s_dmr_bar, buttons, 7, -1, LS_BTN_SLOT_QUICK);
    ls_safe_line(sf, body, body.y, "DMR TIER II / RECEIVE ONLY", cyan);
    /* The audio path selects its slot with the filter shown here, so hand
       the page's copy down before reading back what it chose. */
    dmr_app_set_filter(&s_dmr_filter);
    const unsigned on_air = dmr_app_slot();
    snprintf(line, sizeof(line), "AMBE+2 voice %s%s",
             dmr_app_voice() ? "ON" : "OFF / press V",
             on_air == 1 ? "  SLOT 1" : on_air == 2 ? "  SLOT 2" : "");
    ls_safe_line(sf, body, body.y + 1, line, LS_ATTR_DIM);
    unsigned selected = dmr_listen_select(&s_dmr_filter, &s_dmr_snapshot, now);
    for (unsigned i = 0; i < 2; ++i) {
        const dmr_call_t *c = &s_dmr_snapshot.call[i];
        tui_rect pane = tui_rect_make(body.x, body.y + 3 + i * 6, body.w, 6);
        if (pane.y + pane.h > body.y + body.h) continue;
        bool live = c->active && now >= c->last_us && now - c->last_us <= 1500000;
        snprintf(line, sizeof(line), "SLOT %u %c%s", i + 1, ls_motion_pip(live),
                 selected == i + 1 ? " SELECTED" : "");
        ls_panel_box(sf, pane, line, TUI_CYAN);
        if (!c->have_lc) {
            ls_safe_line(sf, pane, pane.y + 2, "No verified call", LS_ATTR_DIM);
            continue;
        }
        snprintf(line, sizeof(line), "CC %u  %s  %s", c->colour_code,
                 live ? "LIVE" : "ENDED",
                 !c->encrypted ? "CLEAR"
                 : s_dmr_filter.hear_encrypted ? "ENCRYPTED / PLAY"
                                               : "ENCRYPTED / MUTED");
        ls_safe_line(sf, pane, pane.y + 1, line, c->encrypted ? yellow : cyan);
        snprintf(line, sizeof(line), "%s %u", c->lc.flco == 0 ? "TG" : "DST",
                 (unsigned)c->lc.destination);
        ls_safe_line(sf, pane, pane.y + 2, line, cyan);
        /* Talker alias, when the radio sends one: what the operator typed. */
        snprintf(line, sizeof(line), "SRC %u%s%s", (unsigned)c->lc.source,
                 c->alias.text[0] ? "  " : "", c->alias.text);
        ls_safe_line(sf, pane, pane.y + 3, line, LS_ATTR_DIM);
        uint32_t ms = dmr_call_duration_ms(c, now);
        snprintf(line, sizeof(line), "%u.%us  %s", (unsigned)(ms / 1000),
                 (unsigned)(ms % 1000 / 100),
                 dmr_listen_matches(&s_dmr_filter, i + 1, c) ? "MATCH" : "FILTERED");
        ls_safe_line(sf, pane, pane.y + 4, line, LS_ATTR_DIM);
    }
    /* Both receivers feed the watcher: the dongle's C4FM path from the P25
       receive loop (app_p25.c), and the LR2021's from p25_lr_iq_run.inc -
       the latter only while this page is up, which is what P25.lr_dmr_listen
       carries. Neither steers anything. */
    snprintf(line, sizeof(line), "%s / %u bursts with no slot",
             have ? "Watching symbols" : "Start C4FM receiver",
             (unsigned)s_dmr_snapshot.unknown_slot);
    ls_safe_line(sf, body, body.y + 15, line, LS_ATTR_DIM);

    /* Where the chain stops. SYM rising says samples are arriving now, not
       that they once did; BRST is sync actually matching; ST and LC are how
       far past it a burst gets. A live SYM with BRST stuck at zero means the
       slicer is seeing something the sync hunt cannot recognise, which is a
       different fault from hearing nothing at all. */
    /* EYE first: it is the one number that says whether the slicer is
       looking at four levels or at noise, and everything below it is only
       worth reading once the eye is open. */
    snprintf(line, sizeof(line), "EYE %+d/%+d  SYM %luk  BRST %lu",
             (int)s_dmr_snapshot.sync_hi, (int)s_dmr_snapshot.sync_lo,
             (unsigned long)(s_dmr_snapshot.symbols / 1000u),
             (unsigned long)s_dmr_snapshot.bursts);
    ls_safe_line(sf, body, body.y + 16, line, LS_ATTR_DIM);
    snprintf(line, sizeof(line), "ST %lu  LC %lu  %s e%u  POL %s",
             (unsigned long)s_dmr_snapshot.slot_type_ok,
             (unsigned long)s_dmr_snapshot.lc_ok,
             dmr_cls(s_dmr_snapshot.last_class),
             (unsigned)s_dmr_snapshot.last_sync_errors,
             s_dmr_snapshot.polarity < 0 ? "?"
             : s_dmr_snapshot.inverted ? "INV" : "NRM");
    ls_safe_line(sf, body, body.y + 17, line, LS_ATTR_DIM);
    /* Where a checked block dies. BPTC ok with LC still zero says the block
       decoded and its contents failed parity - a protected or absent LC,
       which no amount of signal will fix. BPTC fail with ok at zero says the
       bits never got that far. EMB is the same question for the embedded LC
       that voice bursts B-F carry, which is the other way a call can be
       identified. */
    snprintf(line, sizeof(line), "BP %u  ENC %s  SEL %u  VB %lu  BPTC %lu/%lu  EMB %lu/%lu  C%lu H%lu",
             dmr_voice_bp_key(),
             s_dmr_filter.hear_encrypted ? "on" : "off",
             dmr_app_slot(),
             (unsigned long)s_dmr_snapshot.voice_bursts,
             (unsigned long)s_dmr_snapshot.bptc_ok,
             (unsigned long)s_dmr_snapshot.bptc_fail,
             (unsigned long)s_dmr_snapshot.emb_lc_ok,
             (unsigned long)s_dmr_snapshot.emb_lc_fail,
             (unsigned long)s_dmr_snapshot.csbk_ok,
             (unsigned long)s_dmr_snapshot.data_hdr_ok);
    ls_safe_line(sf, body, body.y + 18, line, LS_ATTR_DIM);
    return tui_rect_make(body.x, body.y + 19, body.w, body.h > 21 ? body.h - 19 : 0);
}

#include "ls_dmr_radio.h"

static __attribute__((noinline)) void draw_dmr(tui_surface *sf, tui_rect area)
{
    tui_rect wf;
    if (!(s_nxdn & 1) || !nxdn_view_draw(sf, area, s_hint, sizeof(s_hint), !(s_nxdn & 2), &wf)) {
        s_nxdn &= 2;
        s_wk_shown = s_dmr_radio && wk_fits(area);
        wf = s_wk_shown ? dmr_radio(sf, area) : dmr_page(sf, area);
    }
    if (wf.h > 0) {
        ls_wf_source_select(LS_WF_SRC_P25);
        ls_wf_source_pump();
        ls_wf_draw_mini(sf, wf);
    } else ls_wf_source_release();
}
#endif
