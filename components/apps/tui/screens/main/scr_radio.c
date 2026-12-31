/* RADIO: the RX HEAD's screen - one receiver, its decoders as plugins.

   Behind CONFIG_LS_RX_HEAD (off by default) while it grows: the receiver it
   shows is FM's (lakeshark_fm_rx_head), whose presets name the plugins.

     the shared rail     RADIO chip, the plugins as mode chips (SHED when the
                         receiver is behind), REC; the frequency in the
                         glass's figures and the squelch meter under it,
                         drawn by the same ls_radio_glass_* every receiver uses;
     the waterfall strip ls_wf_draw_mini on the FM source, the one spectrum;
     the tabs            one per attached plugin, in its own hue;
     the panel           the focused plugin's own (rx_panels/), which keeps
                         that decoder's look: the pager's tape and pages, the
                         voice's speaker, APRS's stations;
     the deck            RADIO r, MODE m, OPTIONS o, CALLS c, SWEEP w.

   It reads FM's state and the plugin descriptors only: a preset change frees
   plugin state on the receive task, so nothing here touches it. */
#if defined(CONFIG_LS_RX_HEAD) && CONFIG_LS_RX_HEAD

#include "../../ls_rf_panel.h"
static const char gain_owner;
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_deskframe.h"
/* The receiver's glass, the spectrum and a decoder's panel are art made for
   the black screen: in a desk window each is drawn on its own black glass in
   its own colours, the same in every scheme. */
#if LS_TUI_HAS_COMPACT
#define RADIO_ART(r, call) LS_DF_ART(sf, r, call)
#else
#define RADIO_ART(r, call) LS_DF_ART(sf, r, call)
#endif
#include "../../ls_i18n.h"
#include "../../ls_radio_panel.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_picker.h"
#include "../../ls_calls.h"
#include "../../ls_waterfall.h"
#include "../../ls_square_tune.h"
#include "../../ls_wf_drag.h"
#include "../../ls_quick.h"
#include "../../ls_action.h"
#include "../../ls_wf_source.h"
#include "../../ls_app.h"
#include "../../rx_panels/ls_rx_panel.h"
#include "ls_rx_head.h"
#include "apps/fm/fm_state.h"
#include "apps/fm/fm_dsp.h"
#include "lakeshark_backend.h"
#include "esp_attr.h"
#include <stdio.h>
#include <string.h>

static char s_hint[96] = "r radio  m mode  o options  TAB decoder";
static EXT_RAM_BSS_ATTR ls_radio_glass_t s_glass;
static uint32_t s_frame;
static int s_focus = -1;               /* which plugin's panel; -1 the decoder */
static tui_rect s_tabs, s_deck, s_panel;
static const ls_rx_panel_t *s_shown;

/* ---- presets: what MODE offers --------------------------------------------- */

typedef struct { const char *name, *detail; int mode; bool voice; ls_rsel_job_t job; } preset_t;
static const preset_t PRESETS[] = {
    { "LISTEN NFM",     "voice, squelch and tone",          FM_MODE_LISTEN, false, LS_RSEL_FM },
    { "POCSAG",         "pagers, three baud rates",         FM_MODE_POCSAG, false, LS_RSEL_PAGER },
    { "POCSAG + VOICE", "pagers with the channel audible",  FM_MODE_POCSAG, true,  LS_RSEL_PAGER },
    { "FLEX",           "pagers, 1600-6400 bps",            FM_MODE_FLEX,   false, LS_RSEL_PAGER },
    { "APRS",           "packets, 144.39 MHz",              FM_MODE_APRS,   false, LS_RSEL_FM },
    { "SAME",           "weather radio alerts",             FM_MODE_SAME,   false, LS_RSEL_FM },
    { "ACARS",          "aircraft datalink",                FM_MODE_ACARS,  false, LS_RSEL_ACARS },
    { "AIS",            "ships and their course",                  FM_MODE_AIS,    false, LS_RSEL_FM },
};
#define N_PRESETS ((int)(sizeof(PRESETS) / sizeof(PRESETS[0])))

static int preset_now(void)
{
    for (int i = 0; i < N_PRESETS; i++)
        if (PRESETS[i].mode == (int)FM.mode && PRESETS[i].voice == (FM.mode == FM_MODE_POCSAG && FM.pager_voice))
            return i;
    return 0;
}

static void preset_picked(int i)
{
    if (i < 0 || i >= N_PRESETS) return;
    lakeshark_fm_pager_voice(PRESETS[i].voice);
    lakeshark_fm_set_mode(PRESETS[i].mode);
    s_focus = -1;
}

static void open_presets(void)
{
    ls_picker_open("RECEIVE", preset_picked);
    for (int i = 0; i < N_PRESETS; i++) ls_picker_add(PRESETS[i].name, PRESETS[i].detail);
    ls_picker_select(preset_now());
}

static void radio_chosen(ls_rsel_radio_t r) { (void)r; }
static void open_radio(void) { ls_rsel_open_capture(PRESETS[preset_now()].job, radio_chosen, FM.freq_hz); }

/* ---- OPTIONS: the head's rows ---------------------------------------------- */

static int o_voice(const ls_opt_t *o) { (void)o; return FM.pager_voice; }
static void o_set_voice(const ls_opt_t *o, int v) { (void)o; lakeshark_fm_pager_voice(v != 0); }
static const char *pager_only(const ls_opt_t *o) { (void)o; return FM.mode == FM_MODE_POCSAG ? NULL : "POCSAG only"; }
static double o_squelch(const ls_opt_t *o) { (void)o; return lakeshark_fm_squelch_get(); }
static void o_set_squelch(const ls_opt_t *o, double v) { (void)o; lakeshark_fm_set_squelch((int)v); }
static const ls_opt_t OPT_HEAD[] = {
    { .label = "HEAR CHANNEL", .kind = LS_OPT_TOGGLE, .get = o_voice, .set = o_set_voice, .why_not = pager_only },
    { .label = "SQUELCH", .kind = LS_OPT_LEVEL, .num = o_squelch, .set_num = o_set_squelch,
      .lo = 0, .hi = 100, .step = 5, .unit = "0 opens on anything, 100 on nothing" },
};
static const ls_opt_ctx_t CTX_HEAD = { .name = "RADIO", .job = LS_RSEL_FM, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_HEAD) };

/* ---- the rail ----------------------------------------------------------------- */

static bool s_sq_gone;      /* the square face has no receiver: nothing on the glass may look live */
static void draw_glass(tui_surface *sf, tui_rect r, const ls_rx_head_t *h)
{
    const bool wide = ls_tui_is_wide() && !ls_tui_is_square();
    const bool square = ls_tui_is_square();
    if (square) ls_radio_bezel(sf, r, NULL);
    else ls_radio_glass_bezel(sf, r, "RX HEAD");
    const int x0 = r.x + 2, iw = r.w - 4, last = r.y + r.h - 2;
    if (iw < 16 || r.h < 4) return;

    /* The chips: the radio, then every plugin running, then what the focused
       panel adds (sync, baud). A plugin the receiver is shedding says so. */
    ls_radio_chip_t left[LS_RX_SLOTS + 4];
    int nl = 0;
    const ls_btn_t radio = ls_rsel_button(PRESETS[preset_now()].job);
    left[nl++] = (ls_radio_chip_t){ radio.value ? radio.value : "RADIO", true, TUI_CYAN };
    const int n = h ? h->n : 0;
    for (int i = 0; i < n && nl < LS_RX_SLOTS + 1; i++) {
        const ls_rx_plugin_t *p = h->slot[i].p;
        left[nl++] = (ls_radio_chip_t){ h->slot[i].shedding ? "SHED" : p->name, true,
                                       h->slot[i].shedding ? TUI_RED : ls_rx_plugin_hue(p) };
    }
    if (!s_sq_gone && s_shown && s_shown->chips) nl += s_shown->chips(left + nl, (int)(sizeof(left) / sizeof(left[0])) - nl);
    const ls_radio_chip_t right[1] = { { "REC", !s_sq_gone && FM.squelch_open && lakeshark_fm_squelch_get() > 0, TUI_RED } };
    if (square) ls_sq_rail(sf, r, x0 - 1, r.y, iw + 2, left, nl, right, 1);
    else ls_radio_glass_rail(sf, r, x0, r.y + 1, iw, left, nl, right, 1);

    int y = square ? ls_radio_glass_figures(&s_glass, sf, r, r.y + 1, FM.freq_hz, NULL, s_frame, false, false)
                   : ls_radio_glass_frequency(&s_glass, sf, r, r.y + 2, FM.freq_hz, NULL, s_frame, wide);
    ls_radio_glass_wipe(&s_glass, sf, r, r.y + 2, y, (int)FM.mode);

    /* The meter reads quieting where the voice runs, else the carrier. */
    const bool voice = FM.mode == FM_MODE_LISTEN || (FM.mode == FM_MODE_POCSAG && FM.pager_voice);
    float sig = voice ? 1.0f - FM.noise : FM.iq_level * 2.0f;
    if (sig < 0.0f) sig = 0.0f;
    if (sig > 1.0f) sig = 1.0f;
    if (s_sq_gone) sig = 0.0f;
    ls_radio_glass_sample(&s_glass, sig);
    const int rows = last - y >= 2 ? 2 : 1;
    if (y + rows - 1 <= last)
        ls_radio_glass_meter(&s_glass, sf, r, x0, last - rows + 1, wide ? iw * 2 / 3 : iw, rows, sig,
                             !s_sq_gone, voice && FM.squelch_open, rows > 1,
                             voice ? fm_nfm_squelch_gate(lakeshark_fm_squelch_get()) : 0.0f, voice ? "SQL" : NULL);
    if (wide) {
        char buf[48];
        snprintf(buf, sizeof(buf), "%lu B/s", (unsigned long)FM.iq_bytes_sec);
        tui_put_str(sf, r, x0 + iw * 2 / 3 + 2, r.y + 2, ls_tr("IQ"), TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, r, x0 + iw * 2 / 3 + 5, r.y + 2, buf, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
        if (h && h->dropped) {
            snprintf(buf, sizeof(buf), "behind %lu", (unsigned long)h->dropped);
            tui_put_str(sf, r, x0 + iw * 2 / 3 + 2, r.y + 3, buf, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        }
    }
}

/* ---- the screen ----------------------------------------------------------------- */

static const ls_btn_t DECK[] = {
    { "RADIO",   NULL, 'r', false, false, false },
    { "MODE",    NULL, 'm', false, false },
    { "OPTIONS", NULL, 'o', false, false },
    { "CALLS",   NULL, 'c', false, false },
    { "SWEEP",   NULL, 'w', false, false },
};
#define N_DECK ((int)(sizeof(DECK) / sizeof(DECK[0])))
#define SLOT_DECK LS_BTN_SLOT_SCREEN
#define SLOT_TABS LS_BTN_SLOT_QUICK
static bool key(ls_tk_t k, char ch);
static bool deck_action(int i);
#if LS_TUI_HAS_COMPACT
/* A desk window: a menu bar (the presets and the decoders are its rows) and
   the deck as one toolbar of real keys. */
enum { DC_DECK = 0, DC_PRESET = 10, DC_FOCUS = 30 };
static const char *const DESK_MENUS[] = { "Radio", "View" };
static bool s_desk;
static void desk_cmd(int n)
{
    if (n >= DC_PRESET && n < DC_PRESET + N_PRESETS) preset_picked(n - DC_PRESET);
    else if (n >= DC_FOCUS && n < DC_FOCUS + LS_RX_SLOTS) s_focus = n - DC_FOCUS;
    else deck_action(n - DC_DECK);
}
static void desk_fill(int which, ls_dui_menu_t *m)
{
    if (which == 0) {
        ls_dui_menu_item(m, "Radio...", "R", LS_DF_CMD + DC_DECK + 0, 0);
        ls_dui_menu_rule(m);
        const int now = preset_now();
        for (int i = 0; i < N_PRESETS; i++)
            ls_dui_menu_item(m, PRESETS[i].name, NULL, LS_DF_CMD + DC_PRESET + i, i == now ? LS_DUI_CHECK : 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Recorded calls", "C", LS_DF_CMD + DC_DECK + 3, 0);
        ls_dui_menu_item(m, "Sweep for a signal", "W", LS_DF_CMD + DC_DECK + 4, 0);
        ls_dui_menu_item(m, "Options...", "O", LS_DF_CMD + DC_DECK + 2, 0);
    } else {
        const ls_rx_head_t *h = lakeshark_fm_rx_head();
        const int n = h ? h->n : 0;
        static const char *const KEYS[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9" };
        for (int i = 0; i < n && i < 9; i++) {
            const ls_rx_panel_t *pn = ls_rx_panel_for(h->slot[i].p);
            ls_dui_menu_item(m, pn->tab ? pn->tab : h->slot[i].p->name, KEYS[i], LS_DF_CMD + DC_FOCUS + i, i == s_focus ? LS_DUI_CHECK : 0);
        }
        if (!n) ls_dui_menu_item(m, "No decoder running", NULL, -1, LS_DUI_HEAD);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Next decoder", "Tab", LS_DF_KEY(LS_TK_TAB), n > 1 ? 0 : LS_DUI_OFF);
    }
}
static const ls_df_app_t DESK = { DESK_MENUS, 2, desk_fill, key, desk_cmd, TUI_GREEN };
#endif
/* The square face's bottom keys, the fix for a missing receiver, the band. */
static ls_sq_key_t s_sq_key[4];
static int s_sq_n;
static tui_rect s_sq_bar, s_sq_pick, s_scope;
static void draw_inner(tui_surface *sf, tui_rect area);
static void draw_content(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    tui_rect body=ls_rf_aux_begin(area,LS_RSEL_FM,&gain_owner);
    draw_content(sf,body);
    ls_rf_aux_draw(sf,area);
}

static void draw_content(tui_surface *sf, tui_rect area)
{
#if LS_TUI_HAS_COMPACT
    s_desk = ls_dui_desk() && area.w >= 60 && area.h >= 18 && !ls_calls_active();
    if (s_desk) {
        const tui_rect body = ls_df_begin(sf, area, &DESK, true);
        char t[40], r[40];
        snprintf(t, sizeof(t), "MODE %s", PRESETS[preset_now()].name);
        const ls_btn_t radio = ls_rsel_button(PRESETS[preset_now()].job);
        snprintf(r, sizeof(r), "RADIO %s", radio.value ? radio.value : "");
        ls_df_tool(sf, r, LS_DF_CMD + DC_DECK + 0, false, false, TUI_CYAN);
        ls_df_tool(sf, t, LS_DF_CMD + DC_DECK + 1, false, false, TUI_GREEN);
        ls_df_gap();
        ls_df_tool(sf, "CALLS", LS_DF_CMD + DC_DECK + 3, false, false, TUI_YELLOW);
        ls_df_tool(sf, "SWEEP", LS_DF_CMD + DC_DECK + 4, false, false, TUI_MAGENTA);
        ls_df_gap();
        ls_df_tool(sf, "OPTIONS", LS_DF_CMD + DC_DECK + 2, false, false, TUI_CYAN);
        draw_inner(sf, tui_rect_make(body.x + 1, body.y, body.w - 2, body.h));
        ls_df_end(sf);
        return;
    }
#endif
    draw_inner(sf, area);
}
static void draw_inner(tui_surface *sf, tui_rect area)
{
    if (ls_calls_active()) { ls_wf_source_release(); ls_calls_draw(sf, area); return; }
    s_frame++;
    const bool square = ls_tui_is_square(), wide = ls_tui_is_wide() && !square;
    const ls_rx_head_t *h = lakeshark_fm_rx_head();
    const int n = h ? h->n : 0;
    /* First look at a preset: the decoder's panel, not the voice's - the
       pages are what is new; the speaker is heard anyway. */
    if (s_focus < 0 || s_focus >= n) {
        s_focus = 0;
        for (int i = 0; i < n; i++)
            if (!(h->slot[i].p->needs.flags & LS_RX_F_AUDIO)) { s_focus = i; break; }
    }
    s_shown = n ? ls_rx_panel_for(h->slot[s_focus].p) : NULL;

    /* The deck at the bottom in portrait, where the thumb is; at the top in
       landscape, as every receiver lays it out. */
    ls_btn_t deck[N_DECK];
    memcpy(deck, DECK, sizeof(deck));
    deck[1].value = PRESETS[preset_now()].name;
    deck[2].value = ls_opt_button(&CTX_HEAD).value;
    /* A desk window: the deck is one toolbar row, the frequency big on the
       glass (a VFD), the spectrum on black glass, the decoders a tab strip. */
    const bool desk = ls_tui_compact();
#if LS_TUI_HAS_COMPACT
    const int deck_h = s_desk ? 0 : desk ? 1 : wide ? 4 : 5;
#else
    const int deck_h = desk ? 1 : wide ? 4 : 5;
#endif
    if (square) {
        /* The bottom keys: what is received, then its decoders. The deck is
           on the bottom sheet. */
        static const uint8_t hue[] = { TUI_GREEN, TUI_CYAN, TUI_MAGENTA, TUI_BLUE };
        s_sq_n = 0;
        s_sq_key[s_sq_n++] = (ls_sq_key_t){ "MODE", TUI_YELLOW, false, 1, PRESETS[preset_now()].name };
        if (n > 1) for (int i = 0; i < n && s_sq_n < 4; i++) {
            const ls_rx_panel_t *pn = ls_rx_panel_for(h->slot[i].p);
            s_sq_key[s_sq_n++] = (ls_sq_key_t){ pn->tab ? pn->tab : h->slot[i].p->name, hue[i & 3], i == s_focus, (int8_t)(10 + i), h->slot[i].p->name };
        } else {
            s_sq_key[s_sq_n++] = (ls_sq_key_t){ "CALLS", TUI_GREEN, false, 3, "recorded" };
            s_sq_key[s_sq_n++] = (ls_sq_key_t){ "SWEEP", TUI_CYAN, false, 4, "the band" };
        }
        s_sq_bar = tui_rect_make(area.x, area.y + area.h - LS_SQ_KEY_H, area.w, LS_SQ_KEY_H);
        ls_sq_keys_draw(sf, s_sq_bar, s_sq_key, s_sq_n);
        area.h -= LS_SQ_KEY_H;
        const ls_rsel_sdr_state_t sdr = ls_rsel_sdr_missing(PRESETS[preset_now()].job);
        const bool gone = s_sq_gone = sdr == LS_RSEL_SDR_NONE || sdr == LS_RSEL_SDR_GONE;
        s_sq_pick.h = 0;
        /* A decoder with something to read gets the glass; the voice has the
           big figures and the spectrum. */
        const bool reads = n && !(h->slot[s_focus].p->needs.flags & LS_RX_F_AUDIO);
        const int gh = reads ? 7 : 9;
        draw_glass(sf, tui_rect_make(area.x, area.y, area.w, gh), h);
        ls_wf_source_select(LS_WF_SRC_FM);
        ls_wf_source_pump();
        const char *why = reads ? NULL : gone ? sdr == LS_RSEL_SDR_GONE ? "RTL-SDR DROPPED OFF" : "NO RTL-SDR" : ls_wf_idle_reason();
        /* The band gets every row the panel under it does not need. */
        const int wh = reads ? 0 : why && !gone ? 1 : area.h - gh - 7;
        if (gone) {
            const int top = area.y + gh, h1 = area.h - gh;
            const bool had = ls_sq_band_last(sf, tui_rect_make(area.x, top + 1, area.w, h1 - 7));
            tui_put_str(sf, area, area.x + 2, top, why ? why : "NO RTL-SDR", TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
            s_sq_pick = had ? tui_rect_make(area.x + 1, top + h1 - 5, area.w - 2, 5) : tui_rect_make(area.x + 1, top + 2, area.w - 2, h1 - 3);
            ls_sq_key(sf, s_sq_pick, "PICK RADIO", "RTL-SDR, HackRF or a LoRa radio", TUI_GREEN, true);
            ls_btn_bar_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), deck, N_DECK, -1, SLOT_DECK);
            return;
        }
        s_scope = tui_rect_make(0, -1, 0, 0);
        if (reads) { }
        else if (why) tui_put_str(sf, area, area.x + 2, area.y + gh, why, LS_ATTR_DIM);
        else {
            ls_wf_draw_mini(sf, tui_rect_make(area.x, area.y + gh, area.w, wh));
            ls_sq_band_keep();
            s_scope = tui_rect_make(area.x + 1, area.y + gh, area.w - 2, wh);
        }
        s_panel = tui_rect_make(area.x, area.y + gh + wh, area.w, area.h - gh - wh);
        if (s_shown) {
            s_shown->draw(sf, s_panel, s_frame);
            snprintf(s_hint, sizeof(s_hint), "%s", s_shown->hint);
        } else {
            ls_panel_box(sf, s_panel, "RX HEAD", TUI_CYAN);
            tui_put_str(sf, s_panel, s_panel.x + 2, s_panel.y + 2, ls_tr(ls_tui_is_square() ? "no decoder running" : "no decoder running: MODE picks one"), LS_ATTR_DIM);
        }
        ls_btn_bar_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), deck, N_DECK, -1, SLOT_DECK);
        return;
    }
    s_deck = wide ? tui_rect_make(area.x, area.y, area.w, deck_h)
                  : tui_rect_make(area.x, area.y + area.h - deck_h, area.w, deck_h);
    tui_rect body = wide ? tui_rect_make(area.x, area.y + deck_h, area.w, area.h - deck_h)
                         : tui_rect_make(area.x, area.y, area.w, area.h - deck_h);

    const int glass_h = desk && body.h >= 26 ? 11 : wide ? 6 : 11;
    if (body.h < glass_h + 8) { draw_glass(sf, body, h); goto deck; }
    draw_glass(sf, tui_rect_make(body.x, body.y, body.w, glass_h), h);   /* its own glass already, the frequency a desk VFD */
    body.y += glass_h; body.h -= glass_h;

    /* The one spectrum. */
    const int wf_h = wide ? 5 : 8;
    ls_wf_source_select(LS_WF_SRC_FM);
    ls_wf_source_pump();
    const char *idle = ls_wf_idle_reason();
    if (idle) {
        /* No spectrum yet: one line saying why, not an empty plot. */
        tui_put_str(sf, body, body.x + 2, body.y, idle, LS_ATTR_DIM);
        body.y += 1; body.h -= 1;
    } else {
        if (desk) {
            const tui_rect in = ls_dui_glass(sf, tui_rect_make(body.x, body.y, body.w, wf_h + 2));
            RADIO_ART(in, ls_wf_draw_mini(sf, in));
            body.y += wf_h + 2; body.h -= wf_h + 2;
        } else {
        ls_wf_draw_mini(sf, tui_rect_make(body.x, body.y, body.w, wf_h));
        body.y += wf_h; body.h -= wf_h;
        }
    }

    /* A tab for each plugin, in its hue's words. */
    ls_btn_t tabs[LS_RX_SLOTS];
    for (int i = 0; i < n; i++) {
        const ls_rx_panel_t *pn = ls_rx_panel_for(h->slot[i].p);
        tabs[i] = (ls_btn_t){ pn->tab ? pn->tab : h->slot[i].p->name, NULL, (char)('1' + i), i == s_focus };
    }
    const int tab_h = desk ? 1 : 4;
    s_tabs = tui_rect_make(body.x, body.y, body.w, tab_h);
    if (n > 1) {
        if (desk) ls_btn_tabs_flat_slot(sf, s_tabs, tabs, n, -1, SLOT_TABS);
        else ls_btn_bar_radio(sf, s_tabs, tabs, n, -1, SLOT_TABS,
                              LS_BTN_RADIO_BAR, 0, NULL);
        body.y += tab_h; body.h -= tab_h;
    } else s_tabs = tui_rect_make(0, -1, 0, 0);

    s_panel = body;
    if (s_shown) {
        s_shown = ls_rx_panel_for(h->slot[s_focus].p);
        RADIO_ART(body, s_shown->draw(sf, body, s_frame));
        snprintf(s_hint, sizeof(s_hint), "%s  m mode  o options%s", s_shown->hint,
                 n > 1 ? "  1-9 decoder" : "");
    } else {
        ls_panel_box(sf, body, "RX HEAD", TUI_CYAN);
        tui_put_str(sf, body, body.x + 2, body.y + 2, ls_tr(ls_tui_is_square() ? "no decoder running" : "no decoder running: MODE picks one"), LS_ATTR_DIM);
    }
deck:
    if (deck_h > 0) ls_btn_bar_radio(sf, s_deck, deck, N_DECK, -1, SLOT_DECK,
                                     LS_BTN_RADIO_BAR, 0, NULL);
}

static bool deck_action(int i)
{
    switch (i) {
    case 0: open_radio(); return true;
    case 1: open_presets(); return true;
    case 2: ls_opt_open(&CTX_HEAD); return true;
    case 3: ls_calls_open("FM"); ls_wf_source_release(); return true;
    case 4: ls_wf_fm_sweep(true); return true;
    default: return false;
    }
}

static bool key(ls_tk_t k, char ch)
{
    if (ls_rf_aux_key(&gain_owner,k,ch)) return true;
    if (ls_calls_active()) return ls_calls_key(k, ch);
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_key(k, ch)) return true;
#endif
    if (k == LS_TK_CHAR && ls_opt_key(&CTX_HEAD, ch)) return true;
    const ls_rx_head_t *h = lakeshark_fm_rx_head();
    const int n = h ? h->n : 0;
    if (k == LS_TK_CHAR && ch >= '1' && ch < '1' + n) { s_focus = ch - '1'; return true; }
    if (k == LS_TK_TAB && n) { s_focus = (s_focus + 1) % n; return true; }
    if (k == LS_TK_CHAR) {
        const int d = ls_btn_key(ch, DECK, N_DECK);
        if (d >= 0) return deck_action(d);
    }
    return s_shown && s_shown->key && s_shown->key(k, ch);
}

static bool sq_tune(int64_t hz)
{
    if (hz < 500000 || hz > 1766000000) return false;
    ls_args_t a = {.n = 1};
    ls_val_t out;
    a.v[0].kind = LS_VAL_INT; a.v[0].i = (int32_t)hz;
    return ls_action_call("fm.freq_hz", &a, &out, ls_quick_grant_builtin()) == LS_ACT_OK;
}

/* Sideways on the band takes it along; anywhere else it is the next decoder,
   or with one of them the next channel. */
static bool swipe(int dx, int dy, int col, int row)
{
    if (ls_calls_active()) return ls_calls_swipe(dx);
    if (!ls_tui_is_square() || !dx) return false;
    (void)dy;
    uint32_t left, span;
    if (s_scope.h > 0 && tui_rect_contains(s_scope, col, row) && ls_wf_shown(s_scope, &left, &span))
        return sq_tune((int64_t)FM.freq_hz + ls_wf_drag_hz(span, s_scope.w, dx, 12500));
    const ls_rx_head_t *h = lakeshark_fm_rx_head();
    if (h && h->n > 1) { s_focus = (s_focus + (dx < 0 ? 1 : h->n - 1)) % h->n; return true; }
    return sq_tune((int64_t)FM.freq_hz + (dx < 0 ? 12500 : -12500));
}

static bool touch(int col, int row)
{
    if (ls_rf_aux_touch(&gain_owner,col,row)) return true;
    if (ls_calls_active()) return ls_calls_touch(col, row);
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_touch(col, row)) return true;
#endif
    const int d = ls_btn_hit_slot(col, row, SLOT_DECK);
    if (d >= 0) return deck_action(d);
    if (ls_tui_is_square()) {
        const int id = tui_rect_contains(s_sq_bar, col, row) ? ls_sq_keys_hit(s_sq_bar, s_sq_key, s_sq_n, col, row) : -1;
        if (id >= 10) { s_focus = id - 10; return true; }
        if (id >= 0) return deck_action(id);
        if (s_sq_pick.h > 0) { if (tui_rect_contains(s_sq_pick, col, row)) open_radio(); return true; }
        uint32_t left, span;
        if (s_scope.h > 0 && tui_rect_contains(s_scope, col, row) && ls_wf_shown(s_scope, &left, &span))
            return sq_tune(ls_wf_tap_hz(left, span, s_scope.w, col - s_scope.x, FM.freq_hz, 12500));
        return s_shown && s_shown->touch && s_shown->touch(col, row);
    }
    const int t = ls_btn_hit_slot(col, row, SLOT_TABS);
    if (t >= 0) { s_focus = t; return true; }
    return s_shown && s_shown->touch && s_shown->touch(col, row);
}

static void enter(void) { s_focus = -1; }
static void leave(void) { ls_wf_source_release(); }

const ls_tui_screen_t ls_scr_radio = {
    .radio = "FM",
    .name = "RADIO",
    .hint = s_hint,
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch, .swipe = swipe,
};

const ls_app_doc_t ls_doc_radio = {
    .purpose = "One receiver with its decoders as plugins: pick what to receive under "
               "MODE and the decoders it names run side by side on the same channel.",
    .records = LS_APP_RECORDS_AUTOMATIC,
    .record_note = "as FM: CALLS saves squelched voice when recording is on",
    .gps = LS_APP_GPS_STAMPS,
    .gps_note = "as FM",
};

#endif
