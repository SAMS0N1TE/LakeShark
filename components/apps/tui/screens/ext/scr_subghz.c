#include "../../ls_rf_panel.h"
static const char gain_owner;
#include "subghz_card.h"
#include "square_key.h"
#include "../../subghz_presses.h"
#include "../../subghz_lib.h"
#include "../../subghz_import.h"
#include "rec_lr_iq.h"
#include "rec_sidecar.h"
#include "subghz_remote.h"
#include "ls_board.h"
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_scan_look.h"
#include "../../ls_tui_ui.h"
#include "../../ls_key_face.h"
#define C6_MODULE
#include "../../../../../app-sdk/lib/lap_c6_panel.h"
#include "../../ls_deskframe.h"
#include "../../ls_numpad.h"
#include "../../ls_picker.h"
#include "../../ls_app.h"
#include "../../ls_freqs.h"
#include "../../ls_radio_select.h"
#include "../../ls_radio_borrow.h"
#include "radio/radio_endpoint.h"
#include "../../ls_action_signal.h"
#include "../../ls_options.h"
#include "../../ls_motion.h"
#include "../../ls_field.h"
#include "rec_state.h"
#include "rec_scope.h"
#include "rec_watch.h"
#include "ls_mesh.h"
#include "ls_mixrf.h"
#include "../../ls_waterfall.h"
#include "esp_heap_caps.h"
#include "../../ls_wf_source.h"
#include "../../ls_tui_touch.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_icons.h"
#include "../../ls_braille.h"
#include "../../ls_rec_replay.h"
#include "../../ls_catch_ui.h"
#include "../../ls_radio_panel.h"
#include "settings.h"
#include "ls_lora.h"
#include "lr_wf_session.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "core/ls_tz.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "ff.h"
#include "esp_vfs_fat.h"
#include "ls_sdcard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "ls_flash_task.h"
#endif
#include "../../ls_keyboard.h"
#include "ls_textpack.h"

/* The T-Display app slot is tight. This translation unit draws and routes
   input for the UI. The radio timing and playback workers build separately. */
#if defined(ESP_PLATFORM) && LS_UI_SIZE_OPTIMIZED && __GNUC__ >= 12
#pragma GCC optimize ("Oz", "no-inline-functions-called-once")
#endif

static int button_focus=-1, button_slot;
/* Defined below, beside the other source helpers, but the banner draws
   above them. */
static bool source_takes_the_mesh(void);
static bool hit_flash_on(void);
static void raw_monitor_stop(void);
static uint8_t signal_ink(uint8_t hue);
static uint64_t pulse_us(int32_t edge);
static int signal_badge(tui_surface *sf,tui_rect r,int x,int y,const char *label,uint8_t hue);
static void frequency_hero(tui_surface *sf,tui_rect r,uint32_t hz);
static EXT_RAM_BSS_ATTR rec_watch_status_t s;
static int selected;
static char feedback[80], peers[LS_MESH_MAX_PEERS][17];
/* The words a page keeps on its last row: on the desk they are the window's
   status bar instead (its keys are under Help > Keys). */
/* A desk window's second word for the status bar: what the handheld puts on
   a frame's bottom edge (the TX level, what a hit will do). Set during a
   frame, cleared at its start. */
static char s_status_note[48];
/* A message on a panel's lower edge, two rows when it needs them. */
static void edge_say(tui_surface *sf, tui_rect r, const char *text, uint8_t attr)
{
    const int w = r.w - 6;
    if (w < 8 || w > 60) return;
    const int first = ls_fit_words(text, w);
    const char *rest = text + first;
    while (*rest == ' ') rest++;
    int y = r.y + r.h - (*rest ? 2 : 1);
    for (int n = first; ; n = ls_fit_words(text, w), y++) {
        char line[64];
        snprintf(line, sizeof(line), " %.*s ", n, text);
        tui_put_str(sf, r, r.x + (r.w - (int)strlen(line)) / 2, y, line,
                    TUI_ATTR_FG(attr) == LS_DIM_FG ? TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : attr);
        if (text == rest || !*rest) break;
        text = rest;
    }
}
static void hint_line(tui_surface *sf, tui_rect a, const char *text, uint8_t attr)
{
    if (ls_tui_compact()) {
        if (s_status_note[0]) {
            char both[160];
            snprintf(both, sizeof(both), "%s%s%s", text && *text ? text : "", text && *text ? "   |   " : "", s_status_note);
            ls_tui_status_set(both, NULL);
        } else ls_tui_status_set(text ? text : "", NULL);
        return;
    }
    if (ls_tui_is_square()) {
        /* Only what just happened, on the panel's lower edge: no row is kept for it. */
        if (text && *text && (text == feedback || text == s.export_status)) edge_say(sf, a, text, attr);
        return;
    }
    ls_safe_line(sf, a, a.y + a.h - 1, text, attr);
}
/* A page's panel: all of the pane on a square face, less the hint row elsewhere. */
static tui_rect body_of(tui_rect a)
{
    if (!ls_tui_is_square()) a.h--;
    return a;
}
static tui_rect list;
static int read_row_h,saved_row_h,raw_row_h;
static bool touch_nav;
static tui_rect pulse_hit;
static struct {
    int page, first, columns, count, cursor;
} pulse_window;
/* The two halves of the threshold control on the right edge of the
   spectrum. Set while drawing, tested on touch - the spectrum is not a
   button bar, so it carries its own hit rects. */
/* The threshold track: the full height of the plot, down its right side.
   Tapping it sets the threshold to whatever dB that height represents, so
   it reads against the same scale as the bars beside it. */
static tui_rect gate_hit;
static float gate_hit_span, gate_hit_noise;
static int pulse_selected;
static uint64_t pulse_total;
/* Two flags, because DETAILS was one and meant two unrelated things: while a
   sweep ran it chose detections over the spectrum, and the rest of the time
   it laid a legend over the capture list. Sharing a bool meant turning the
   legend off changed what the next sweep would draw, which nothing on the
   screen explained. */
static bool sweep_hits;   /* detections instead of the spectrum or the list */
/* The counter in the banner, which opens and closes the detections view. */
static tui_rect det_hit;
/* The frequency behind each drawn detection row, so a tap acts on what was
   on the screen even if the list is re-sorted before the finger lifts. */
#define DET_ROWS_MAX 32
/* The FOUND line under the full chart: where each entry sits, for a tap. */
#define STRIP_MAX 8
static int strip_n;
static tui_rect strip_list;
static EXT_RAM_BSS_ATTR int16_t strip_x0[STRIP_MAX],strip_x1[STRIP_MAX];
static EXT_RAM_BSS_ATTR uint32_t strip_hz[STRIP_MAX];
static EXT_RAM_BSS_ATTR int8_t strip_idx[STRIP_MAX];
static tui_rect det_rows;
static uint32_t det_row_hz[DET_ROWS_MAX];
static int det_row_n,det_sel,det_first,det_total,det_row_h;
static tui_rect det_pager;
/* A finger dragged on a list moves its window by itself and leaves the
   selection where it was; a key or a tap that moves the selection puts the
   window back on it. One pair per list: detections, captures, SAVED. */
static ls_slide_pick_t det_drag;
static ls_drag_scroll_t read_drag,saved_drag;
static bool det_free,read_free,saved_free;
static int read_first;
/* The paged lists can stand on a last page that runs past the end; a drag
   that starts there may go back from it but never jumps from it. */
static int drag_span(const ls_drag_scroll_t *d,int first,int total,int visible)
{
    const int from=d->held?d->start_first:first;
    return from+visible>total?from+visible:total;
}
static bool notes;        /* capture list: the legend overlay              */
static ls_fresh_t arrivals;
static int setup_item;
/* Sized off the enum, not off how many sources there happened to be when
   this was written. */
static uint32_t source_frequency[REC_SOURCE_COUNT]={433920000,433920000,433920000};
/* The capture source as the RADIO picker counts it, and its name there. */
static ls_rsel_radio_t tune_radio=LS_RSEL_NONE;
static rec_source_t tune_old_source;
static uint32_t tune_old_hz;
static ls_rsel_radio_t source_radio(void)
{ return tune_radio!=LS_RSEL_NONE ? tune_radio : rec_source_radio(rec_watch_source()); }
static bool lr_ook(void)
{
    return rec_watch_source()==REC_SOURCE_SX1262 && lr_wf_available() &&
           !rec_watch_lr_fsk();
}
static const char *source_name(void) { return ls_rsel_name(source_radio()); }
/* How READ and RECORD listen on the radio in use, as a choice a person can
   make: the SDR slices OOK or 2-FSK (REC's own FM discriminator), the
   LoRa chip reads OOK or 2-FSK from its I/Q stream, raw or as sync-matched
   packets (an SX1262 without I/Q only the packets), and the CC1101 OOK. */
enum { MOD_OOK, MOD_FSK_RAW, MOD_FSK_PACKET };
static int mod_now(void)
{
    switch(rec_watch_source()) {
    case REC_SOURCE_RTL:    return rec_get_mod()==REC_MOD_FSK?MOD_FSK_RAW:MOD_OOK;
    case REC_SOURCE_CC1101: return MOD_OOK;
    default:
        if(!lr_wf_available())return MOD_FSK_PACKET;
        return !rec_watch_lr_fsk()?MOD_OOK:rec_watch_lr_raw()?MOD_FSK_RAW:MOD_FSK_PACKET;
    }
}
static const char *mod_name(void)
{
    static const char *const N[]={"OOK","2-FSK","2-FSK PKT"};
    return N[mod_now()];
}

/* When WATCH last started, so the banner can show a session running rather
   than a flag that is merely set. Reset on every transition, which is also
   what makes a restart visible. */
static int64_t listening_since;

static int ord[REC_WATCH_SLOTS], ord_n, pick_pos;
static uint32_t pick_id;
static bool pick_follow = true;
static void order_build(void)
{
    ord_n = 0;
    for (int i = 0; i < s.count && i < REC_WATCH_SLOTS; i++) {
        int j = ord_n++;
        while (j > 0 && s.event[ord[j - 1]].order < s.event[i].order) { ord[j] = ord[j - 1]; j--; }
        ord[j] = i;
    }
    int pos = pick_follow ? 0 : -1;
    for (int k = 0; pos < 0 && k < ord_n; k++)
        if (s.event[ord[k]].id == pick_id) pos = k;
    if (pos < 0) pos = pick_pos;
    if (pos >= ord_n) pos = ord_n ? ord_n - 1 : 0;
    if (pos < 0) pos = 0;
    pick_pos = pos;
    selected = ord_n ? ord[pos] : 0;
    if (ord_n) pick_id = s.event[selected].id;
}
static void pick_at(int pos)
{
    if (!ord_n) return;
    read_free = false;
    if (pos < 0) pos = 0;
    if (pos >= ord_n) pos = ord_n - 1;
    pick_pos = pos;
    pick_follow = pos == 0;
    selected = ord[pos];
    pick_id = s.event[selected].id;
}
static void pick_move(int d) { pick_at(pick_pos + d); }
static bool tx_busy(void);

/* THE JOBS READ RUNS WHERE YOU ARE, rather than on pages of their own.
 *
 * LEARN and RECORD used to be tabs, which meant leaving the list of what was
 * heard to measure it or to keep a raw copy of it - and coming back to find
 * WATCH off, because both need the radio. They run from READ now: the banner
 * says which one has the radio and how far it has got, the list stays where
 * it was, and WATCH comes back when LEARN is done with the receiver.
 *
 * Declared up here because the banner, drawn first, is what reports them. */
/* How long LEARN listens. Thirty seconds suits a remote in the hand; the
   expert page offers a shorter and a longer window. */
static const int LEARN_WINDOW[]={30,15,60};
static int learn_window;
#define LEARN_SECONDS (LEARN_WINDOW[learn_window])
/* The sessions this screen started, which are the ones it stops when their
   page is left. A WATCH started from the console is the console's. */
static bool watch_mine, scan_mine;
static bool watch_pending, catch_pending, catch_borrowed, catch_return_watch;
static int64_t watch_until;
static bool learn_mine;        /* the running learn was started here        */
static bool learn_resume;      /* WATCH was on when LEARN took the radio    */
static int64_t learn_since;
static bool rec_mine;          /* RECORD is armed from here                 */
static bool rec_iq;            /* ...on the LR2021's I/Q, not REC's slicer  */
static subghz_card_t card;
static uint64_t last_raw_ms;
static char last_raw[160], capture_name[41];
static uint32_t named_capture;
static uint32_t rec_caps0;     /* REC's capture count when it was armed     */
/* LISTEN HERE asked while a sweep held the radio: the frequency it is
   handing READ, until the sweep lets go. */
static uint32_t listen_pending;
static uint32_t retune_pending;
/* The frequency changed under READ - a hand-off from BAND - so the figures
   spin to it and stay lit for a moment, the way FM's dial does on a retune. */
static ls_fresh_t handoff;
EXT_RAM_BSS_ATTR static ls_radio_glass_t glass;

/* Whether BAND is the page in front, which changes what the detections chip
   does when it is tapped. Defined with the pages. */
static bool on_band(void);
/* A one-row level meter: the live reading as a bar, REC's trigger as a mark
   on it. RECORD's banner carries it so the trigger can be judged without
   opening the full recorder view. */
static void level_meter(tui_surface *sf, tui_rect r, int x, int y, int w,
                        const rec_hub_status_t *rx)
{
    if (w < 6) return;
    int top = rx->mag_thresh * 2;
    if (rx->mag_now > top) top = rx->mag_now;
    if (top < 64) top = 64;
    const int fill = rx->mag_now > 0 ? (int)((int64_t)rx->mag_now * w / top) : 0;
    const int mark = rx->mag_thresh > 0 ? (int)((int64_t)rx->mag_thresh * w / top) : -1;
    const bool hot = rx->mag_thresh > 0 && rx->mag_now >= rx->mag_thresh;
    for (int i = 0; i < w; i++) {
        const bool lit = i < fill;
        char g = !lit ? LS_TUI_TRACE(1) : ls_tui_is_square() ? '=' : LS_TUI_BLOCK_FULL;
        uint8_t at = lit ? ls_ink_hue(TUI_ATTR((hot ? TUI_RED : TUI_GREEN) | TUI_BRIGHT, TUI_BLACK))
                         : LS_ATTR_DIM;
        if (i == mark) { g = '|'; at = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)); }
        tui_put_char(sf, r, x + i, y, g, at);
    }
}
/* Where the banner's state chip was drawn while RECORD runs: a tap on it
   opens the full recorder view. */
static tui_rect rec_chip_hit;

/* WHAT THIS SCREEN IS DOING, before anything it can be asked to do.
 *
 * The old layout put eleven buttons at the top and the word LISTENING three
 * rows below them in dim grey, which is how you end up with a screen nobody
 * can tell is on. State goes first, in the state's own colour, with something
 * moving in it: a band that is green and counting is unambiguous from across
 * a bench in daylight, and no arrangement of buttons is.
 *
 * One line of state and one of evidence. The evidence line is what separates
 * "armed and hearing nothing" from "armed and deaf", which is the question
 * this screen exists to answer and the one the old one could not. */
/* A page's list: in a desk window a sunken well on the contrast ground with
   its title on the edge; on the handheld the house panel. */
static void page_box(tui_surface *sf, tui_rect r, const char *title, uint8_t hue)
{
    if (ls_dui_desk()) ls_dui_well(sf, r, title);
    else ls_panel_box(sf, r, title, hue);
}
static void state_banner(tui_surface *sf, tui_rect r,
                         const rec_watch_status_t *s,
                         const rec_hub_status_t *rx, int64_t now,
                         uint8_t fresh)
{
    const bool sending = tx_busy();
    const bool learning = rec_watch_learn_busy();
    const bool recording = rec_mine;
    const bool tuning = listen_pending || retune_pending;
    /* A sweep has the radio while READ is off: it said STOPPED under a
       SCAN button reading STOP. */
    const bool sweeping = rec_watch_scan_busy();
    /* A job that has the radio is as alive as a receiver that is streaming:
       the pip moves for both. */
    const bool live = sending || learning || recording || sweeping ||
                      (s->enabled && rx->receiver_streaming);
    const bool trouble = !sending && !learning && !recording && !tuning && !sweeping &&
                         s->enabled && !rx->receiver_streaming;

    const char *word = sending ? "SENDING"
                     : learning ? "LEARNING"
                     : recording ? "RECORDING"
                     : tuning ? "TUNING"
                     : sweeping ? "SWEEPING"
                     : !s->ready ? "LOADING"
                     : !s->enabled ? "STOPPED"
                     : rec_watch_lent() ? "PAUSED"
                     : live ? "LISTENING"
                     : "NO RECEIVER";
    /* Each job its own colour, so which one has the radio is seen before it
       is read: magenta for measuring, red for the tape running. */
    const uint8_t hue = sending || tuning || (!sweeping && s->enabled && rec_watch_lent()) ? TUI_YELLOW
                      : learning || sweeping ? TUI_MAGENTA
                      : recording ? TUI_RED
                      : !s->enabled ? TUI_CYAN
                      : trouble ? TUI_RED
                      : TUI_GREEN;

    /* NOT a dithered fill. Dither is how this interface draws a button, so
       a status strip painted that way reads as another row of controls -
       which is exactly how it was first reported: "the app now has two
       source buttons". State must not look like something you can press.

       So: one inverse chip around the state word, which is a badge and not a
       key, and plain text for everything beside it. The chip still carries
       the colour, so it is readable across a bench, and nothing about it
       invites a finger. */
    tui_fill(sf, r, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));

    char line[120];
    /* The pip only moves while something is actually arriving, so a frozen
       receiver reads as frozen instead of as idle. RECORD's is the dot a
       tape deck shows, blinking while it is armed. */
    if (recording)
        snprintf(line, sizeof(line), " %c %s ",
                 ls_motion_phase(2, 900) ? ' ' : LS_TUI_SHADE_FULL, word);
    else if (learning && learn_since) {
        int64_t left = LEARN_SECONDS - (now - learn_since) / 1000000;
        if (left < 0) left = 0;
        snprintf(line, sizeof(line), " %c %s %llds ", ls_motion_pip(true), word,
                 (long long)left);
    } else
        snprintf(line, sizeof(line), " %c %s ", ls_motion_pip(live), word);
    tui_put_str(sf, r, r.x, r.y, line, ls_ink(LS_INK_CAPTION, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT)));
    const int chip_w = (int)strlen(line);
    rec_chip_hit = recording ? tui_rect_make(r.x, r.y, chip_w, 2) : tui_rect_make(0, 0, 0, 0);

    /* The figures spin to a new frequency rather than jump, and stay lit
       for a moment after a hand-off - the same dial FM turns on a retune -
       so the change is seen even by someone who was looking at the list. */
    const uint32_t shown = ls_radio_glass_tick(&glass, rx->freq_hz);
    snprintf(line, sizeof(line), "%.4f MHz", shown / 1e6);
    if (ls_dui_desk() && (int)strlen(line) + 6 < r.w)      /* a desk window: the frequency on a VFD */
        ls_dui_vfd(sf, tui_rect_make(r.x + r.w - 3 - (int)strlen(line), r.y, (int)strlen(line) + 2, 1), line,
                   LS_DUI_VFD_CYAN | LS_DUI_VFD_SMALL);
    else if ((int)strlen(line) + 4 < r.w)
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(line), r.y, line,
                    ls_fresh_attr(ls_fresh_level(&handoff, 1500),
                                  TUI_YELLOW | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT,
                                  TUI_BLACK));

    /* Second line: elapsed, what has been heard, and whether it is on the
       card. A session that has been up for four minutes with nothing heard is
       a different situation from one that just started, and the old screen
       showed them identically. */
    if (r.h < 2) return;
    const bool lent = s->enabled && rec_watch_lent();
    if (source_takes_the_mesh() && ((s->enabled && !lent) || learning) && r.w > 40 &&
        chip_w + 13 + 14 < r.w) {
        static const char *const M = "MESH PAUSED";
        tui_put_str(sf, r, r.x + chip_w + 1, r.y, M,
                    ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
    }
    det_hit = tui_rect_make(0, 0, 0, 0);
    /* WATCH has lent the LoRa chip to an app that outranks it, or to the
       mesh; it takes it back by itself, and says so meanwhile. */
    if (lent) {
        tui_put_str(sf, r, r.x + 1, r.y + 1, "Radio lent to another app - WATCH resumes after",
                    ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
        return;
    }
    /* What the job in hand is doing, in place of the session counters: the
       instruction first, because LEARN and RECORD both hear nothing until
       somebody presses the transmitter. */
    if (learning) {
        const int pct = rec_watch_scan_progress();
        const char *stage = rec_watch_scan_stage();
        const int bar = r.w >= 44 ? 10 : 0;
        snprintf(line, sizeof(line), "Press the remote");
        tui_put_str(sf, r, r.x + 1, r.y + 1, line,
                    TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK));
        int x = r.x + 1 + (int)strlen(line) + 2;
        const int room = r.x + r.w - 1 - (bar ? bar + 6 : 0) - x;
        /* The stage whole or not at all - "Trying 2400 ba" reads as a
           fault. "Trying " is the first thing to go on a narrow pane. */
        if (stage && stage[0]) {
            const char *say = stage;
            if ((int)strlen(say) > room && !strncmp(say, "Trying ", 7)) say += 7;
            if ((int)strlen(say) <= room)
                tui_put_str(sf, r, x, r.y + 1, say, LS_ATTR_DIM);
        }
        if (bar) {
            const int bx = r.x + r.w - 1 - bar - 5;
            const int full = bar * (pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100;
            for (int i = 0; i < bar; i++)
                tui_put_char(sf, r, bx + i, r.y + 1,
                             i < full ? LS_TUI_BLOCK_FULL : LS_TUI_TRACE(1),
                             ls_ink_hue(TUI_ATTR((i < full ? TUI_MAGENTA : TUI_BLUE) | TUI_BRIGHT,
                                      TUI_BLACK)));
            snprintf(line, sizeof(line), "%3d%%", pct);
            tui_put_str(sf, r, bx + bar + 1, r.y + 1, line,
                        TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        }
        return;
    }
    if (recording) {
        if (rec_iq)
            snprintf(line, sizeof(line), "Press the remote - up to 262 ms of I/Q");
        else if (rx->phase == REC_CAPTURING)
            snprintf(line, sizeof(line), "Capturing  %d edges", rx->edges);
        else
            snprintf(line, sizeof(line), "Press the remote");
        tui_put_str(sf, r, r.x + 1, r.y + 1, line,
                    ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
        /* The level against the trigger, which is the one thing worth
           watching while it waits. */
        const int mx = r.x + 1 + (int)strlen(line) + 2;
        const int mw = r.x + r.w - 1 - mx;
        if (!rec_iq && mw >= 8)
            level_meter(sf, r, mx, r.y + 1, mw > 20 ? 20 : mw, rx);
        return;
    }
    if (tuning) {
        snprintf(line, sizeof(line), "Handing %.4f MHz to READ", (retune_pending?retune_pending:listen_pending) / 1e6);
        tui_put_str(sf, r, r.x + 1, r.y + 1, line,
                    ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
        return;
    }
    const uint32_t up = (s->enabled && listening_since)
                      ? (uint32_t)((now - listening_since) / 1000000) : 0;
    const int events = rec_watch_scan_events();
    if (rec_watch_scan_busy() || events) {
        /* A chip, because it is a control: it opens BAND, where the
           detections are, or on BAND swaps the list and the chart on a pane
           too small for both. It blinks with every new burst, so a count
           going up is seen rather than read. */
        static EXT_RAM_BSS_ATTR rec_scan_bin_t tmp[REC_SCAN_BINS];
        const int freqs = rec_watch_scan_result(tmp, REC_SCAN_BINS);
        snprintf(line, sizeof(line), " %d DETECTED  %d FREQ %s",
                 events, freqs > 0 ? freqs : 0, on_band() ? "" : " ANALYZER > ");
        const bool blink = hit_flash_on();
        const uint8_t hue = events ? TUI_GREEN : TUI_CYAN;
        const uint8_t at = blink ? TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT)
                                 : TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT);
        tui_put_str(sf, r, r.x + 1, r.y + 1, line, at);
        det_hit = tui_rect_make(r.x, r.y, (int)strlen(line) + 2, 2);
    } else {
        LS_SNPRINTF(t_scr_subghz_lu_02lu_d_capture, line, sizeof(line), "%lu:%02lu   %d capture%s   heard %lu",
                 (unsigned long)(up / 60), (unsigned long)(up % 60),
                 s->count, s->count == 1 ? "" : "s",
                 (unsigned long)s->received);
        tui_put_str(sf, r, r.x + 1, r.y + 1, line,
                    ls_fresh_attr(fresh, TUI_WHITE | TUI_BRIGHT,
                                  TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    }

    const char *store = s->save_failed ? "SD FAIL"
                      : s->pending_save ? "SAVING"
                      : s->saved ? "ON CARD" : "IN RAM";
    const uint32_t lost = s->dropped;
    if (lost) snprintf(line, sizeof(line), "%s  %lu LOST", store,
                       (unsigned long)lost);
    else      snprintf(line, sizeof(line), "%s", store);
    if ((int)strlen(line) + 4 < r.w)
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(line), r.y + 1, line,
                    (lost || s->save_failed)
                        ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK))
                        : LS_ATTR_DIM);
}
/* What the SOURCE button should read. The CC1101 is in the keyboard, so it
   can simply be absent, and rec_watch_select_source does not check - it calls
   ls_mixrf_start and returns true either way. Detection is asynchronous, so
   refusing the switch would report "missing" for a chip that is merely still
   probing. Reporting live state instead never traps you on a dead source and
   says why WATCH does nothing - a lit control that quietly does nothing is
   the fault this project already has a rule about. */
static const char *source_face(const ls_mixrf_status_t *cc)
{
    if (rec_watch_source() != REC_SOURCE_CC1101) return source_name();
    if (cc->cc) return "CC1101";
    return cc->busy ? "PROBING" : "NO CHIP";
}
/* The SX1262 is the mesh's radio the rest of the time, so a watch on it
   stops the mesh for as long as it runs. Worth saying on the screen rather
   than leaving somebody to notice their node went quiet. */
static bool source_takes_the_mesh(void)
{
    return rec_watch_source() == REC_SOURCE_SX1262;
}
/* The four a remote is nearly always on, first; then the two VHF ones. */
static const double bands[]={315.000,433.920,868.350,915.000,152.600,155.000};
static bool watch_set(bool on);
static struct {
    bool active, lr_fsk, lr_raw;
    rec_source_t source;
    ls_rsel_radio_t radio;
    uint32_t hz, bw, span;
    int mod, thresh, gap, pulse, edges;
    rec_fsk_mod_t fsk;
} watch_before;

static bool watch_change_begin(void)
{
    if(watch_before.active || watch_pending || rec_mine || rec_watch_iq_status(NULL,0))return false;
    if(!rec_watch_enabled())return true;
    watch_before.source=rec_watch_source();watch_before.radio=ls_rsel_saved(LS_RSEL_SUBGHZ_READ);
    watch_before.hz=rec_get_freq();watch_before.mod=rec_get_mod();
    watch_before.lr_fsk=rec_watch_lr_fsk();watch_before.lr_raw=rec_watch_lr_raw();
    rec_watch_fsk_get(&watch_before.fsk);
    watch_before.thresh=rec_get_thresh();watch_before.gap=rec_get_gap_ms();
    watch_before.pulse=rec_get_min_pulse();watch_before.edges=rec_get_min_edges();
    watch_before.bw=rec_get_bw();watch_before.span=rec_get_max_span();
    if(!rec_watch_enable(false))return false;
    rec_disarm_only();
    watch_before.active=true;
    return true;
}

static bool watch_change_end(bool applied)
{
    if(!watch_before.active)return applied;
    if(applied && watch_set(true)) {
        if(!watch_pending)watch_before.active=false;
        return true;
    }
    watch_before.active=false;
    watch_pending=false;
    (void)rec_watch_select_source(watch_before.source);
    (void)settings_set_radio_choice(LS_RSEL_SUBGHZ_READ,watch_before.radio==LS_RSEL_NONE?-1:(int)watch_before.radio);
    (void)rec_set_freq(watch_before.hz);
    rec_set_mod(watch_before.mod);
    (void)rec_watch_set_lr_fsk(watch_before.lr_fsk);
    (void)rec_watch_set_lr_raw(watch_before.lr_raw);
    (void)rec_watch_fsk_set(&watch_before.fsk);
    rec_set_thresh(watch_before.thresh);rec_set_gap_ms(watch_before.gap);
    rec_set_min_pulse(watch_before.pulse);rec_set_min_edges(watch_before.edges);
    rec_set_bw(watch_before.bw);rec_set_max_span(watch_before.span);
    (void)watch_set(true);
    return false;
}
static bool retune_watch(uint32_t hz)
{
    if(!rec_watch_retune_nowait(hz))return false;
    rec_disarm_only();
    retune_pending=hz;
    watch_mine=true;
    return true;
}
static void tune(double mhz)
{
    raw_monitor_stop();
    if(rec_watch_source()==REC_SOURCE_CC1101 && !((mhz>=300 && mhz<=348)||(mhz>=387 && mhz<=464)||(mhz>=779 && mhz<=928))) {
        LS_SNPUTS(t_scr_subghz_cc1101_300_348_387, feedback, sizeof(feedback), "CC1101: 300-348 / 387-464 / 779-928 MHz");return;
    }
    if(!isfinite(mhz) || mhz<1 || mhz>4294) {LS_SNPUTS(t_scr_subghz_frequency_outside_receiver_range, feedback, sizeof(feedback), "Frequency outside receiver range");return;}
    /* A new frequency while listening is not a reason to refuse: the
       receiver is stopped, retuned and started again, as a Flipper does. */
    const bool was=rec_watch_enabled();
    const uint32_t hz=(uint32_t)(mhz*1e6+.5);
    if(was && rec_watch_source()==REC_SOURCE_SX1262) {
        if(!retune_watch(hz))snprintf(feedback,sizeof(feedback),"Receiver busy or frequency outside range");
        return;
    }
    if(was && !watch_set(false)) {snprintf(feedback,sizeof(feedback),"Could not stop the receiver to retune");return;}
    rec_disarm_only();
    if(!rec_set_freq(hz))
        LS_SNPUTS(t_scr_subghz_frequency_refused_by_selected, feedback, sizeof(feedback), "Frequency refused by selected receiver");
    else source_frequency[rec_watch_source()]=rec_get_freq();
    if(was && !watch_set(true))snprintf(feedback,sizeof(feedback),"Tuned; the receiver would not restart");
}
static void peer_done(int i)
{
    if(i==0)rec_watch_alert_target("");
    else if(i<=LS_MESH_MAX_PEERS && peers[i-1][0])rec_watch_alert_target(peers[i-1]);
}
static void setup_value(double value)
{
    static const double low[]={0,2,4,10,6},high[]={255,2000,10000,30000,4096};
    if(setup_item<0 || setup_item>4 || !isfinite(value) || value<low[setup_item] || value>high[setup_item]) {
        LS_SNPUTS(t_scr_subghz_value_outside_the_displayed, feedback, sizeof(feedback), "Value outside the displayed range");return;
    }
    if(!watch_change_begin())return;
    rec_disarm_only();
    int n=(int)(value+.5);
    if(setup_item==0)rec_set_thresh(n);
    else if(setup_item==1)rec_set_gap_ms(n);
    else if(setup_item==2)rec_set_min_pulse(n);
    else if(setup_item==3)rec_set_max_span((uint32_t)n*1000);
    else rec_set_min_edges(n);
    watch_change_end(true);
}
/* What the SX1262 listens with. The other sources time edges and have no
   modulation to set; this one demodulates, and a receiver pointed at the
   wrong rate or sync word hears nothing at all while looking exactly like
   one that is working. */
static int fsk_item;
static void fsk_value(double value)
{
    static const double low[]={600,600,5,8,0};
    static const double high[]={300000,200000,467,1024,4294967295.0};
    if(fsk_item<0 || fsk_item>4 || !isfinite(value) ||
       value<low[fsk_item] || value>high[fsk_item]) {
        LS_SNPUTS(t_scr_subghz_value_outside_the_displayed, feedback, sizeof(feedback), "Value outside the displayed range");return;
    }
    rec_fsk_mod_t m; rec_watch_fsk_get(&m);
    switch(fsk_item) {
    case 0: m.bitrate=(uint32_t)(value+.5); break;
    case 1: m.deviation_hz=(uint32_t)(value+.5); break;
    case 2: m.bandwidth_khz=(uint16_t)(value+.5); break;
    case 3: m.preamble_bits=(uint16_t)(value+.5); break;
    default: m.sync_word=(uint32_t)value; break;
    }
    if(!watch_change_begin())return;
    const bool applied=rec_watch_fsk_set(&m);
    watch_change_end(applied);
    if(!applied) {
        LS_SNPUTS(t_scr_subghz_refused_check_the_rate, feedback, sizeof(feedback), "Refused - check the rate and deviation");
        return;
    }
    rec_watch_fsk_get(&m);
    LS_SNPRINTF(t_scr_subghz_lu_bd_1f_khz, feedback,sizeof(feedback),"%lu bd  %.1f kHz dev  %u kHz bw  sync %08lX",
        (unsigned long)m.bitrate,m.deviation_hz/1000.0,
        (unsigned)m.bandwidth_khz,(unsigned long)m.sync_word);
}
static void fsk_done(int i)
{
    if(i==5) {
        const rec_fsk_mod_t d={.bitrate=4800,.deviation_hz=25000,
            .sync_word=0x2DD42DD4u,.preamble_bits=32,.bandwidth_khz=59};
        if(!watch_change_begin())return;
        const bool applied=rec_watch_fsk_set(&d);
        watch_change_end(applied);
        snprintf(feedback,sizeof(feedback),"%s",applied?"Defaults restored":"Defaults refused");
        return;
    }
    if(i<0 || i>4)return;
    rec_fsk_mod_t m; rec_watch_fsk_get(&m);
    static const char *const T[]={"BIT RATE 600-300000","DEVIATION 600-200000 Hz",
        "BANDWIDTH 5-467 kHz","PREAMBLE 8-1024 bits","SYNC WORD, DECIMAL"};
    static const char *const U[]={"baud","Hz","kHz","bits","decimal"};
    const double v[]={m.bitrate,m.deviation_hz,m.bandwidth_khz,m.preamble_bits,
                      (double)m.sync_word};
    fsk_item=i;
    ls_numpad_open(T[i],U[i],v[i],fsk_value);
}
static void fsk_setup_open(void)
{
    rec_fsk_mod_t m; rec_watch_fsk_get(&m);
    char d0[24],d1[24],d2[24],d3[24],d4[32];
    snprintf(d0,sizeof(d0),"%lu baud",(unsigned long)m.bitrate);
    snprintf(d1,sizeof(d1),"%.1f kHz",m.deviation_hz/1000.0);
    snprintf(d2,sizeof(d2),"%u kHz",(unsigned)m.bandwidth_khz);
    snprintf(d3,sizeof(d3),"%u bits",(unsigned)m.preamble_bits);
    /* Hex here because that is how a sync word is written everywhere else,
       and decimal on the keypad because that is all it can type. */
    snprintf(d4,sizeof(d4),"%08lX",(unsigned long)m.sync_word);
    char title[24];
    snprintf(title,sizeof(title),"%s RECEIVE",ls_rsel_name(LS_RSEL_LORA));
    ls_picker_open(title,fsk_done);
    ls_picker_add("Bit rate",d0);
    ls_picker_add("Deviation",d1);
    ls_picker_add("Bandwidth",d2);
    ls_picker_add("Preamble",d3);
    ls_picker_add("Sync word",d4);
    ls_picker_add("Restore defaults",LS_TEXT(t_scr_subghz_4800_25k_2dd42dd4, "4800 / 25k / 2DD42DD4"));
}
static void setup_done(int i)
{
    if(i==5) {
        if(!watch_change_begin())return;
        rec_disarm_only();rec_set_thresh(0);rec_set_gap_ms(30);rec_set_min_pulse(40);
        rec_set_max_span(8000000);rec_set_min_edges(6);rec_set_bw(0);
        if(!watch_change_end(true))return;
        LS_SNPUTS(t_scr_subghz_capture_defaults_restored, feedback, sizeof(feedback), "Capture defaults restored");return;
    }
    if(i<0 || i>4)return;
    setup_item=i;
    const char *title[]={"THRESHOLD 0=AUTO,1-255","END GAP 2-2000 ms","MIN PULSE 4-10000 us","MAX SPAN 10-30000 ms","MIN EDGES 6-4096"};
    const char *unit[]={"magnitude","ms","us","ms","edges"};
    double value[]={rec_get_thresh(),rec_get_gap_ms(),rec_get_min_pulse(),rec_get_max_span()/1000.,rec_get_min_edges()};
    ls_numpad_open(title[i],unit[i],value[i],setup_value);
}
/* RECORD keeps a raw copy of one burst: REC's slicer on an SDR, or the
   LoRa chip's own I/Q. The CC1101 has neither. */
static bool can_record(void)
{
    /* An SDR source with no dongle fitted can no more record than the
       CC1101: say so at once, not after five seconds of RECORDING. */
    return (rec_watch_source()==REC_SOURCE_RTL && !ls_rsel_absent(source_radio())) ||
           (rec_watch_source()==REC_SOURCE_SX1262 && lr_wf_available());
}
/* LEARN measures a 2-FSK transmitter, which only the LoRa chip demodulates. */
static bool can_learn(void) { return rec_watch_source()==REC_SOURCE_SX1262; }

/* WHY a control is greyed out, in the words of the thing blocking it.

   A disabled button that says nothing when pressed teaches the operator that
   the screen is broken. Every one of these is a real precondition somewhere
   below; saying it out loud costs a line and removes the guessing. NULL means
   the control is live. */
static const char *disabled_reason(char c)
{
    const bool watching=rec_watch_enabled();
    const bool learning=rec_watch_learn_busy();
    /* RECORD holds the receiver armed until a burst lands; anything that
       retunes or takes the radio waits for it, and D is the way out. */
    if(rec_mine && (c=='f' || c=='r' || c=='s' || c=='n' || c=='w' || c=='l'))
        return "Stop RECORD first (D)";
    if(rec_watch_iq_status(NULL,0) && (c=='f' || c=='r' || c=='s' || c=='n' || c=='w' || c=='l'))return "Stop I/Q recording first";
    switch(c) {
    case 'w': return !s.ready?"Still loading capture history from the card":
                     learning?LS_KEYS("LEARN has the radio - L stops it", "LEARN has the radio: stop it first"):
                     !watching && rec_watch_scan_busy()?"Stop SCAN before WATCH (N)":NULL;
    case 'f': return rec_watch_scan_busy()?"Stop SCAN before retuning (N)":
                     learning?"Stop LEARN before retuning (L)":NULL;
    /* Stopping a sweep must never be refused. Starting one stops WATCH
       itself, once a band is picked: the sweep and the receiver want the
       same radio, and making somebody stop one by hand to start the other
       is the compartment this screen is trying not to be. */
    case 'n': return rec_watch_scan_busy()?NULL:
                     learning?"Stop LEARN before sweeping (L)":NULL;
    case 's': return rec_watch_scan_busy()?"Stop SCAN before changing capture settings (N)":
                     learning?"Stop LEARN before changing capture settings (L)":
                     rec_watch_source()==REC_SOURCE_CC1101?
                     "CC1101 capture settings are fixed":
                     NULL;
    case 'r': return learning?"Stop LEARN before changing source (L)":NULL;
    case 'p': return s.count?NULL:"Nothing captured yet";
    case 'j': return s.count?NULL:"Nothing captured yet";
    case 'e': return !s.count?"Nothing captured yet":
                     s.exporting?"An export is already running":NULL;
    /* Stopping LEARN is never refused; starting it stops WATCH and brings it
       back afterwards, so WATCH is not a reason either. */
    case 'l': {
        EXT_RAM_BSS_ATTR static char lora_only[48];
        if(learning)return NULL;
        snprintf(lora_only,sizeof(lora_only),"LEARN measures on the %s - SETTINGS > Radio",ls_rsel_name(LS_RSEL_LORA));
        return !can_learn()?lora_only:
               rec_watch_scan_busy()?"Stop SCAN before LEARN (N)":NULL;
    }
    case 'd': case 'v': {
        EXT_RAM_BSS_ATTR static char rtl_only[48];
        if(rec_mine || (c=='v' && on_band()))return NULL;
        LS_SNPRINTF(t_scr_subghz_record_records_with, rtl_only,sizeof(rtl_only),"RECORD needs the %s or %s",ls_rsel_name(LS_RSEL_SDR_RTL),ls_rsel_name(LS_RSEL_SDR_HACKRF));
        return !can_record()?rtl_only:
               c=='d' && !s.ready?"Still loading capture history from the card":
               rec_watch_scan_busy()?"Stop SCAN before RECORD (N)":
               learning?"Stop LEARN before RECORD (L)":NULL;
    }
    default:  return NULL;
    }
}

/* The menus call straight into it, and it is defined below them. */
/* The W16 reads levels against full scale: a "dBm" in its words is a "dB". */
static void swept_unit(char *t)
{
    char *u=ls_wf_source_w16() && ls_rsel_absent(source_radio())?strstr(t,"dBm"):NULL;
    if(u)memmove(u+2,u+3,strlen(u+3)+1);
}
static bool s_iq_view;
/* LIVE I/Q is running because START was pressed with that chart chosen. */
static bool iq_live;
static void iq_view_stop(void)
{ if (s_iq_view) { ls_wf_source_release(); s_iq_view = false; } }

static void action(char c);
/* READ listens as soon as it opens. The list of captures comes off the card
   first, which takes seconds on a full one: the start waits for it. */
static bool read_when_ready;
static void read_listen(void)
{
    read_when_ready=!s.ready && !rec_watch_enabled();
    if(!read_when_ready && !rec_watch_enabled() && !disabled_reason('w'))action('w');
}
static bool go_back(void);
static bool rem_action(char c);
static bool imp_action(char c);
static bool imp_up(void);
static void lib_key(char c);
static bool lib_all_marked(void);
static void rem_scan(void);
static void rem_save(void);
static void rem_stop(void);
static char rem_path[112];
static int saved_more_w;         /* the ... key at the end of each row */
static void more_key(tui_surface *sf,tui_rect row,int w,uint8_t hue,const char *face,bool lit);
static void mid_key(tui_surface *sf,tui_rect r,int slot,const char *label,char c,uint8_t hue);

/* A picker returns the index it was added at, and these lists are built
   conditionally - a capture that cannot be replayed has no REPLAY row - so
   the index alone does not say which action was chosen. This remembers what
   each row meant. */
/* Twelve. It was eight, and MORE reached nine - menu_add silently dropped
   the last one, so DETAILS was simply missing from the list. MORE is five
   rows now and the longest list here is TUNE at eight, but the cap stays
   above the longest of them with room to spare: a cap that discards the
   caller's input without saying so is worse than one that is too small. */
static char menu_id[12];
static int  menu_n;
static void menu_add(char id, const char *label, const char *detail)
{
    if (menu_n < (int)sizeof(menu_id) && ls_picker_add(label, detail))
        menu_id[menu_n++] = id;
}

/* How hard to send it.

   It used to be 14 dBm with no say in the matter, which is the wrong default
   in both directions: too much for a receiver on the bench a foot away, and
   not enough for the thing you are actually trying to reach. The four steps
   are the radio's own, and the list says what each one is for rather than
   leaving the operator to know what a dBm is. Replay stops at +10 dBm on
   every radio (subghz_tx_refusal). */
#define TX_STEPS SUBGHZ_TX_STEPS
#define TX_STEP_NAME(i) subghz_tx_step_name(i)
static int tx_step;
static bool tx_resume = true;
static int tx_pend_kind;
static uint32_t tx_pend_id;
static int tx_pend_dbm;
static int64_t tx_pend_until;
static bool tx_paused_watch, tx_waiting;
static bool watch_set(bool on);
/* WATCH off for a SEND or a SCAN, without waiting on the radio. On the SX1262
   the worker takes the receiver down behind this; SEND and SCAN wait for it
   in the frame tick (tx_pump, scan_next), so the screen keeps drawing. A
   synchronous stop held the UI for up to 1.5 s, longer while the worker was
   still storing what it had just heard. */
static bool watch_release(void);

static int tx_dbm(uint8_t source)
{
    return subghz_tx_step_dbm(tx_step, source == REC_SOURCE_CC1101);
}
static const rec_watch_event_t *picked(void)
{
    for (int i = 0; i < s.count; i++)
        if (s.event[i].id == pick_id) { selected = i; return &s.event[i]; }
    return selected < s.count ? &s.event[selected] : NULL;
}
static int tx_face_dbm(void)
{
    const rec_watch_event_t *e = picked();
    return tx_dbm(e ? e->source : (uint8_t)rec_watch_source());
}
static bool tx_busy(void)
{
    return tx_pend_kind || tx_waiting || rec_watch_replay_status(NULL, 0);
}
static void tx_power_step(int d, bool wrap)
{
    if (tx_busy()) { snprintf(feedback, sizeof(feedback), "Wait for the send to finish"); return; }
    int n = tx_step + d;
    if (wrap) n = (n % TX_STEPS + TX_STEPS) % TX_STEPS;
    else if (n < 0) n = 0;
    else if (n >= TX_STEPS) n = TX_STEPS - 1;
    tx_step = n;
    ls_rec_player_set_power(n);
    snprintf(feedback, sizeof(feedback), "TX power %s, %+d dBm", TX_STEP_NAME(n), tx_face_dbm());
}
static bool on_player(void);
static char player_why[72];               /* why the file on its page cannot be sent */
static const char *tx_blocked(void)
{
    if (on_player() && player_why[0]) return player_why;
    if (rec_watch_scan_busy()) return "Stop SCAN before sending (N)";
    if (rec_watch_learn_busy()) return "Stop LEARN before sending (L)";
    if (rec_mine) return "Stop RECORD before sending";
    if (rec_watch_iq_status(NULL, 0)) return "Stop I/Q recording first";
    if (tx_busy()) return "Still sending - wait for it to finish";
    return NULL;
}
static void tx_finish(void)
{
    if (!tx_paused_watch) return;
    tx_paused_watch = false;
    if (tx_resume && !rec_watch_enabled()) watch_set(true);
}
static char tx_result[160];
/* What a SEND is drawn with: the plain trace, ON THE AIR, or ON THE AIR for
   what READ hears too. */
enum { AIR_OFF, AIR_SEND, AIR_BOTH };
static uint8_t air_mode=AIR_SEND;
static bool air_tx_open,air_rx_open,air_visible;
static bool tx_sent_ok(void) { return !strncmp(tx_result, "Sent", 4); }
static char pending_file[SGL_PATH];
static char sent_file[SGL_PATH];           /* what is on the air, for RECENTLY SENT */
static void lib_sent_file(const char *path);
static void tx_pump(void)
{
    if (tx_pend_kind) {
        const bool queued = tx_pend_kind == 1 ? rec_watch_request_replay(tx_pend_id, tx_pend_dbm)
                                              : tx_pend_kind == 2 ? ls_rec_player_play() :
                                                rec_watch_request_replay_file(pending_file,tx_pend_dbm);
        if (queued) {
            snprintf(sent_file, sizeof(sent_file), "%s", tx_pend_kind == 2 ? ls_rec_player_path() : tx_pend_kind == 3 ? pending_file : "");
            tx_pend_kind = 0; tx_waiting = true;
        }
        else if (esp_timer_get_time() > tx_pend_until) {
            tx_pend_kind = 0;
            snprintf(tx_result,sizeof(tx_result),"Radio busy - press SEND again");
            snprintf(feedback,sizeof(feedback),"%s",tx_result);
            tx_finish();
        }
        return;
    }
    if (tx_waiting && !rec_watch_replay_status(NULL, 0)) {
        tx_waiting = false;
        /* The send's own answer, in the status line and on ON THE AIR: the
           line used to stay on "Sending..." and the panel said "sent" from
           the clock whatever happened. */
        rec_watch_replay_status(tx_result, sizeof(tx_result));
        if (tx_result[0]) snprintf(feedback, sizeof(feedback), "%.*s", (int)sizeof(feedback) - 1, tx_result);
        if (sent_file[0] && tx_sent_ok()) lib_sent_file(sent_file);
        tx_finish();
    }
}
static uint32_t air_tx_press;
static bool tx_take_radio(void)
{
    const char *no = tx_blocked();
    if (no) { snprintf(feedback, sizeof(feedback), "%s", no); return false; }
    tx_result[0] = 0;
    air_tx_open = air_mode!=AIR_OFF;
    {   /* What is on the air from here on is this press's. */
        static EXT_RAM_BSS_ATTR rec_air_t was;
        air_tx_press = rec_watch_air(true, &was) ? was.seq : 0;
    }
    if (rec_watch_enabled()) {
        if (!watch_release()) {
            snprintf(tx_result,sizeof(tx_result),"Could not pause WATCH to send");
            snprintf(feedback,sizeof(feedback),"%s",tx_result);
            return false;
        }
        tx_paused_watch = true;
    }
    /* Long enough for the worker to finish storing a capture and let go. */
    tx_pend_until = esp_timer_get_time() + 6000000;
    return true;
}
static void tx_capture(const rec_watch_event_t *e)
{
    if (!e) { LS_SNPUTS(t_scr_subghz_nothing_captured_yet, feedback, sizeof(feedback), "Nothing captured yet"); return; }
    if (!tx_take_radio()) return;
    tx_pend_kind = 1;
    tx_pend_id = e->id;
    tx_pend_dbm = tx_dbm(e->source);
    LS_SNPRINTF(t_scr_subghz_sending_lu_at_d, feedback,sizeof(feedback),"Sending #%lu at %d dBm...",
             (unsigned long)e->id, tx_pend_dbm);
    tx_pump();
}
static void tx_player(void)
{
    ls_rec_player_set_power(tx_step);
    if (!tx_take_radio()) return;
    tx_pend_kind = 2;
    snprintf(feedback, sizeof(feedback), "Sending at %s power...", TX_STEP_NAME(tx_step));
    tx_pump();
}
static void replay_power_done(int index)
{
    if (index < 0 || index >= TX_STEPS) return;
    rec_watch_snapshot(&s);
    tx_step = index;
    ls_rec_player_set_power(index);
    tx_capture(picked());
}
static void replay_power_open(void)
{
    const char *const WHY[SUBGHZ_TX_STEPS_MAX] = {
        "Bench test, a few feet",
        "Same room",
        "Normal range",
        "Power limit",
        "Unlocked",
        "Unlocked",
        "Chip maximum, unlocked"
    };
    static char label[SUBGHZ_TX_STEPS_MAX][16];
    const rec_watch_event_t *e = picked();
    const bool cc = e && e->source==REC_SOURCE_CC1101;
    if (cc) ls_picker_open(LS_TEXT(t_scr_subghz_cc1101_nominal_power, "CC1101 NOMINAL POWER"),replay_power_done);
    else ls_picker_open("SEND AT", replay_power_done);
    for (int i = 0; i < TX_STEPS; i++) {
        snprintf(label[i], sizeof(label[i]), "%d dBm", subghz_tx_step_dbm(i, cc));
        ls_picker_add(label[i], i == tx_step ? (cc ? "in use - send once" : "in use") : cc ? "Send RAW OOK once" : WHY[i]);
    }
}

static void capture_menu_done(int index)
{
    if (index < 0 || index >= menu_n) return;
    rec_watch_snapshot(&s);
    const rec_watch_event_t *e = picked();
    if (!e) return;
    switch (menu_id[index]) {
    case 'P':
        if (!rec_watch_request_pin(e->id,!e->pinned))
            snprintf(feedback,sizeof(feedback),"Pin request busy");
        break;
    case 'J': action('j'); break;
    default: break;
    }
}

/* FIND THE SIGNAL FIRST.

   Everything else on this screen assumes you already know the frequency. A
   sweep is the one part of "what is out there" that can be measured rather
   than guessed, so it comes first and the answer is offered as something to
   tune to rather than a number to copy down. */
/* THE BAND, AS IT IS, FILLING THE PANE.

   A percentage on a thin bar tells you the firmware is alive. It does not
   tell you whether anything is out there, which is the only question a scan
   exists to answer. Thirty-two bins drawn as columns do: press the remote
   and a column jumps, and you can see which one before any list is written.

   The column heights are scaled between this pass's floor and the strongest
   thing seen so far, so the display uses its whole height whether the band
   is dead quiet or full. A fixed dBm range would spend most of its height
   on nothing. */
static const char *const SCAN_LOOK_NAME[SCAN_LOOKS] =
    {"dB BANDS","HEAT","ICE","PHOSPHOR","NEON"};
static const char *const SCAN_GRAIN_NAME[SCAN_GRAINS] =
    {"BARS","ASCII","WATERFALL","LIVE I/Q"};

static void tx_gauge(tui_surface *sf, tui_rect box)
{
    if (ls_dui_desk()) {
        /* A desk window shows power in its status bar. */
        snprintf(s_status_note, sizeof(s_status_note), LS_TX_UNLOCKED ? "Unlocked TX %+d dBm%s" : "TX %+d dBm%s",
                 tx_face_dbm(), tx_busy() ? ", sending" : "");
        return;
    }
    if (box.w < 30 + (LS_TX_UNLOCKED ? 18 : 0) || box.h < 3) return;
    ls_scan_look_load();
    char t[24];
    snprintf(t, sizeof(t), LS_TX_UNLOCKED ? " UNLOCKED TX %+d dBm " : " TX %+d dBm ", tx_face_dbm());
    const int tw = (int)strlen(t);
    const int x = box.x + box.w - tw - TX_STEPS * 2 - 3;
    const int y = box.y + box.h - 1;
    const bool blink = tx_busy() && (esp_timer_get_time() / 160000) % 2 == 0;
    tui_put_str(sf, box, x, y, t, blink ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)
                                  : LS_TX_UNLOCKED ? ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK))
                                  : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    for (int j = 0; j < TX_STEPS; j++) {
        const float over = 10.0f + 36.0f * j / (TX_STEPS - 1);
        const bool lit = j <= tx_step;
        const char g = lit ? ls_scan_glyph(12, 2 + 2 * j) : LS_TUI_TRACE(1);
        const uint8_t at = lit ? ls_ink_hue(TUI_ATTR(ls_scan_colour(over, LS_SCAN_WINDOW_DB) | TUI_BRIGHT, TUI_BLACK))
                               : LS_ATTR_DIM;
        tui_put_char(sf, box, x + tw + j * 2, y, g, at);
        tui_put_char(sf, box, x + tw + j * 2 + 1, y, g, at);
    }
}

/* SOMETHING HAPPENED, said without sound or vibration.

   Not everyone wants the device buzzing, and a detection that only shows up
   as a number quietly incrementing is a detection nobody notices. This
   flashes for a second and a bit: long enough to catch an eye that was
   somewhere else, short enough not to sit there afterwards pretending it is
   still happening. */
#define HIT_FLASH_US 1400000
static int64_t hit_flash_us;
static int hit_flash_seen;
static uint32_t hit_flash_hz;
static void hit_flash_poll(void)
{
    const int hits = rec_watch_scan_events();
    if (hits > hit_flash_seen) {
        hit_flash_us = esp_timer_get_time();
        hit_flash_hz = rec_watch_scan_last_hit();
    }
    hit_flash_seen = hits;
}
static bool hit_flashing(void)
{
    return hit_flash_us &&
           esp_timer_get_time() - hit_flash_us < HIT_FLASH_US;
}
/* On for 160 ms, off for 160 ms: a blink, not a strobe. */
static bool hit_flash_on(void)
{
    if (!hit_flashing()) return false;
    return ((esp_timer_get_time() - hit_flash_us) / 160000) % 2 == 0;
}

/* The detections strongest first, as the table lists them. A finished sweep
   is already sorted; a running one is in the order things were found, so
   ENTER has to sort the same way or it opens a different row from the one
   that is lit. */
static int hits_sorted(rec_scan_bin_t *hit)
{
    int n = rec_watch_scan_result(hit, REC_SCAN_BINS);
    if (n < 0) n = 0;
    for (int i = 1; i < n; i++) {
        const rec_scan_bin_t k = hit[i];
        int j = i - 1;
        while (j >= 0 && hit[j].dbm < k.dbm) { hit[j + 1] = hit[j]; j--; }
        hit[j + 1] = k;
    }
    return n;
}

/* WHAT IT ACTUALLY FOUND, as a table rather than a picker.

   The old answer was a list of frequencies, which cannot distinguish a
   transmitter that spoke once from one that is still going. Count and
   age are what make a detection worth acting on. */
static void hits_table(tui_surface *sf, tui_rect r)
{
    static EXT_RAM_BSS_ATTR rec_scan_bin_t hit[REC_SCAN_BINS];
    const int n = hits_sorted(hit);
    det_row_n = 0;
    char line[110];

    LS_SNPRINTF(t_scr_subghz_detections_d_bursts_on, line, sizeof(line), "DETECTIONS  %d bursts on %d freq, over %.0f dB",
             rec_watch_scan_events(), n, (double)rec_watch_scan_threshold());
    tui_put_str(sf, r, r.x, r.y, line,
                TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    if (!n) {
        tui_put_str(sf, r, r.x, r.y + 2,
                    "Nothing has crossed the threshold yet.", LS_ATTR_DIM);
        tui_put_str(sf, r, r.x, r.y + 3,
                    "Leave SCAN running and transmit.", LS_ATTR_DIM);
        return;
    }
    LS_SNPRINTF(t_scr_subghz_11s_7s_5s_5s, line, sizeof(line), "%-11s %7s %5s %5s %8s",
             "MHz", "dBm", "over", "seen", "last");
    tui_put_str(sf, r, r.x, r.y + 1, line, LS_ATTR_DIM);

    ls_open_key(sf,&r,"OPEN",TUI_CYAN);
    const int64_t now = esp_timer_get_time();
    det_row_h=r.h>=26 && r.w<r.h*2?3:2;
    const bool paging=n>(r.h-3)/det_row_h;
    const int rows=(r.h-(paging?5:3))/det_row_h;
    det_total=n;
    if(det_sel>=n)det_sel=n-1;
    if(det_sel<0)det_sel=0;
    if(!det_free)det_first=rows>0?det_sel/rows*rows:0;
    if(rows>0 &&
       ls_slide_list(&det_drag,tui_rect_make(r.x,r.y+2,r.w,rows*det_row_h),det_row_h,&det_first,
                     drag_span(&det_drag.drag,det_first,n,rows),rows,&det_sel))det_free=true;
    if(det_sel>=n)det_sel=n-1;
    if(det_first>=n)det_first=n-1;
    if(det_first<0)det_first=0;
    det_rows=tui_rect_make(r.x,r.y+2,r.w,(rows<n-det_first?rows:n-det_first)*det_row_h);
    det_row_n = 0;
    for (int i = det_first; i < n && i < det_first+rows; i++) {
        if (det_row_n < DET_ROWS_MAX) det_row_hz[det_row_n++] = hit[i].hz;
        const float over = hit[i].dbm - hit[i].floor;
        char age[12];
        if (!hit[i].last_us) snprintf(age, sizeof(age), "--");
        else {
            const uint32_t s_ago = (uint32_t)((now - hit[i].last_us) / 1000000);
            if (s_ago < 60) snprintf(age, sizeof(age), "%lus", (unsigned long)s_ago);
            else snprintf(age, sizeof(age), "%lum", (unsigned long)(s_ago / 60));
        }
        LS_SNPRINTF(t_scr_subghz_11_4f_7_0f, line, sizeof(line), "%-11.4f %7.0f %5.0f %5lu %8s",
                 hit[i].hz / 1e6, (double)hit[i].dbm, (double)over,
                 (unsigned long)hit[i].seen, age);
        /* The strongest is what a glance should land on. */
        const int y=det_rows.y+(i-det_first)*det_row_h;
        if(i==det_sel)ls_fill_dither(sf,tui_rect_make(r.x,y,r.w,det_row_h),LS_DITHER_LIGHT,TUI_CYAN);
        tui_put_str(sf, r, r.x, y, line,
                    i == det_sel ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK))
                           : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    }
    if(paging) {
        const ls_btn_t keys[]={{"PREV","<",'<',false,false},{"NEXT",">",'>',false,false}};
        det_pager=tui_rect_make(r.x,r.y+r.h-3,r.w,3);
        ls_btn_bar_radio(sf, det_pager, keys, 2, -1, LS_BTN_SLOT_QUICK,
                         LS_BTN_RADIO_RAISED, 1, NULL);
    } else tui_put_str(sf,r,r.x,r.y+r.h-1,LS_HINT("UP/DOWN select, ENTER or tap to act", "Tap to act"),LS_ATTR_DIM);
}

/* Columns left of the track that still grab it. */
#define GATE_REACH 5

/* The threshold as a height on the plot, from a row inside gate_hit. */
static float gate_db_at_row(int y)
{
    if (y < gate_hit.y) y = gate_hit.y;
    if (y > gate_hit.y + gate_hit.h - 1) y = gate_hit.y + gate_hit.h - 1;
    const int from_bottom = gate_hit.y + gate_hit.h - 1 - y;
    /* The inverse of the drawing: rows are dB over floor + noise. Whole dB:
       a row is a few dB, and "8.25" in the keypad reads as a mistake. */
    return roundf(gate_hit_noise + gate_hit_span * (float)from_bottom / (float)gate_hit.h);
}
/* The row the line was last drawn on, absolute, and where its number sits. */
static int gate_line_y = -1;
static tui_rect gate_label_hit;

/* A finger that goes down on the track sets the gate where it lands and
   drags it, frame by frame, until it lifts - wherever it wanders.

   The track is the physical control, a finger wide down the right edge:
   tap the height you want. For a while only the line itself could be
   grabbed (the gate was once found at 39 dB after the device was carried
   with a thumb on that edge), but a target one row tall on a hairline rail
   could not be hit at all, which is worse; the value now shows while the
   finger is down, and a tap anywhere on the chart never moves it.

   The line moves in memory while the finger is down and is saved once when
   it lifts: a save per frame would be a flash write every 40 ms. */
static bool gate_dragging;
static void gate_follow_drag(void)
{
    int sc, sr, c, r;
    const bool held = gate_hit.h > 0 && ls_tui_touch_held(&sc, &sr, &c, &r);
    if (!held) {
        if (gate_dragging) {
            rec_watch_scan_set_threshold(rec_watch_scan_threshold());
            LS_SNPRINTF(t_scr_subghz_detect_above_0f_db, feedback, sizeof(feedback), "Detect above %.0f dB over the floor",
                     (double)rec_watch_scan_threshold());
        }
        gate_dragging = false;
        return;
    }
    /* A press that starts anywhere on the track takes it: tap the height
       you want, or drag. One that starts on the chart never does. */
    if (!gate_dragging) {
        if (!tui_rect_contains(gate_hit, sc, sr)) return;
        gate_dragging = true;
    }
    rec_watch_scan_preview_threshold(gate_db_at_row(r));
    LS_SNPRINTF(t_scr_subghz_detect_above_0f_db, feedback, sizeof(feedback), "Detect above %.0f dB over the floor",
             (double)rec_watch_scan_threshold());
}

/* What each column of the last drawn chart was, so a tap on a column offers
   that frequency - LISTEN HERE - instead of moving anything. */
static tui_rect chart_hit;
static int chart_n;
static uint32_t chart_hz[REC_SCAN_BINS];
static float chart_dbm[REC_SCAN_BINS];
static uint32_t det_selected_hz;
static int chart_column(int x)
{
    if (!chart_n || chart_hit.w <= 0) return -1;
    int i = (int)((long)(x - chart_hit.x) * chart_n / chart_hit.w);
    if (i < 0) i = 0;
    if (i >= chart_n) i = chart_n - 1;
    return i;
}

/* The detection picked in the list, marked on the chart so the two read as
   one view: 0 for none. */
static uint32_t band_mark_hz;

/* THE WATERFALL: one row a pass, newest at the top, every cell the bin's dB
   over the floor in the sweep's own colours, bright where it clears the
   gate. The bars show this moment; the waterfall shows the last minute,
   which is where a burst that landed between two looks still is. The
   sweep has no pass counter to hand, so a pass is taken as complete when
   its progress wraps - or, on a receiver whose progress does not move,
   every WF_PASS_US. The ring lives in PSRAM: 48 rows of 64 bins. */
#define WF_ROWS 48
#define WF_PASS_US 400000
static EXT_RAM_BSS_ATTR uint8_t wf_ring[WF_ROWS][REC_SCAN_BINS];   /* dB over floor, 0..255 */
static int wf_head, wf_count, wf_progress = -1;
static int wf_total, wf_pix_total = -1;   /* passes into the ring, ever; and into the picture */
static int64_t wf_last_us;
static uint32_t wf_lo_hz, wf_hi_hz;
static int wf_n;

static void wf_push(const rec_scan_bin_t *bins, int n, float floor_dbm)
{
    (void)floor_dbm;   /* each bin carries its own now */
    const int64_t now = esp_timer_get_time();
    const int progress = rec_watch_scan_progress();
    const uint32_t lo = n ? bins[0].hz : 0, hi = n ? bins[n - 1].hz : 0;
    if (n != wf_n || lo != wf_lo_hz || hi != wf_hi_hz) {        /* another band: start again */
        wf_head = wf_count = 0; wf_n = n; wf_lo_hz = lo; wf_hi_hz = hi; wf_last_us = 0;
        wf_pix_total = -1;
    }
    const bool wrapped = wf_progress >= 0 && progress < wf_progress;
    const bool stale = wf_progress == progress && now - wf_last_us >= WF_PASS_US;
    wf_progress = progress;
    if (!wrapped && !stale && wf_count) return;
    if (!wf_count && now - wf_last_us < WF_PASS_US) return;
    uint8_t *row = wf_ring[wf_head];
    for (int i = 0; i < REC_SCAN_BINS; i++) {
        float over = i < n ? bins[i].dbm - bins[i].floor : 0.0f;
        row[i] = (uint8_t)(over < 0 ? 0 : over > 255 ? 255 : over + 0.5f);
    }
    wf_head = (wf_head + 1) % WF_ROWS;
    if (wf_count < WF_ROWS) wf_count++;
    wf_total++;
    wf_last_us = now;
}

/* Drawn in panel pixels by the renderer FALLS and MUSIC use, not in cells:
   a cell a pass and a cell a bin was a blocky grid with hard steps. Each
   pass is a band of pixel lines, neighbouring bins blend, and the colours
   are FALLS's own map for the sweep's palette - dimmed below the gate, full
   strength from the gate up, so what crossed it stands out on the same
   scale the track sets. */
static ls_pwf_t *wf_pix;              /* PSRAM, made on the first waterfall */
static int wf_pix_n, wf_pix_mark = -2;

static void waterfall_release(void)
{
    if (wf_pix) ls_pwf_release(wf_pix);
}
/* Leaving SUB-GHZ gives the picture's PSRAM back; the ring of passes stays
   and fills a new picture when BAND is drawn again. */
static void waterfall_free(void)
{
    if (!wf_pix) return;
    ls_pwf_free(wf_pix);
#ifdef ESP_PLATFORM
    heap_caps_free(wf_pix);
#else
    free(wf_pix);
#endif
    wf_pix = NULL;
    wf_pix_total = -1;
    wf_pix_mark = -2;
}

static void waterfall_colours(float span, float noise_db, float gate_db)
{
    ls_pwf_stop_t pal[8], out[16];
    const int np = ls_wf_smooth_stops(ls_scan_palette ? ls_scan_palette - 1 : 0, pal);
    /* Codes are half-dB over the floor; the ground is the noise top, the
       top stop the top of the window, as the columns have them. */
    const float lo = noise_db * 2.0f, hi = span * 2.0f > lo + 8.0f ? span * 2.0f : lo + 8.0f;
    int at_g = (int)((gate_db * 2.0f - lo) * 255.0f / (hi - lo) + 0.5f);
    if (at_g < 1) at_g = 1;
    if (at_g > 255) at_g = 255;
    int n = 0;
    for (int i = 0; i < np && n < 14; i++) {
        if (pal[i].at >= at_g) {
            if (!n || out[n - 1].at < at_g) {
                /* The step at the gate: the colour there, dim then full. */
                const ls_pwf_stop_t a = i ? pal[i - 1] : pal[i], b = pal[i];
                const int d = b.at - a.at;
                const int t = d > 0 ? (at_g - a.at) * 256 / d : 256;
                const ls_pwf_stop_t c = {(uint8_t)at_g, (uint8_t)(a.r + (b.r - a.r) * t / 256),
                                         (uint8_t)(a.g + (b.g - a.g) * t / 256),
                                         (uint8_t)(a.b + (b.b - a.b) * t / 256)};
                out[n] = c;
                out[n].at = (uint8_t)(at_g - 1);
                out[n].r = (uint8_t)(c.r * 2 / 5); out[n].g = (uint8_t)(c.g * 2 / 5); out[n].b = (uint8_t)(c.b * 2 / 5);
                n++;
                out[n++] = c;
            }
            if (pal[i].at > at_g) out[n++] = pal[i];
        } else {
            out[n] = pal[i];
            if (i) { out[n].r = (uint8_t)(pal[i].r * 2 / 5); out[n].g = (uint8_t)(pal[i].g * 2 / 5);
                     out[n].b = (uint8_t)(pal[i].b * 2 / 5); }
            n++;
        }
    }
    ls_pwf_colours(wf_pix, out, n, lo, hi);
}

static void waterfall(tui_surface *sf, tui_rect cells, int n, float span, float noise_db,
                      float gate_db, int mark_bin)
{
    ls_ink_keep(cells);              /* a scope stays on black in any scheme */
    if (cells.w < 4 || cells.h < 2 || n < 2) return;
    if (!ls_tui_has_images()) {
        /* A surface without pictures (the text feed): the fall in cells. */
        for (int y = 0; y < cells.h && y < wf_count; y++) {
            const uint8_t *row = wf_ring[(wf_head - 1 - y + WF_ROWS) % WF_ROWS];
            for (int x = 0; x < cells.w; x++) {
                const int i = (int)((long)x * n / cells.w);
                const float over = row[i];
                if (over < noise_db) continue;
                tui_put_char(sf, cells, cells.x + x, cells.y + y, LS_TUI_BLOCK_FULL,
                             TUI_ATTR(ls_scan_colour(over, span) | (over >= gate_db ? TUI_BRIGHT : 0), TUI_BLACK));
            }
        }
        return;
    }
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw <= 0 || ch <= 0) cw = 10, ch = 17;
    if (!wf_pix) {
#ifdef ESP_PLATFORM
        wf_pix = heap_caps_calloc(1, sizeof(*wf_pix), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        wf_pix = calloc(1, sizeof(*wf_pix));
#endif
        if (!wf_pix) return;
    }
    const int w = cells.w * cw, h = cells.h * ch;
    const bool fresh = !wf_pix->img || wf_pix->w != w || wf_pix->h != h || wf_pix->bins != n;
    if (!ls_pwf_size(wf_pix, LS_PWF_DOWN, w, h, n)) {
        ls_safe_line(sf, cells, cells.y + cells.h / 2, "Not enough PSRAM for the waterfall", LS_ATTR_DIM);
        return;
    }
    if (fresh || wf_pix_n != n) {
        ls_pwf_axis_lerp(wf_pix, 0, n - 1);
        wf_pix_total = -1;
        wf_pix_n = n;
    }
    /* Whole dB on the window and the noise, so a wobbling peak does not
       recolour the history every frame. */
    waterfall_colours(roundf(span / 3.0f) * 3.0f, roundf(noise_db), gate_db);
    /* Every pass the picture has not had, oldest first, each as a band of
       lines: WF_ROWS passes fill it top to bottom. */
    const int per = h / WF_ROWS > 0 ? h / WF_ROWS : 1;
    if (wf_pix_total < 0 || wf_total - wf_pix_total > wf_count) {
        ls_pwf_clear(wf_pix);
        wf_pix_total = wf_total - wf_count;
    }
    for (; wf_pix_total < wf_total; wf_pix_total++) {
        const int back = wf_total - 1 - wf_pix_total;          /* 0 = newest */
        const uint8_t *row = wf_ring[(wf_head - 1 - back + WF_ROWS) % WF_ROWS];
        for (int k = 0; k < per; k++) {
            uint8_t *line = ls_pwf_push(wf_pix);
            if (!line) break;
            for (int i = 0; i < n; i++) {
                const int c = row[i] * 2;
                line[i] = (uint8_t)(c > 255 ? 255 : c);
            }
        }
    }
    /* The detection picked in the list, as a dotted line down its column. */
    const int mark_px = mark_bin >= 0 ? (int)(((long)mark_bin * 2 + 1) * w / (2L * n)) : -1;
    if (mark_px != wf_pix_mark) {
        ls_pwf_mark(wf_pix, mark_px, 0x07FF);
        wf_pix_mark = mark_px;
    }
    ls_pwf_compose(wf_pix, esp_timer_get_time(), 50000);
    ls_pwf_show(wf_pix, sf, cells);
}

static void spectrum(tui_surface *sf, tui_rect r)
{
    ls_ink_keep(r);              /* a scope stays on black in any scheme */
    ls_scan_look_load();
    gate_follow_drag();
    static EXT_RAM_BSS_ATTR rec_scan_bin_t bins[REC_SCAN_BINS];
    const int n = rec_watch_scan_live(bins, REC_SCAN_BINS);
    chart_n = 0;
    chart_hit = tui_rect_make(0, 0, 0, 0);
    gate_label_hit = chart_hit;
    gate_line_y = -1;
    if (r.h < 6 || r.w < 20) return;

    const float floor_dbm = rec_watch_scan_live_floor();
    /* Everything below is dB over each bin's OWN floor (rec_scan_bin_t). */
    int peak_i = 0;
    for (int i = 0; i < n; i++)
        if (bins[i].dbm - bins[i].floor > bins[peak_i].dbm - bins[peak_i].floor) peak_i = i;

    /* A FIXED window above the floor, not a fit to the tallest bin.

       Scaling to the observed peak was why this read as noise: on a quiet
       band the loudest bin IS noise, so a five dB thermal wobble got
       stretched to full height and every column looked like a find. Against
       a fixed 45 dB window, noise occupies the bottom tenth and a real
       signal towers over it - which is the whole point of looking. The
       window only grows, never shrinks, so something genuinely stronger
       still fits. */
    /* And always some room above the tallest column and above the gate,
       so the track can be tapped higher than either: a window that ended
       at the peak left nowhere on it to put a cut-off above a strong
       local transmitter. */
    float top = LS_SCAN_WINDOW_DB;
    if (n && bins[peak_i].dbm - bins[peak_i].floor + 6.0f > top) top = bins[peak_i].dbm - bins[peak_i].floor + 6.0f;
    if (rec_watch_scan_threshold() + 6.0f > top)
        top = rec_watch_scan_threshold() + 6.0f;
    /* Two spreads of noise, at most 10 dB, drawn as the baseline. */
    float noise_db = 2.0f * rec_watch_scan_live_spread();
    if (!(noise_db > 0.0f)) noise_db = 0.0f;
    if (noise_db > 10.0f) noise_db = 10.0f;

    /* Header: what it is doing, and the loudest thing it can hear. */
    char line[96];
    ls_safe_line(sf,r,r.y,"",LS_ATTR_DIM);
    if (hit_flashing()) {
        /* The whole header row, so it cannot be mistaken for the usual
           status text, and inverted on the blink. */
        if (hit_flash_hz) snprintf(line, sizeof(line), " HIT  %.4f MHz ", hit_flash_hz / 1e6);
        else snprintf(line, sizeof(line), " HIT ");
        tui_put_str(sf, r, r.x, r.y, line,
                    hit_flash_on() ? TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT)
                                   : TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
    } else {
        snprintf(line, sizeof(line), "%s", rec_watch_scan_stage());
        tui_put_str(sf, r, r.x, r.y, line[0] ? line : "Sweeping",
                    TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }
    if (ls_scan_palette && r.h >= 8) {
        snprintf(line, sizeof(line), "%s / %s", SCAN_LOOK_NAME[ls_scan_palette],
                 SCAN_GRAIN_NAME[ls_scan_grain]);
        if ((int)strlen(line) + 2 < r.w)
            tui_put_str(sf, r, r.x, r.y + r.h - 2, line, LS_ATTR_DIM);
    }
    if (n) {
        snprintf(line, sizeof(line), "%.4f  %.0f dBm", bins[peak_i].hz / 1e6,
                 (double)bins[peak_i].dbm);
        swept_unit(line);
        if ((int)strlen(line) + 2 < r.w)
            tui_put_str(sf, r, r.x + r.w - (int)strlen(line), r.y, line,
                        TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }

    const int top_row = r.y + 1;
    const int rows = r.h - 3;
    /* The detections' paging is the list's: the chart draws beside it now,
       and must not page it by the number of live bins. */
    if (rows < 3 || !n) return;

    /* Columns spanning the WHOLE width, edge to edge.

       Dividing the width by the bin count and using that for every column
       left the remainder blank - in portrait that is a quarter of the pane,
       which is what "not filling the width" was. Each column now runs from
       i*w/n to (i+1)*w/n, so they tile the pane exactly and the last one
       ends on the last usable cell rather than short of it. */
    const float span = top < 1.0f ? 1.0f : top;
    const int eighth_rows = rows * 8;

    /* The detection threshold, across the display and UNDER the bars.

       Without it, "did anything actually go off" needs arithmetic; with it,
       it needs a look. Drawn first on purpose: a column that reaches the
       threshold paints over it, so the line is visible exactly where nothing
       got there. */
    const float gate_db = rec_watch_scan_threshold();
    /* The gate's track has its own lane at the right edge, and the columns
       stop short of it: drawn over it, the last bins painted out the
       control below the line. */
    const bool lane = r.w >= 20 && rows >= 4;
    const tui_rect pr = lane ? tui_rect_make(r.x, r.y, r.w - 4, r.h) : r;
    /* On the columns' own scale - they rise from floor + noise_db - so a
       column that reaches the line is one that crosses the gate, and the
       number on the marker is still dB over the floor. */
    int gate_row = rows - 1 - (int)((gate_db - noise_db) / span * rows + 0.5f);
    if (gate_row > rows - 1) gate_row = rows - 1;
    {
        if (gate_row > 0 && gate_row < rows)
            for (int x = 0; x < pr.w; x += 2)
                tui_put_char(sf, r, r.x + x, top_row + gate_row, '-',
                             TUI_ATTR(TUI_RED, TUI_BLACK));
    }

    /* DRAG IT, down the whole side of the plot.

       Twelve dB over the floor is a guess about a room, and the operator can
       see where the line ought to sit - just above the grass, just under the
       thing they are trying to catch. A pair of three-cell buttons made that
       a fiddly repeated poke; a full-height track is one tap at the height
       you want, read against the same scale as the bars next to it.

       Light on purpose: it is a backdrop with a marker on it, and it must
       not compete with the measurement it sits beside. */
    if (lane) {
        const int gw = 3;
        const int gx = r.x + r.w - gw;
        /* The target is wider than the track: the track sits against the
           panel's edge, where a fingertip lands short of it. */
        gate_hit = tui_rect_make(gx - GATE_REACH, top_row, gw + GATE_REACH, rows);
        gate_hit_span = span;
        gate_hit_noise = noise_db;
        /* A solid track the full height, a finger wide - it is the control,
           and a hairline was too thin to hit - with the marker bright on it.
           Solid, not dithered: no shade slabs on this chart. */
        for (int y = 0; y < rows; y++)
            if (ls_tui_is_square())         /* a rail: the finger's target is the same */
                tui_put_char(sf, r, gx + 1, top_row + y, '|', TUI_ATTR(TUI_RED, TUI_BLACK));
            else for (int k = 0; k < gw; k++)
                tui_put_char(sf, r, gx + k, top_row + y, LS_TUI_BLOCK_FULL,
                             TUI_ATTR(y == gate_row ? (TUI_RED | TUI_BRIGHT) : TUI_RED, TUI_BLACK));
        /* The number rides with the marker, one row clear of the track ends
           so it is never half off the pane. */
        char gt[8];
        snprintf(gt, sizeof(gt), "%2.0f", (double)gate_db);
        int gy = gate_row;
        if (gy < 0) gy = 0;
        if (gy > rows - 1) gy = rows - 1;
        tui_put_str(sf, r, gx, top_row + gy, gt,
                    TUI_ATTR(TUI_BLACK, TUI_RED | TUI_BRIGHT));
        gate_line_y = top_row + gy;
        gate_label_hit = tui_rect_make(gx, top_row + gy, gw, 1);
    } else {
        gate_hit = tui_rect_make(0, 0, 0, 0);
    }
    /* Every column remembers what it is, for a tap that asks. The track's
       columns are the gate's, not a frequency's. */
    chart_n = n;
    chart_hit = tui_rect_make(pr.x, top_row, pr.w, rows);
    for (int i = 0; i < n && i < REC_SCAN_BINS; i++) {
        chart_hz[i] = bins[i].hz;
        chart_dbm[i] = bins[i].dbm;
    }
    wf_push(bins, n, floor_dbm);
    const bool falls = ls_scan_grain == SCAN_GRAIN_WATERFALL;
    if (falls) {
        /* Below the header row, which keeps the peak's reading in text. */
        int mark_bin = -1;
        if (band_mark_hz && n > 1 && band_mark_hz >= bins[0].hz && band_mark_hz <= bins[n - 1].hz) {
            mark_bin = 0;
            for (int i = 1; i < n; i++)
                if (labs((long)bins[i].hz - (long)band_mark_hz) <
                    labs((long)bins[mark_bin].hz - (long)band_mark_hz)) mark_bin = i;
        }
        waterfall(sf, tui_rect_make(pr.x, top_row + 1, pr.w, rows - 1), n, span, noise_db, gate_db, mark_bin);
    } else
        waterfall_release();

    for (int i = 0; i < n && !falls; i++) {
        const int xa = pr.x + (int)((long)i * pr.w / n);
        const int xb = pr.x + (int)((long)(i + 1) * pr.w / n);
        if (xb <= xa) continue;

        const float over = bins[i].dbm - bins[i].floor;
        /* The height starts above the noise this receiver shows, not at the
           floor: a receiver whose quiet readings scatter (the LR2021 at 433
           MHz, +/-4 dB) stood every column 5-15 dB up and read as a band
           full of signals beside a deaf one that sat on its floor. Colour,
           the gate and detection still use the reading itself. */
        float v = (over - noise_db) / span;
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        /* In eighths of a cell, so the BARS grain can draw a partial top. */
        const int he = (int)(v * eighth_rows + 0.5f);
        const int h = (he + 7) / 8;

        float hv = (bins[i].hold - bins[i].floor - noise_db) / span;
        if (hv < 0) hv = 0;
        if (hv > 1) hv = 1;
        const int hh = (int)(hv * rows + 0.5f);

        const uint8_t hue = ls_scan_colour(over, span);
        const int level = ls_scan_level(over, span);
        const bool strong = over >= gate_db;

        for (int y = 0; y < rows; y++) {
            const int from_bottom = rows - 1 - y;
            char g;
            uint8_t attr;
            if (from_bottom < h - 1) {
                g = ls_scan_glyph(level, 8);
                attr = TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK);
            } else if (from_bottom < h) {
                const int part = he - from_bottom * 8;
                g = ls_scan_glyph(level, part < 1 ? 1 : part);
                attr = TUI_ATTR(hue | (strong ? TUI_BRIGHT : 0), TUI_BLACK);
            }
            /* The decaying peak, as a cap above the live column. This is what
               catches a burst that landed between two looks at this bin,
               which at 60 ms a press is most of them. */
            else if (from_bottom == hh - 1 && hh > h) {
                const float ho = bins[i].hold - bins[i].floor;
                g = ls_scan_glyph(ls_scan_level(ho, span), 1);
                attr = TUI_ATTR(ls_scan_colour(ho, span) | TUI_BRIGHT, TUI_BLACK);
            } else if (from_bottom == 0) {
                /* The floor: one thin line, the same in every column. The
                   old quarter-shade row was a mottled strip across the
                   bottom of every sweep. */
                g = LS_TUI_TRACE(1);
                attr = TUI_ATTR(TUI_CYAN, TUI_BLACK);
            } else continue;
            for (int x = xa; x < xb; x++)
                tui_put_char(sf, r, x, top_row + y, g, attr);
        }
    }

    /* WHERE the peak is, as a line down the display.

       The frequency was only in the header, which means reading it and then
       looking back down to work out which column it belonged to. A marker on
       the peak column answers "which one" directly, and it is drawn in the
       gap ABOVE the bar so it never covers the reading it points at. */
    {
        const int px = pr.x + (int)((long)peak_i * pr.w / n) + (pr.w / n) / 2;
        float pv = (bins[peak_i].dbm - bins[peak_i].floor) / span;
        if (pv < 0) pv = 0;
        if (pv > 1) pv = 1;
        const int ph = (int)(pv * rows + 0.5f);
        /* On a hit the marker blinks with the header, so the eye is led from
           one to the other rather than having to find the column itself. */
        const bool blink = hit_flash_on();
        for (int y = 0; y < rows - ph && !falls; y++)
            tui_put_char(sf, r, px, top_row + y, blink ? '#' : '|',
                         blink ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
                               : TUI_ATTR(TUI_YELLOW, TUI_BLACK));
        /* The reading goes BESIDE the marker, at the top of the column it
           belongs to - not on the axis row, where it was just another
           number among the band edges and you still had to work out which
           column it went with. */
        char pk[24];
        snprintf(pk, sizeof(pk), "%.4f %.0f", bins[peak_i].hz / 1e6,
                 (double)bins[peak_i].dbm);
        const int pw = (int)strlen(pk);
        /* To the right of the line, or to its left when that would run off
           the pane. */
        int tx = px + 2;
        if (tx + pw > r.x + r.w) tx = px - pw - 1;
        if (tx < r.x) tx = r.x;
        if (tx + pw <= r.x + r.w)
            tui_put_str(sf, r, tx, top_row, pk,
                        TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    }

    /* The detection picked in the list, as a dotted line down its column:
       the list says how often, the chart says where. */
    if (!falls && band_mark_hz && n > 1 && band_mark_hz >= bins[0].hz && band_mark_hz <= bins[n - 1].hz) {
        int best = 0;
        for (int i = 1; i < n; i++)
            if (labs((long)bins[i].hz - (long)band_mark_hz) <
                labs((long)bins[best].hz - (long)band_mark_hz)) best = i;
        const int mx = pr.x + (int)((long)best * pr.w / n) + (pr.w / n) / 2;
        float mv = (bins[best].dbm - bins[best].floor) / span;
        if (mv < 0) mv = 0;
        if (mv > 1) mv = 1;
        const int mh = (int)(mv * rows + 0.5f);
        for (int y = 1; y < rows - mh; y++)
            tui_put_char(sf, r, mx, top_row + y, ':',
                         TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
    }

    /* While the line is held, its value beside it, big enough to read past
       the thumb on it - the feedback line is at the other end of the pane. */
    if (gate_dragging && gate_line_y >= 0 && gate_hit.w > 0) {
        char call[24];
        snprintf(call, sizeof(call), " DETECT %.0f dB ", (double)gate_db);
        const int cw = (int)strlen(call);
        const int cx = gate_hit.x - cw;
        if (cx >= r.x)
            tui_put_str(sf, r, cx, gate_line_y, call,
                        TUI_ATTR(TUI_BLACK, TUI_RED | TUI_BRIGHT));
    }

    /* The band edges, on the same row, kept clear of the peak label. */
    snprintf(line, sizeof(line), "%.3f", bins[0].hz / 1e6);
    const int lo_w = (int)strlen(line);
    tui_put_str(sf, r, r.x, r.y + r.h - 1, line, LS_ATTR_DIM);
    snprintf(line, sizeof(line), "%.3f", bins[n - 1].hz / 1e6);
    const int hi_w = (int)strlen(line);
    if (hi_w + 2 < r.w)
        tui_put_str(sf, r, r.x + r.w - hi_w, r.y + r.h - 1, line,
                    LS_ATTR_DIM);
    /* Between them, a tick under every frequency that has gone off: where
       the hits were, after the bars have dropped back. The picked one is
       the dotted line's colour. */
    if (n > 1) {
        static EXT_RAM_BSS_ATTR rec_scan_bin_t hit[REC_SCAN_BINS];
        const int nh = hits_sorted(hit);
        for (int k = nh - 1; k >= 0; k--) {
            if (hit[k].hz < bins[0].hz || hit[k].hz > bins[n - 1].hz) continue;
            int best = 0;
            for (int i = 1; i < n; i++)
                if (labs((long)bins[i].hz - (long)hit[k].hz) <
                    labs((long)bins[best].hz - (long)hit[k].hz)) best = i;
            const int tx = pr.x + (int)((long)best * pr.w / n) + (pr.w / n) / 2;
            if (tx <= r.x + lo_w || tx >= r.x + r.w - hi_w - 1) continue;
            const bool picked = band_mark_hz && hit[k].hz == band_mark_hz;
            tui_put_char(sf, r, tx, r.y + r.h - 1, '^',
                         picked ? TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)
                                : TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        }
    }
    /* Two calls rather than one with a chosen format: the branches do not
       take the same arguments, and passing both to whichever won handed the
       int to %f.  The ABI happened to hide it - a double vararg lands in an
       aligned register pair on this part, which is where the callee looks
       anyway - but it printed the wrong number on the host, and a format
       string picked at runtime is not something the compiler can keep
       checking for us. */
    const int hits = rec_watch_scan_hits();
    if (hits) LS_SNPRINTF(t_scr_subghz_d_found_floor_0f, line, sizeof(line), "%d found  floor %.0f dBm",
                       hits, (double)floor_dbm);
    else      LS_SNPRINTF(t_scr_subghz_nothing_yet_floor_0f, line, sizeof(line), "nothing yet  floor %.0f dBm",
                       (double)floor_dbm);
    swept_unit(line);
    if ((int)strlen(line) + 2 < r.w)
        tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(line), r.y + r.h - 2,
                    line, hits ? TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)
                               : LS_ATTR_DIM);

    /* What the colours mean, in dB over that floor. Only for the banded
       look: a continuous palette is a ramp, not five named steps, and
       labelling it with five would be a lie about what it shows. */
    if (!ls_scan_palette && r.h >= 8 && r.w >= 44) {
        const struct { const char *t; float d; } KEY[] = {
            {"noise", 0}, {"+4", 4}, {"gate", rec_watch_scan_threshold()},
            {"+25", 25}, {"+40", 40}
        };
        int x = r.x;
        for (unsigned i = 0; i < sizeof(KEY)/sizeof(KEY[0]); i++) {
            const int w = (int)strlen(KEY[i].t) + 2;
            if (x + w >= r.x + r.w) break;
            tui_put_char(sf, r, x, r.y + r.h - 3, LS_TUI_BLOCK_FULL,
                         TUI_ATTR(ls_scan_hue(KEY[i].d) | TUI_BRIGHT, TUI_BLACK));
            tui_put_str(sf, r, x + 1, r.y + r.h - 3, KEY[i].t, LS_ATTR_DIM);
            x += w;
        }
    }
}

/* Defined with the pages. */
static void go_read(void);
static void scan_result_list(void);
static bool band_catch;
/* Set when this screen asked the sweep to stop. A sweep that ends without
   being asked, with ON DETECTION LISTEN set and the receiver tuned to the
   last hit, is the runtime's hand-off, and READ follows it. */
static bool scan_stop_asked;
static void sweep_stop(void) { scan_stop_asked=true; rec_watch_scan_stop(); }

/* LISTEN HERE: from "something is there" to "listen to it", in one press.
 *
 * A Flipper's analyser hands its frequency to Read; this hands it to READ:
 * tune READ's receiver to it, start WATCH, and go there - with the dial
 * spinning to the new figures, so the change is seen, not inferred. Whatever
 * held the radio (a sweep, CATCH, WATCH on another frequency) is let go
 * first, because asking the operator to stop it by hand is the step this
 * replaces. A sweep lets go asynchronously; listen_pending carries the
 * frequency across until it has. */
static const char *listen_from = "the analyzer";
static bool tune_only_pending;
static void tune_here(uint32_t hz)
{
    if(!rec_set_freq(hz)) {
        LS_SNPUTS(t_scr_subghz_frequency_refused_by_selected, feedback, sizeof(feedback), "Frequency refused by selected receiver");
        return;
    }
    source_frequency[rec_watch_source()]=hz;
    snprintf(feedback,sizeof(feedback),"Tuned to %.4f MHz",hz/1e6);
}
static void handoff_here(uint32_t hz,bool listen)
{
    if (!hz) return;
    if (band_catch || ls_catch_running()) { ls_catch_stop(); band_catch = false; catch_return_watch=false; }
    if (rec_watch_learn_busy()) { snprintf(feedback, sizeof(feedback), "Stop LEARN first (L)"); return; }
    if (rec_mine) { snprintf(feedback, sizeof(feedback), "Stop RECORD first (D)"); return; }
    sweep_hits = false;
    if(!listen) {
        if(rec_watch_enabled() && !watch_set(false))return;
        if(rec_watch_scan_busy()) {
            sweep_stop();
            listen_pending=hz;
            tune_only_pending=true;
        } else tune_here(hz);
        return;
    }
    tune_only_pending=false;
    if (rec_watch_scan_busy()) {
        /* The runtime starts WATCH itself when READ's radio is the one that
           swept; listen_pending starts it for any other. */
        if (!rec_watch_scan_catch(hz)) {
            LS_SNPUTS(t_scr_subghz_capture_frequency_refused_by, feedback, sizeof(feedback), "Capture frequency refused by selected receiver");
            return;
        }
        source_frequency[rec_watch_source()] = hz;
        listen_pending = hz;
        scan_stop_asked = true;
    } else if (rec_watch_enabled() && rec_get_freq()!=hz && rec_watch_source()==REC_SOURCE_SX1262) {
        if(!retune_watch(hz)) {
            snprintf(feedback,sizeof(feedback),"Receiver busy or frequency outside range");
            return;
        }
    } else {
        if (rec_watch_enabled() && rec_get_freq() != hz && !watch_set(false)) {
            snprintf(feedback,sizeof(feedback),"Receiver busy or frequency outside range");
            return;
        }
        if (rec_get_freq() != hz && !rec_set_freq(hz)) {
            LS_SNPUTS(t_scr_subghz_frequency_refused_by_selected, feedback, sizeof(feedback), "Frequency refused by selected receiver");
            return;
        }
        source_frequency[rec_watch_source()] = hz;
        if (!rec_watch_enabled() && !watch_set(true)) {
            /* Still READ: the frequency is set, and READ is where WATCH is
               retried from. */
            const char *why = rec_watch_error();
            go_read();
            ls_fresh_bump(&handoff);
            snprintf(feedback, sizeof(feedback), "Tuned to %.4f MHz; %s", hz / 1e6,
                     why && *why ? why : "receiver would not start");
            return;
        }
    }
    go_read();
    ls_fresh_bump(&handoff);
    snprintf(feedback, sizeof(feedback), "Listening on %.4f MHz, from %s", hz / 1e6, listen_from);
}
static void listen_here(uint32_t hz) { handoff_here(hz,true); }

/* ZOOM IN: look closer, a narrow sweep centred on it, where nearly every
   burst lands. Asked mid-sweep, the running one is stopped and this one
   starts when it has let go, as BAND PICK does - zoom_next carries it. */
static uint32_t zoom_next;
static void zoom_start(uint32_t hz)
{
    if (rec_watch_scan_busy()) {
        sweep_stop();
        zoom_next = hz;
        snprintf(feedback, sizeof(feedback), "Zooming in on %.4f MHz...", hz / 1e6);
        return;
    }
    zoom_next = 0;
    const uint32_t half = 150000u;
    if (rec_watch_request_scan(hz > half ? hz - half : hz, hz + half, 0, 8)) {
        scan_stop_asked = false;
        scan_mine = true;
        LS_SNPRINTF(t_scr_subghz_sweeping_4f_mhz_150, feedback, sizeof(feedback), "Sweeping %.4f MHz +/-150 kHz", hz / 1e6);
    } else snprintf(feedback, sizeof(feedback), "The receiver would not start a sweep");
    sweep_hits = false;
}

static void detection_done(int index)
{
    if (index < 0 || index >= menu_n || !det_selected_hz) return;
    const uint32_t hz = det_selected_hz;
    switch (menu_id[index]) {
    case 'C':
        listen_here(hz);
        break;
    case 'E':
        ls_catch_save_selected();
        break;
    case 'A':
        if (!ls_action_capture_signal(hz))
            snprintf(feedback, sizeof(feedback), "DISSECT is unavailable");
        break;
    case 'T':
        handoff_here(hz,false);
        break;
    case 'N':
        zoom_start(hz);
        break;
    case 'F':
        ls_freqs_offer(hz, ls_freq_mode_name(LS_FM_UNKNOWN), NULL, "subghz", feedback, sizeof(feedback));
        break;
    default: break;
    }
}
/* One menu for anything BAND points at - a detection in the list, a column
   of the chart, a burst CATCH spotted - with LISTEN HERE first, because
   listening is what finding it was for. */
typedef enum { BAND_DETECTION, BAND_PEAK, BAND_BURST } band_kind_t;
static void band_menu_open(band_kind_t kind, uint32_t hz, const char *about)
{
    char title[40];
    snprintf(title, sizeof(title), "%s %.4f MHz",
             kind == BAND_PEAK ? "PEAK" : kind == BAND_BURST ? "BURST" : "DETECTION", hz / 1e6);
    det_selected_hz = hz;
    menu_n = 0;
    ls_picker_open(title, detection_done);
    /* Listening is what turns a detection into something that can be
       looked at, replayed or sent: a sweep only knows that energy was
       there. */
    menu_add('C', "LISTEN HERE", "Tune READ to it, start WATCH");
    menu_add('A', "CAPTURE", "DISSECT");
    menu_add('F', "SAVE TO FREQS", "Keep it in FREQS, mine.csv");
    if (kind == BAND_BURST) {
        menu_add('E', "SAVE RAW", "This burst's samples to the card");
        return;
    }
    menu_add('T', "TUNE HERE", about && about[0] ? about : "Point the receiver at it");
    menu_add('N', "ZOOM IN", LS_TEXT(t_scr_subghz_sweep_150_khz_around, "Sweep +/-150 kHz around it"));
}
static void detection_open(uint32_t hz)
{
    static EXT_RAM_BSS_ATTR rec_scan_bin_t bins[REC_SCAN_BINS];
    int n = rec_watch_scan_result(bins, REC_SCAN_BINS);
    const rec_scan_bin_t *b = NULL;
    for (int i = 0; i < n; i++) if (bins[i].hz == hz) b = &bins[i];
    char seen[40];
    if (b) LS_SNPRINTF(t_scr_subghz_0f_dbm_peak_seen, seen, sizeof(seen), "%.0f dBm peak, seen %lu times", (double)b->dbm, (unsigned long)b->seen);
    else seen[0] = 0;
    band_menu_open(BAND_DETECTION, hz, seen);
}
/* A column of the live chart: the peak, or any other that caught the eye. */
static void peak_open(int column)
{
    if (column < 0 || column >= chart_n) return;
    char about[40];
    snprintf(about, sizeof(about), "%.0f dBm in this sweep", (double)chart_dbm[column]);
        swept_unit(about);
    band_menu_open(BAND_PEAK, chart_hz[column], about);
}
/* The loudest column right now, for ENTER on a chart with no detections. */
static int peak_column(void)
{
    int best = -1;
    for (int i = 0; i < chart_n; i++)
        if (best < 0 || chart_dbm[i] > chart_dbm[best]) best = i;
    return best;
}

/* The sweep's bins for the two handlers below: 1.3 KB is too much of the UI
   task's stack, and only that task comes here. */
static EXT_RAM_BSS_ATTR rec_scan_bin_t scan_bins[REC_SCAN_BINS];
static void scan_result_done(int index)
{
    rec_scan_bin_t *const bins=scan_bins;
    const int n=rec_watch_scan_result(bins,REC_SCAN_BINS);
    if(index<0 || index>=n)return;
    if(rec_watch_enabled()){snprintf(feedback,sizeof(feedback),"Stop WATCH first (W)");return;}
    if(!rec_set_freq(bins[index].hz)) {
        LS_SNPUTS(t_scr_subghz_frequency_refused_by_selected, feedback, sizeof(feedback), "Frequency refused by selected receiver");return;
    }
    source_frequency[rec_watch_source()]=bins[index].hz;
    LS_SNPRINTF(t_scr_subghz_tuned_to_4f_mhz, feedback,sizeof(feedback),"Tuned to %.4f MHz (%.0f dBm)",
             bins[index].hz/1e6,(double)bins[index].dbm);
}
static void scan_results_open(void)
{
    rec_scan_bin_t *const bins=scan_bins;
    const int n=rec_watch_scan_result(bins,REC_SCAN_BINS);
    ls_picker_open("SCAN RESULTS",scan_result_done);
    ls_picker_empty_reason(LS_TEXT(t_scr_subghz_no_sweep_yet_run, "No sweep yet - run SCAN first"));
    for(int i=0;i<n && i<12;i++) {
        char label[24],detail[20];
        snprintf(label,sizeof(label),"%.4f MHz",bins[i].hz/1e6);
        /* Against the floor, not as an absolute: -95 dBm means nothing on
           its own and everything when the rest of the band is at -120. */
        snprintf(detail,sizeof(detail),"%.0f dBm  +%.0f",
                 (double)bins[i].dbm,(double)(bins[i].dbm-bins[i].floor));
        ls_picker_add(label,detail);
    }
}
/* Where SCAN can point. `bins` is the capture probability as much as the
   resolution - see rec_watch_request_scan. A wide sweep is for finding
   something and can afford to miss bursts; the narrow one is for watching a
   transmitter already found, and must not. The first six are every radio's;
   the rest are only offered to a part that sweeps there (the LR2021), and
   the radio is asked, not assumed. */
static const struct { const char *name,*detail; uint32_t lo,hi; int bins; } SCAN_AT[]={
    {"Watch this frequency","+/-150 kHz, every burst",0,0,8},
    {"Hunt around here","+/- 1 MHz",0,1,32},
    {"433 MHz","433.05 - 434.79",433050000u,434790000u,32},
    {"868 MHz","862 - 870",862000000u,870000000u,32},
    {"915 MHz","902 - 928",902000000u,928000000u,32},
    {"VHF","150 - 170",150000000u,170000000u,32},
    {"315 MHz","310 - 320",310000000u,320000000u,32},
    {"Aviation","960 - 1100",960000000u,1100000000u,32},
    {"GPS L1","1570 - 1581",1570000000u,1581000000u,32},
    {"Iridium","1616 - 1626.5",1616000000u,1626500000u,32},
    {"2.4 GHz ISM","2400 - 2483.5",2400000000u,2483500000u,32},
};
#define SCAN_AT_N ((int)(sizeof(SCAN_AT)/sizeof(SCAN_AT[0])))
/* Picker row -> SCAN_AT entry, for the list as it was last opened. */
static EXT_RAM_BSS_ATTR int scan_at_row[SCAN_AT_N];
static int scan_at_rows;
/* A band picked while a sweep is still running: the running one is asked to
   stop, and this one starts when it has - BAND PICK is never "stop it
   first". -1 for none. */
static int scan_next=-1;
/* The band START sweeps: 433 MHz until another is picked, then that one. */
static int analyzer_band=2;
static void expert_save(void);
static void scan_limits(int index,uint32_t *min,uint32_t *max)
{
    uint32_t lo=SCAN_AT[index].lo,hi=SCAN_AT[index].hi;
    if(!lo && hi<=1) {
        const uint32_t f=rec_get_freq();
        /* Tight for the watch case, a megahertz either side to hunt. */
        const uint32_t half=hi?1000000u:150000u;
        lo=f>half?f-half:150000000u;
        hi=f+half;
    }
    *min=lo;*max=hi;
}
/* WATCH was let go for this sweep: it comes back if the sweep is refused. */
static bool scan_took_watch;
static int64_t scan_wait_until;
static void scan_start(int index)
{
    iq_view_stop();
    if(index<0 || index>=SCAN_AT_N)return;
    if(rec_watch_scan_busy()) {
        sweep_stop();
        scan_next=index;
        snprintf(feedback,sizeof(feedback),"Changing to %s...",SCAN_AT[index].name);
        return;
    }
    if(rec_watch_enabled()) {
        if(!watch_release()) {snprintf(feedback,sizeof(feedback),"Could not stop WATCH to scan");return;}
        scan_took_watch=true;
        scan_wait_until=esp_timer_get_time()+6000000;
    }
    if(rec_watch_stopping()) {
        /* The frame tick starts the sweep once the receiver is down. */
        if(!scan_wait_until)scan_wait_until=esp_timer_get_time()+6000000;
        if(esp_timer_get_time()<scan_wait_until) {
            scan_next=index;
            snprintf(feedback,sizeof(feedback),"Stopping WATCH...");
            return;
        }
        scan_next=-1;scan_wait_until=0;
        snprintf(feedback,sizeof(feedback),"Radio busy - press SCAN again");
        if(scan_took_watch && !rec_watch_enabled())watch_set(true);
        scan_took_watch=false;
        return;
    }
    /* The first page opened after a start is still reading the card. The frame
       tick starts the sweep when that is done. */
    if(!rec_watch_start()) {
        scan_next=index;
        snprintf(feedback,sizeof(feedback),"Reading the card, then sweeping %s...",SCAN_AT[index].name);
        return;
    }
    scan_next=-1;
    scan_wait_until=0;
    iq_live=false;
    if(analyzer_band!=index){analyzer_band=index;expert_save();}
    uint32_t lo,hi;
    scan_limits(index,&lo,&hi);
    const int bins=SCAN_AT[index].bins;
    /* Ten seconds, because a transmitter that only speaks when somebody
       presses a button is absent from any shorter look. */
    /* 0 seconds: keep sweeping until it is stopped. Nothing is written down
       until a bin actually crosses the threshold, so leaving it running
       costs nothing but the radio. */
    /* The sweep and WATCH want the same radio, and CATCH the LoRa chip as
       well, so picking a band lets go of whichever was running - the band
       was the answer to "stop it?". */
    const bool was_watching=scan_took_watch;
    scan_took_watch=false;
    if(band_catch || ls_catch_running()){ls_catch_stop();}
    band_catch=false;
    /* WATCH is the usual reason and the only one the operator can act on,
       but it is not the only one - the receiver can simply refuse. Saying
       "stop WATCH" to somebody who is not watching sends them looking for a
       button that is already off. */
    if(!rec_watch_request_scan(lo,hi,0,bins)) {
        snprintf(feedback,sizeof(feedback),"%s",
                 rec_watch_enabled()?"Stop WATCH before scanning":
                                     "The receiver would not start a sweep");
        /* Nothing took the radio, so give WATCH back what it had. */
        if(was_watching && !rec_watch_enabled())watch_set(true);
    } else {
        /* A new sweep opens on the band, not on what the last one found. */
        sweep_hits=false;det_sel=0;det_free=false;band_mark_hz=0;scan_stop_asked=false;
        scan_mine=true;
        /* Short enough for the portrait line: SCAN already reads STOP. */
        LS_SNPRINTF(fmt_scr_subghz_sweeping_mhz_bins, feedback,sizeof(feedback),"Sweeping %.3f-%.3f MHz, %d bins",
                 lo/1e6,hi/1e6,bins);
        if(was_watching)snprintf(feedback+strlen(feedback),sizeof(feedback)-strlen(feedback),", WATCH off");
    }
}
static void scan_range_done(int index)
{
    if(index<0 || index>=scan_at_rows)return;
    scan_start(scan_at_row[index]);
}
static void scan_open(void)
{
    const uint32_t caps=ls_lora_caps();
    ls_picker_open("SCAN WHERE",scan_range_done);
    scan_at_rows=0;
    for(int i=0;i<SCAN_AT_N;i++) {
        if(i>=6 && (!(caps&LS_LORA_CAP_RX_WIDE) ||
                    !ls_lora_rx_range_ok(caps,SCAN_AT[i].lo,SCAN_AT[i].hi)))continue;
        scan_at_row[scan_at_rows++]=i;
        ls_picker_add(SCAN_AT[i].name,SCAN_AT[i].detail);
    }
}

/* LEARN, in place.
 *
 * It had a page with LISTEN on it, then a WHAT IT HEARD list, then APPLY -
 * three stops to get from "I don't know how this talks" to a receiver set
 * up to hear it, and WATCH had to be stopped by hand before the first and
 * started again after the last. Now it is one press on READ: WATCH steps
 * aside, the banner counts down and says to press the remote, and when the
 * measurement ends what it found is applied and WATCH comes back.
 *
 * Applying without asking is safe only because it can be taken back: the
 * setup it replaced is kept, and Z (or the feedback line, or OPTIONS) puts
 * it back. */
static bool learn_undo_ok;
static rec_fsk_mod_t learn_undo_fsk;
static bool learn_undo_lr;
static ls_fresh_t learned_flash;
static tui_rect feedback_hit;
static bool feedback_undo;      /* the feedback line is LEARN's result */

static void learn_toggle(void)
{
    if(rec_watch_learn_busy()) {
        rec_watch_scan_stop();
        snprintf(feedback,sizeof(feedback),"Stopping LEARN...");
        return;
    }
    if(!s.ready) {
        snprintf(feedback,sizeof(feedback),"%s","Still loading capture history from the card");
        return;
    }
    const bool was_watching=rec_watch_enabled();
    if(was_watching && !watch_set(false)) {
        snprintf(feedback,sizeof(feedback),"Could not pause WATCH to learn");
        return;
    }
    /* Thirty seconds: a quarter measuring the tone separation, the rest
       trying seven bit rates. Every one of them needs the transmitter to be
       transmitting, so the instruction matters as much as the button. */
    if(!rec_watch_request_learn(LEARN_SECONDS)) {
        if(was_watching)watch_set(true);
        LS_SNPUTS(t_scr_subghz_learn_refused_radio_busy, feedback, sizeof(feedback), "LEARN refused - the radio is busy");
        return;
    }
    learn_mine=true;learn_resume=was_watching;
    learn_since=esp_timer_get_time();
    feedback_undo=false;
    feedback[0]=0;
}

/* The job ended. What it found goes straight into the receive settings,
   with the old ones kept for Z; a learn that found nothing says so and
   changes nothing. Either way WATCH comes back if LEARN took it. */
static void learn_finish(const char *result)
{
    const bool resume=learn_resume;
    learn_mine=false;learn_resume=false;learn_since=0;
    rec_learn_t r;
    if(rec_watch_learn_result(&r)) {
        rec_fsk_mod_t before;rec_watch_fsk_get(&before);
        const bool lr_before=rec_watch_lr_fsk();
        if(rec_watch_learn_apply()) {
            /* The LR2021 reads OOK off its I/Q until told otherwise; what
               LEARN measured is for its FSK packet receiver. */
            if(lr_wf_available()){rec_watch_set_lr_fsk(true);if(lr_wf_sx())(void)rec_watch_set_lr_raw(false);}
            learn_undo_fsk=before;learn_undo_lr=lr_before;learn_undo_ok=true;
            /* With its confidence: a number offered without one gets
               treated as fact. The rest of what it measured is in the
               list legend (I). */
            rec_fsk_mod_t now;rec_watch_fsk_get(&now);
            LS_SNPRINTF(t_scr_subghz_learned_lu_bd_1fk_undo, feedback,sizeof(feedback),"Learned %lu bd %.1fk %08lX %u%%  Z undo",
                     (unsigned long)now.bitrate,now.deviation_hz/1000.0,(unsigned long)now.sync_word,
                     (unsigned)r.confidence);
            feedback_undo=true;
            ls_fresh_bump(&learned_flash);
        } else LS_SNPUTS(t_scr_subghz_learned_but_the_radio, feedback, sizeof(feedback), "Learned, but the radio refused the settings");
    } else {
        snprintf(feedback,sizeof(feedback),"%s",result && result[0]?result:"LEARN heard nothing it could use");
        feedback_undo=false;
    }
    if(resume && !rec_watch_enabled())watch_set(true);
}

/* Put back the setup LEARN replaced. */
static void learn_undo(void)
{
    if(!learn_undo_ok){snprintf(feedback,sizeof(feedback),"Nothing learned to undo");return;}
    if(rec_watch_learn_busy()){snprintf(feedback,sizeof(feedback),"Stop LEARN first (L)");return;}
    const bool was_watching=rec_watch_enabled();
    if(was_watching)watch_set(false);
    const bool ok=rec_watch_fsk_set(&learn_undo_fsk);
    if(ok && lr_wf_available())rec_watch_set_lr_fsk(learn_undo_lr);
    if(was_watching)watch_set(true);
    feedback_undo=false;
    if(!ok){snprintf(feedback,sizeof(feedback),"The radio refused the old settings");return;}
    learn_undo_ok=false;
    LS_SNPRINTF(t_scr_subghz_back_to_lu_bd, feedback,sizeof(feedback),"Back to %lu bd %.0fk sync %08lX",
             (unsigned long)learn_undo_fsk.bitrate,learn_undo_fsk.deviation_hz/1000.0,
             (unsigned long)learn_undo_fsk.sync_word);
    ls_fresh_bump(&learned_flash);
}
/* Pick from a list rather than cycle.

   Cycling meant pressing a menu item five times to see five options and
   remembering which you had passed. Style and colour are also separate
   questions - ASCII versus bars is about legibility, the palette is about
   what the numbers mean - so they get separate lists rather than one
   combined setting that hides both. */
static void style_done(int index)
{
    if (index < 0 || index >= SCAN_GRAINS) return;
    ls_scan_grain = index;
    settings_set_subghz_style(index == SCAN_GRAIN_WATERFALL ? SCAN_GRAIN_WATERFALL_STORED :
                              index == SCAN_GRAIN_LIVE_IQ ? SCAN_GRAIN_LIVE_IQ_STORED : index);
    if (index != SCAN_GRAIN_LIVE_IQ) iq_live = false;
    snprintf(feedback, sizeof(feedback), "Chart: %s", SCAN_GRAIN_NAME[index]);
}
static void style_open(void)
{
    const char *const WHY[SCAN_GRAINS] = {
        "Eighth-height, smoothest tops",
        "Text ramp, no glyphs needed",
        "A row a pass, colour by dB over the floor",
        lr_wf_sx() ? "SX1262: 125 kHz around READ, live" : "LR2021 only: 125 kHz around READ, live"
    };
    ls_picker_open("ANALYZER CHART", style_done);
    for (int i = 0; i < SCAN_GRAINS; i++)
        ls_picker_add(SCAN_GRAIN_NAME[i],
                      i == ls_scan_grain ? "in use" : WHY[i]);
}
static void colour_done(int index)
{
    if (index < 0 || index >= SCAN_LOOKS) return;
    ls_scan_palette = index;
    settings_set_subghz_colour(index);
    snprintf(feedback, sizeof(feedback), "Colour: %s", SCAN_LOOK_NAME[index]);
}
static void colour_open(void)
{
    static const char *const WHY[SCAN_LOOKS] = {
        "Five steps, dB over floor",
        "Blue to white, wide range",
        "Calm, readable outdoors",
        "One green, intensity only",
        "Magenta to cyan, loud"
    };
    ls_picker_open("SPECTRUM COLOUR", colour_done);
    for (int i = 0; i < SCAN_LOOKS; i++)
        ls_picker_add(SCAN_LOOK_NAME[i],
                      i == ls_scan_palette ? "in use" : WHY[i]);
}

/* The third is LISTEN HERE done for you on the first hit: the sweep stops,
   READ is tuned to it and WATCH starts, and the screen follows to READ.
   BAND shows it ARMED while a sweep runs with it set, because a sweep that
   is going to stop by itself should say so before it does. */
static const char *const ON_HIT_NAME[]={"NOTHING","BUZZ","BUZZ + LISTEN"};
static void on_hit_done(int index)
{
    if(index<0 || index>2)return;
    rec_watch_scan_on_hit((rec_scan_on_hit_t)index);
    snprintf(feedback,sizeof(feedback),"On detect: %s",ON_HIT_NAME[index]);
}
static void on_hit_open(void)
{
    const int now=(int)rec_watch_scan_on_hit_get();
    static const char *const WHY[]={
        "Just add it to the list",
        "Vibrate, and DM if ALERTS is on",
        "Vibrate, then LISTEN HERE on READ"
    };
    ls_picker_open("ON DETECTION",on_hit_done);
    for(int i=0;i<3;i++)
        ls_picker_add(ON_HIT_NAME[i],i==now?"in use":WHY[i]);
}

/* The bounds are the runtime's own, checked here so a refusal can say what
   was wrong instead of silently clamping a typed number to something else. */
static void scan_threshold_set(double db)
{
    if(!isfinite(db) || db<REC_SCAN_DETECT_MIN || db>REC_SCAN_DETECT_MAX) {
        LS_SNPRINTF(t_scr_subghz_enter_0f_0f_db, feedback,sizeof(feedback),"Enter %.0f-%.0f dB over the floor",
                 (double)REC_SCAN_DETECT_MIN,(double)REC_SCAN_DETECT_MAX);
        return;
    }
    rec_watch_scan_set_threshold((float)db);
    LS_SNPRINTF(t_scr_subghz_detect_above_0f_db, feedback,sizeof(feedback),"Detect above %.0f dB over the floor",
             (double)rec_watch_scan_threshold());
}
/* Which receiver is listening: the RADIO list every app shows, with the
   three capture sources ready when they are fitted and every other radio
   saying why it cannot. Choosing the LoRa chip takes the mesh down while
   WATCH runs; the banner says so. REC's RADIO comes here for the same three,
   so each keeps its own frequency whichever list chose it. */
bool ls_scr_subghz_choose_source(ls_rsel_radio_t radio)
{
    const rec_source_t want=rec_source_of_radio(radio);
    const rec_source_t now=rec_watch_source();
    if(want>=REC_SOURCE_COUNT)return false;
    if(radio==source_radio()){tune_radio=LS_RSEL_NONE;ls_rsel_set(LS_RSEL_SUBGHZ_READ,radio);return true;}
    if(rec_watch_scan_busy() || rec_watch_learn_busy() || rec_mine || rec_watch_replay_status(NULL,0)) {
        LS_SNPRINTF(t_scr_subghz_stop_s_before_changing, feedback,sizeof(feedback),"Stop %s before changing source",
            rec_watch_scan_busy()?"SCAN":rec_watch_learn_busy()?"LEARN":rec_mine?"RECORD":"replay");
        return false;
    }
    if(!watch_change_begin())return false;
    raw_monitor_stop();
    source_frequency[now]=rec_get_freq();
    rec_disarm_only();
    if(rec_watch_select_source(want)) {
        tune_radio=LS_RSEL_NONE;
        ls_rsel_set(LS_RSEL_SUBGHZ_READ,radio);
        if(!rec_set_freq(source_frequency[want]))rec_set_freq(433920000u);
        if(want!=REC_SOURCE_RTL)ls_radio_borrow_leave(LS_BORROW_READ);
        if(!watch_change_end(true))return false;
        LS_SNPRINTF(t_scr_subghz_s_selected_watch_starts, feedback,sizeof(feedback),"%s selected; WATCH starts capture",source_name());
        return true;
    }
    watch_change_end(false);
    snprintf(feedback,sizeof(feedback),"%s would not start",ls_rsel_name(radio));
    return false;
}
static void source_done(ls_rsel_radio_t radio) { (void)ls_scr_subghz_choose_source(radio); }
uint32_t ls_scr_subghz_raw_hz(void);
static void source_open(void) { ls_rsel_open_current(LS_RSEL_SUBGHZ_READ,source_radio(),source_done,ls_scr_subghz_raw_hz()); }

/* BAND's radio. Only the LoRa chip sweeps there, so the list is there to
   say so for the rest; choosing it changes nothing. */
static void tune_menu_done(int index)
{
    if(index<0 || index>=menu_n)return;
    const char id=menu_id[index];
    if(id=='T'){ls_numpad_open("WATCH FREQUENCY","MHz",rec_get_freq()/1e6,tune);return;}
    if(id=='V'){scan_result_list();return;}
    if(id>='0' && id<'0'+(int)(sizeof(bands)/sizeof(bands[0])))tune(bands[id-'0']);
}
static void tune_open(void)
{
    menu_n=0;
    ls_picker_open("TUNE",tune_menu_done);
    for(int j=0;j<(int)(sizeof(bands)/sizeof(bands[0]));j++) {
        char label[32];snprintf(label,sizeof(label),"%.4f MHz",bands[j]);
        /* What is there, not what the receiver can do with it - the old
           "OOK only; no FSK" was a statement about the CC1101 printed
           underneath every frequency whatever was listening. */
        static const char *const WHAT[]={
            "Car keys, garage doors (US)","Remotes, sensors (EU and most)",
            "Alarms, sensors (EU)","ISM (US)","VHF business","VHF business"};
        menu_add((char)('0'+j),label,WHAT[j]);
    }
    menu_add('T',"CUSTOM...","Type a frequency, 24 - 1766 MHz");
    if(rec_watch_scan_result(NULL,0)>0)menu_add('V',"FROM THE LAST SWEEP",NULL);
}

/* A MENU, AND ONE JOB A PAGE.

   This screen has been five buttons and a MORE menu, then six tabs, then
   three places with eight keys on the first of them. Every one of those put
   the whole instrument in front of somebody who wanted to copy a remote.
   It is a Flipper's Sub-GHz app now: a menu of large items, and behind each
   a page with one primary key - START, RECORD - the frequency as a line to
   tap, and what was heard. A capture opens to SEND and SAVE. Everything
   else an expert reaches for - the radio, the power, LEARN, the detection
   threshold, the chart - is on SETTINGS, with defaults a novice never has
   to visit.

   A page owns what it starts: leaving READ stops listening, leaving RECORD
   RAW disarms, leaving the analyzer stops the sweep, and leaving the app
   stops whichever was running. See docs/apps/SUBGHZ.md. */
typedef enum {
    PG_MENU,       /* the places, as large items                          */
    PG_READ,       /* listen on one frequency, decode what is known       */
    PG_RAW,        /* RECORD RAW: keep one burst as a .sub                */
    PG_SAVED,      /* what was caught, and the library of .sub files      */
    PG_BAND,       /* FREQUENCY ANALYZER: the sweep, and CATCH            */
    PG_DETAIL,     /* one capture: SEND, SAVE, MORE                       */
    PG_PLAYER,     /* one file: SEND, RENAME, DELETE                      */
    PG_RECORD,     /* REC's level meter and trigger, full size - expert   */
    PG_REMOTES,    /* the remotes somebody put together                   */
    PG_REMOTE,     /* one of them: its keys, and EDIT                     */
    PG_IMPORT,     /* a folder or a .zip on the card, into SAVED          */
} sg_page_t;
static sg_page_t page;
/* The pages that listen to the level while nothing else has the radio: RECORD
   RAW, and a square face's home, which draws it. */
static bool monitors(sg_page_t p) { return p==PG_RAW || (p==PG_MENU && ls_tui_is_square()); }
/* Where a capture or a file was opened from, which is where BACK returns. */
static sg_page_t detail_from=PG_READ;
static int card_return=-1;
static char hint_text[96];
/* What each button on the page does, set while drawing, so a tap and ENTER
   on a focused button act on what was on the screen. The top row is slot 0;
   a portrait pane puts the primary key along the bottom, in slot 1. */
static char bar_keys[8];
static int bar_n;
static char low_key;
static bool bar_hidden;         /* no keys on the glass: the keyboard has them */
/* The page's keys as letters, for where they are not drawn as a bar. */
static void bar_letters(const ls_btn_t *row,int n,const ls_btn_t *primary)
{
    bar_n=n<(int)sizeof(bar_keys)?n:(int)sizeof(bar_keys);
    for(int i=0;i<bar_n;i++)bar_keys[i]=row[i].key;
    low_key=primary?primary->key:0;
}
/* A square face's keys along the bottom; every key is on the bottom sheet. */
static tui_rect thumb_hit[4];
static char thumb_key[4];
/* And keys inside a page: the one that mends a page with nothing to show, and
   on the home the radio and the frequency. */
static tui_rect mid_hit[4];
static char mid_char[4];
/* What the last frame offered, for the bench: controls that are not BACK,
   and the menu's items. */
static int controls_drawn;

static void go(sg_page_t p);
static sg_page_t page_parent(sg_page_t p);
static int menu_sel;
/* The menu's cursor shows once a key has moved it; a finger needs none. */
static bool menu_cursor;
static void expert_load(void);
static bool iq_can(void);
static uint32_t newest_capture(void);
static int capture_index(uint32_t id);
/* When this boot last stored a capture. The count of bursts heard goes up
   before the archive has the new one, so a card opens on a newer time only. */
static uint64_t card_since;
static uint64_t newest_stamp(void)
{
    const int i=capture_index(newest_capture());
    return i>=0 && s.event[i].last_boot==s.boot_id?s.event[i].last_ms:0;
}
static void card_arm(void) { card_since=newest_stamp(); subghz_card_arm(&card,s.received); }
static void go_read(void)
{
    go(PG_READ);
    if (rec_watch_enabled() || listen_pending || retune_pending) card_arm();
}
static void scan_result_list(void) { go(PG_BAND);sweep_hits=true; }
static bool on_band(void) { return page == PG_BAND; }
/* A recording landed since SAVED was last opened: a mark on its item. */
static bool saved_new;
static ls_fresh_t recorded_flash;

/* REC hosts this screen and owns the radio list (it also records GPS and
   mesh metadata) and FILES. Standalone SUB-GHZ leaves both NULL. */
static void (*host_radio)(void);
static void (*host_files)(void);
void ls_scr_subghz_host(void (*radio)(void), void (*files)(void))
{ host_radio = radio; host_files = files; }

/* REC hosts this screen in the same module. Use the displayed raw tune,
   while a band sweep, decoded remote, or saved file has its own context. */
uint32_t ls_scr_subghz_raw_hz(void)
{
    if ((page != PG_RAW && page != PG_RECORD) || !can_record() || tx_busy() ||
        rec_watch_enabled() || rec_watch_iq_status(NULL, 0) || rec_watch_scan_busy() || rec_watch_learn_busy())
        return 0;
    return rec_get_freq();
}

/* The newest recordings, for RECORD RAW and its SEND. SAVED has the library. */
#define SAVED_FILES_MAX 48
/* freq_hz, mod and proto come from the file's own header (saved_header);
   hdr says it was read. mtime is the time the file is listed by (saved_when). */
typedef struct {
    char path[SGL_PATH]; char name[48]; uint32_t size; long mtime;
    uint32_t freq_hz; char mod[6]; char proto[24]; bool hdr;
} saved_file_t;
static EXT_RAM_BSS_ATTR saved_file_t saved_file[SAVED_FILES_MAX];
static int saved_files, saved_sel;
static tui_rect saved_list;
static int saved_first;

static bool is_sub(const char *name)
{
    const size_t n=strlen(name);
    return n>4 && (!strcmp(name+n-4,".sub") || !strcmp(name+n-4,".SUB"));
}
static int saved_cmp(const void *a,const void *b)
{
    const saved_file_t *x=a,*y=b;
    if(x->mtime!=y->mtime)return x->mtime<y->mtime?1:-1;
    return strcmp(y->path,x->path);
}
/* One list of files, filled by a scan: the screen's own (saved_file), or the
   one the background scan builds (saved_next) and the screen takes whole. */
typedef struct { saved_file_t *f; int n; bool truncated; } saved_list_t;
/* Folders are kept under here. */
#ifndef SUBGHZ_CARD
#define SUBGHZ_CARD "/sdcard"
#endif
#define SAVED_ROOT SUBGHZ_CARD "/subghz"
#define SGR_DIR SUBGHZ_CARD "/subghz_remote"
#ifdef _WIN32
#include <direct.h>
#define card_mkdir(p) _mkdir(p)
#else
#define card_mkdir(p) mkdir(p,0775)
#endif
static void saved_keep(saved_list_t *l,const saved_file_t *c)
{
    /* Full: the newest 48 across every folder, not the first 48 the card
       happens to return. Stopping at the first 48 hid a whole folder, and
       the file just copied on with it. */
    if(l->n<SAVED_FILES_MAX){l->f[l->n++]=*c;return;}
    l->truncated=true;
    int old=0;
    for(int i=1;i<l->n;i++)if(saved_cmp(&l->f[i],&l->f[old])>0)old=i;
    if(saved_cmp(c,&l->f[old])<0)l->f[old]=*c;
}
/* The time a file is listed, sorted and dated by: its name's, else the
   card's. Set once per scan, with no read of the file. */
static void saved_when(saved_file_t *c)
{
    uint32_t t;
    if(sgl_stamp(c->name,&t))c->mtime=(long)t;
}
/* A path that does not fit could not be opened again; skip it rather than
   list a name that leads nowhere. */
static bool saved_entry(saved_file_t *c,const char *dir,const char *name)
{
    if(name[0]=='.' || !is_sub(name))return false;
    const size_t dl=strlen(dir);
    if(dl+1+strlen(name)>=sizeof(c->path))return false;
    memcpy(c->path,dir,dl);c->path[dl]='/';
    strcpy(c->path+dl+1,name);
    snprintf(c->name,sizeof(c->name),"%.47s",name);
    return true;
}
#ifdef ESP_PLATFORM
/* The card in one f_readdir pass: each entry carries its size and date.
   stat() is a search of the whole folder per file, so the old walk cost
   n^2 directory reads - on the LR board's 71 recordings, 0.15 s to 3 s of
   the UI task every time SUB-GHZ opened (call_store.c walks the same way).
   The date is turned into a time_t as the VFS's own stat does, so a folder
   off the card (stat below) sorts against it. False: not on the card. */
static long saved_fat_mtime(WORD fdate,WORD ftime)
{
    struct tm tm={0};
    tm.tm_mday=fdate&0x1f;tm.tm_mon=((fdate>>5)&0xf)-1;tm.tm_year=(fdate>>9)+80;
    tm.tm_sec=(ftime&0x1f)*2;tm.tm_min=(ftime>>5)&0x3f;tm.tm_hour=(ftime>>11)&0x1f;
    tm.tm_isdst=-1;
    return (long)mktime(&tm);
}
static bool saved_scan_ff(saved_list_t *l,const char *dir)
{
    char base[sizeof(((saved_file_t *)0)->path)];
    if(!ls_sdcard_ff_path(dir,base,sizeof(base)))return false;
    FF_DIR d;
    FILINFO fi;
    if(f_opendir(&d,base)!=FR_OK)return true;   /* no folder: nothing in it */
    saved_file_t c;
    while(f_readdir(&d,&fi)==FR_OK && fi.fname[0]) {
        if((fi.fattrib&AM_DIR) || !saved_entry(&c,dir,fi.fname))continue;
        c.size=(uint32_t)fi.fsize;c.mtime=saved_fat_mtime(fi.fdate,fi.ftime);
        saved_when(&c);
        saved_keep(l,&c);
    }
    f_closedir(&d);
    return true;
}
#endif
static void saved_scan_dir(saved_list_t *l,const char *dir)
{
    if(!dir || !*dir)return;
#ifdef ESP_PLATFORM
    if(saved_scan_ff(l,dir))return;
#endif
    DIR *d=opendir(dir);
    if(!d)return;
    struct dirent *e;
    saved_file_t c;
    while((e=readdir(d))!=NULL) {
        struct stat st;
        if(!saved_entry(&c,dir,e->d_name))continue;
        if(stat(c.path,&st)==0){c.size=(uint32_t)st.st_size;c.mtime=(long)st.st_mtime;}
        else {c.size=0;c.mtime=0;}
        saved_when(&c);
        saved_keep(l,&c);
    }
    closedir(d);
}
/* LS-1247: a row says the frequency and kind first, and those are in the
   file's own header - so a renamed file and a Flipper's file read as well as
   LakeShark's own, where the name alone would not. Only the lines above the
   data are read, and at most 12 of them. */
static void saved_header(saved_file_t *f)
{
    f->freq_hz=0;f->mod[0]=0;f->proto[0]=0;
    FILE *in=fopen(f->path,"r");
    /* Not read (held open elsewhere, too many files open): hdr stays false
       and the next scan tries again, rather than remember "no frequency"
       until the file changes. */
    f->hdr=in!=NULL;
    if(!in)return;
    char line[96];
    for(int n=0;n<12 && fgets(line,sizeof(line),in);n++) {
        line[strcspn(line,"\r\n")]=0;
        if(!strncmp(line,"RAW_Data:",9) || !strncmp(line,"Samples:",8))break;
        if(!strncmp(line,"Frequency:",10))f->freq_hz=(uint32_t)strtoul(line+10,NULL,10);
        else if(!strncmp(line,"Preset:",7)) {
            if(strstr(line,"Ook"))snprintf(f->mod,sizeof(f->mod),"OOK");
            else if(strstr(line,"FSK"))snprintf(f->mod,sizeof(f->mod),"FSK");
        } else if(!strncmp(line,"Protocol:",9)) {
            const char *p=line+9;
            while(*p==' ')p++;
            snprintf(f->proto,sizeof(f->proto),"%.23s",p);
        }
    }
    fclose(in);
}
/* Each listed file's header, carried over from the list read before when the
   file is the same one (path, size and date) and its header was read there;
   otherwise read now, or - read false - left for the scan task. A reload
   after RENAME, DELETE or a recording opens one file or none, not 48 - the
   card is shared and a read can wait its turn for seconds. Returns how many
   were left unread. */
static int saved_headers(saved_list_t *l,const saved_file_t *known,int kn,bool read)
{
    int unread=0;
    for(int i=0;i<l->n;i++) {
        saved_file_t *f=&l->f[i];
        int k=0;
        while(k<kn && (!known[k].hdr || known[k].mtime!=f->mtime || known[k].size!=f->size ||
                       strcmp(known[k].path,f->path)))k++;
        if(k<kn) {
            f->freq_hz=known[k].freq_hz;
            memcpy(f->mod,known[k].mod,sizeof(f->mod));
            memcpy(f->proto,known[k].proto,sizeof(f->proto));
            f->hdr=true;
        } else if(read)saved_header(f);
        else {f->freq_hz=0;f->mod[0]=0;f->proto[0]=0;f->hdr=false;unread++;}
    }
    return unread;
}
/* Newest first, from where REC saves and where WATCH exports. */
static int saved_scan_all(saved_list_t *l,const saved_file_t *known,int kn,bool read)
{
    l->n=0;l->truncated=false;
    const char *rec=rec_dir();
    if(rec && strcmp(rec,SAVED_ROOT))saved_scan_dir(l,rec);
    saved_scan_dir(l,SAVED_ROOT);
    qsort(l->f,(size_t)l->n,sizeof(l->f[0]),saved_cmp);
    return saved_headers(l,known,kn,read);
}
/* Bumped whenever the screen's list is replaced, so a background scan that
   started before a rename, a delete or a new recording is not taken over
   the list read after it. */
static unsigned saved_gen;
/* The list as it was before a scan, for saved_headers to carry over from:
   one copy for the scan on this task and one for the scan task, so neither
   reads a copy the other is writing. */
static EXT_RAM_BSS_ATTR saved_file_t saved_known[SAVED_FILES_MAX],saved_next_known[SAVED_FILES_MAX];
static int saved_next_kn;
/* LS-1247: the UI task opens no file for its header. A reload here carries
   over what the last list knew and leaves the rest to the scan task
   (saved_owed, taken up in saved_poll) - before the first scan has landed
   that would be every file on the card. The host has no scan task and reads
   them in place. */
#ifdef ESP_PLATFORM
#define SAVED_UI_READS false
#else
#define SAVED_UI_READS true
#endif
static bool saved_owed;
/* Read the card now, on this task: for a key that acts on the list at once
   (SEND the newest recording, RENAME, DELETE, refresh). */
static void saved_reload(void)
{
    const int kn=saved_files;
    memcpy(saved_known,saved_file,(size_t)kn*sizeof(saved_file[0]));
    static EXT_RAM_BSS_ATTR saved_list_t l;
    l=(saved_list_t){.f=saved_file};
    saved_owed=saved_scan_all(&l,saved_known,kn,SAVED_UI_READS)>0;
    saved_files=l.n;
    saved_gen++;
}

/* Opening the app, SAVED or RECORD RAW only needs the list soon, not before
   the next frame. The card is shared - the field log, maps and the app
   store read it too - and FAT makes a reader wait its turn: a 4 ms folder
   took 1.5 s once, and the old scan ran on the UI task, so the app opened
   seconds late or not at all. The scan runs on its own task (PSRAM stack,
   as ls_globe's loader) and the screen takes the finished list in
   saved_poll() at the top of a frame. */
static EXT_RAM_BSS_ATTR saved_file_t saved_next[SAVED_FILES_MAX];
static saved_list_t saved_next_list={.f=saved_next};
static unsigned saved_next_gen;
static _Atomic int saved_next_state;   /* 0 idle, -1 scanning, 1 ready */
static bool saved_again;               /* asked again while one was scanning */
#ifdef ESP_PLATFORM
static void saved_scan_task(void *arg)
{
    (void)arg;
    saved_scan_all(&saved_next_list,saved_next_known,saved_next_kn,true);
    atomic_store(&saved_next_state,1);
    vTaskDeleteWithCaps(NULL);
}
/* Captures live on the card, or on internal flash (SPIFFS) when the board
   has no card. Reading internal flash turns the flash cache off, and IDF
   then asserts unless the running stack is in DRAM: a PSRAM stack here
   panicked every board without a card as SUB-GHZ opened. Card-only work
   keeps its stack in PSRAM; anything else takes a DRAM one. */
static bool sg_on_card(const char *path)
{
    return path && !strncmp(path,"/sdcard/",8);
}
static BaseType_t sg_file_task(TaskFunction_t fn,const char *name,bool card)
{
    if(card)return xTaskCreatePinnedToCoreWithCaps(fn,name,10240,NULL,2,NULL,tskNO_AFFINITY,
                                                   MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    return ls_flash_task_create(fn,name,6144,NULL,2,NULL,tskNO_AFFINITY);
}
#endif
#include "subghz_emblems.h"
#include "subghz_library.h"
static void saved_refresh(void)
{
    lib_touched();
    if(atomic_load(&saved_next_state)!=0){saved_again=true;return;}
#ifdef ESP_PLATFORM
    saved_next_gen=saved_gen;
    saved_next_kn=saved_files;
    memcpy(saved_next_known,saved_file,(size_t)saved_files*sizeof(saved_file[0]));
    atomic_store(&saved_next_state,-1);
    if(sg_file_task(saved_scan_task,"sg_files",sg_on_card(rec_dir()))==pdPASS)return;
    atomic_store(&saved_next_state,0);
#endif
    saved_reload();   /* the host, or no memory for the task: as before */
    saved_owed=false; /* no task to read them: the rows go without until the next refresh */
}
static int raw_sel;
/* Indexes into the list follow the file they pointed at, not the slot. */
static int saved_find(const char *path)
{
    for(int i=0;i<saved_files;i++)if(!strcmp(saved_file[i].path,path))return i;
    return -1;
}
static void saved_poll(void)
{
    /* Headers a reload on this task left unread: the scan task reads them. */
    if(saved_owed && atomic_load(&saved_next_state)==0){saved_owed=false;saved_refresh();}
    if(atomic_load(&saved_next_state)!=1)return;
    /* The player holds a file of this list open; its page keeps it. */
    if(page==PG_PLAYER)return;
    if(saved_next_gen==saved_gen) {
        char raw_path[sizeof(saved_file[0].path)]="";
        if(raw_sel>=0 && raw_sel<saved_files)snprintf(raw_path,sizeof(raw_path),"%s",saved_file[raw_sel].path);
        memcpy(saved_file,saved_next,(size_t)saved_next_list.n*sizeof(saved_file[0]));
        saved_files=saved_next_list.n;
        saved_gen++;
        int i;
        if(raw_path[0] && (i=saved_find(raw_path))>=0)raw_sel=i;
    }
    atomic_store(&saved_next_state,0);
    if(saved_again){saved_again=false;saved_refresh();}
}
/* One line of a list row: the left text, and the right text against the
   right edge. The left one is cut a space short of the right one, so a long
   name never covers a date or a size. */
static void put_lr(tui_surface *sf,tui_rect r,int y,const char *left,const char *right,uint8_t la,uint8_t ra)
{
    const int rn=right?(int)strlen(right):0;
    int lw=r.w;
    if(rn && rn+2<=r.w) {
        tui_put_str(sf,r,r.x+r.w-rn,y,right,ra);
        lw=r.w-rn-1;
    }
    tui_put_str(sf,tui_rect_make(r.x,r.y,lw,r.h),r.x,y,left,la);
}

static tui_rect signal_row(tui_surface *sf,tui_rect r,int y,const char *mod,bool picked)
{
    const uint8_t hue=!strcmp(mod,"OOK")?TUI_GREEN:!strcmp(mod,"2-FSK")?TUI_MAGENTA:TUI_BLUE;
    const char *glyph=!strcmp(mod,"OOK")?"_|-":!strcmp(mod,"2-FSK")?"~^~":"...";
    tui_put_char(sf,r,r.x,y,picked?'>':' ',signal_ink(TUI_CYAN));
    tui_put_str(sf,r,r.x+2,y,glyph,signal_ink(hue));
    const int x=signal_badge(sf,r,r.x+6,y,mod,hue);
    return tui_rect_make(x,r.y,r.x+r.w-x,r.h);
}

/* LS-1247: "the naming here is so annoying to read, it's all garbage and I
   can't tell what's what". A file row was its raw name over its folder and
   a byte count. Now line 1 is the frequency and what kind of recording it
   is, with the date on the right; line 2 is the file name, with the size.
   A file named by hand keeps that name on line 1. */
static void saved_date(const saved_file_t *f,char *out,size_t len)
{
    /* No date for a file written before the clock was set: FAT keeps 1980
       for it, and "Jan 1 12:00a" would be a date that never happened. */
    out[0]=0;
    struct tm tm;
    if(f->mtime>0 && ls_tz_local((time_t)f->mtime,&tm) && tm.tm_year+1900>=2020) {
        static const char mon[12][4]={"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
        char clock[8];
        ls_tz_clock_text(clock,sizeof(clock),tm.tm_hour,tm.tm_min,ls_tz_24h());
        snprintf(out,len,"%s %d %s",mon[tm.tm_mon%12],tm.tm_mday,clock);
    }
}

static void file_row(const saved_file_t *f,char *top,size_t tn,char *top_r,size_t trn,
                     char *low,size_t ln,char *low_r,size_t lrn)
{
    char stem[48];
    snprintf(stem,sizeof(stem),"%s",f->name);
    const size_t sl=strlen(stem);
    if(sl>4)stem[sl-4]=0;
    const bool iq=!strcmp(f->proto,"LR2021_IQ");
    /* A decoded file's protocol says more than its modulation. */
    const char *how=f->proto[0] && strcmp(f->proto,"RAW") && !iq?f->proto:f->mod;
    const char *gap=how[0]?" ":"";
    char kind[80];
    if(!strncmp(f->name,"lriq_",5))snprintf(kind,sizeof(kind),"I/Q");
    else if(!strncmp(f->name,"LS_",3))snprintf(kind,sizeof(kind),"SDR%s%s",gap,how);
    else if(!strncmp(f->name,"pattern-",8))snprintf(kind,sizeof(kind),"WATCH%s%s",gap,how);
    else if(iq)snprintf(kind,sizeof(kind),"I/Q  %s",stem);
    else if(how[0])snprintf(kind,sizeof(kind),"%s  %s",how,stem);
    else snprintf(kind,sizeof(kind),"%s",stem);
    if(f->freq_hz)snprintf(top,tn,"%.3f MHz  %s",f->freq_hz/1e6,kind);
    else snprintf(top,tn,"%s",kind);
    saved_date(f,top_r,trn);
    snprintf(low,ln,"%s",f->name);
    const uint32_t b=f->size;
    if(b<1024u)snprintf(low_r,lrn,"%lu B",(unsigned long)b);
    else if(b<10u*1024u)snprintf(low_r,lrn,"%.1f KB",b/1024.);
    else if(b<1024u*1024u)snprintf(low_r,lrn,"%lu KB",(unsigned long)(b/1024u));
    else if(b<10u*1024u*1024u)snprintf(low_r,lrn,"%.1f MB",b/1048576.);
    else snprintf(low_r,lrn,"%lu MB",(unsigned long)(b/1048576u));
}

/* A .sub from the card, into the player. The buffers are this screen's;
   the player keeps its own bounded preview. */
#define PLAYER_EDGES (LS_TX_UNLOCKED_BUILD ? 65536 : 8192)
static EXT_RAM_BSS_ATTR subghz_file_t player_sub;
static EXT_RAM_BSS_ATTR int32_t player_edges[PLAYER_EDGES];
static EXT_RAM_BSS_ATTR char player_line[SUBGHZ_FILE_LINE_BYTES];
static bool on_player(void) { return page==PG_PLAYER; }
static EXT_RAM_BSS_ATTR sgk_key_t player_key;    /* a key file's; its bits are 0 for a recording */
static bool load_player(const char *path)
{
    player_why[0]=0;
    if(!ls_rec_player_load(path,&player_sub,player_edges)) {
        if(ls_rec_player_busy()){snprintf(feedback,sizeof(feedback),"A replay is still sending");return false;}
        const char *key=player_key.proto[0]?sgk_refusal(&player_key):NULL;
        const char *why=subghz_tx_refusal(player_sub.freq_hz,0,(size_t)player_sub.edges_total,player_sub.span_us);
        if(key)snprintf(player_why,sizeof(player_why),"%s",key);
        else if(player_sub.invalid)snprintf(player_why,sizeof(player_why),"Malformed or oversized .sub data");
        else if(why)snprintf(player_why,sizeof(player_why),"Replay refused: %s",why);
        else if(!player_sub.filetype_ok || strcmp(player_sub.protocol,"RAW"))snprintf(player_why,sizeof(player_why),"Replay requires a RAW .sub file");
        else snprintf(player_why,sizeof(player_why),"Unsupported or incomplete modulation preset");
        /* Its page says what it is and why it stays there. */
        if(!player_sub.filetype_ok || !player_sub.freq_hz || !ls_rec_player_show(path,&player_sub,player_edges)) {
            snprintf(feedback,sizeof(feedback),"%s",player_why);
            return false;
        }
    }
    ls_rec_player_set_power(tx_step);
    return true;
}
/* Card identity is a capture ID or a full file path, independent of row order. */
static int capture_index(uint32_t id)
{
    for (int i=0;i<s.count;i++) if (s.event[i].id==id) return i;
    return -1;
}
static uint32_t newest_capture(void)
{
    const rec_watch_event_t *last=NULL;
    for (int i=0;i<s.count;i++) {
        const rec_watch_event_t *e=&s.event[i];
        if (!last || (e->last_boot==s.boot_id && last->last_boot!=s.boot_id) ||
            (e->last_boot==last->last_boot && e->last_ms>=last->last_ms)) last=e;
    }
    return last?last->id:0;
}
static void show_capture(uint32_t id,sg_page_t from)
{
    if (capture_index(id)<0) {
        snprintf(feedback,sizeof(feedback),"Capture is no longer in the archive");
        return;
    }
    air_tx_open=false;
    subghz_card_open(&card,id);
    pulse_selected=0;
    card_return=-1;
    pick_id=id;
    detail_from=from;
    go(PG_DETAIL);
}
static void capture_open(void)
{
    if (!s.count) {
        LS_SNPUTS(t_scr_subghz_nothing_captured_yet, feedback, sizeof(feedback), "Nothing captured yet");
        return;
    }
    show_capture(picked()->id,page==PG_SAVED?PG_SAVED:PG_READ);
}
static void file_show_loaded(const char *path,sg_page_t from)
{
    if (!load_player(path)) return;
    air_tx_open=false;
    subghz_card_open(&card,0);
    card_return=-1;
    detail_from=from;
    go(PG_PLAYER);
}

/* An I/Q recording has no edges of its own: its card shows the pulses in it.
   Runs where the file was read, never on the drawing task. */
static char player_iq_radio[16];
static void player_iq_pulses(const char *path)
{
    if(!subghz_file_is_iq(&player_sub))return;
    char dir[160],base[64];
    rec_sidecar_t sc;
    const char *slash=strrchr(path,'/');
    snprintf(player_iq_radio,sizeof(player_iq_radio),"--");
    if(slash) {
        snprintf(dir,sizeof(dir),"%.*s",(int)(slash-path),path);
        snprintf(base,sizeof(base),"%.*s",(int)strlen(slash+1)-4,slash+1);
        if(rec_sidecar_read(dir,base,&sc))snprintf(player_iq_radio,sizeof(player_iq_radio),"%s",sc.radio);
    }
    uint8_t *iq=heap_caps_malloc(REC_LR_IQ_BYTES,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    uint32_t hz;size_t bytes;
    if(iq && rec_lr_iq_load(path,&hz,iq,REC_LR_IQ_BYTES,&bytes))
        player_sub.edges=rec_lr_iq_pulses(iq,bytes,player_edges,PLAYER_EDGES);
    heap_caps_free(iq);
}
static bool player_read(const char *path)
{
    memset(&player_key,0,sizeof(player_key));
    if(!subghz_file_load(path,&player_sub,player_edges,PLAYER_EDGES,player_line,sizeof(player_line)))return false;
    if(!player_sub.edges_total && !player_sub.invalid && !subghz_file_is_iq(&player_sub))
        (void)sgk_load(path,&player_sub,&player_key,player_edges,PLAYER_EDGES,player_line,sizeof(player_line));
    player_iq_pulses(path);
    return true;
}
#ifdef ESP_PLATFORM
static atomic_int file_load_state;
static char file_load_path[SGL_PATH];
static sg_page_t file_load_from,file_load_page;
static void file_load_task(void *arg)
{
    (void)arg;
    const bool ok=player_read(file_load_path);
    atomic_store(&file_load_state,ok?1:2);
    vTaskDeleteWithCaps(NULL);
}
#endif

static void file_show(const char *path,sg_page_t from)
{
#ifdef ESP_PLATFORM
    if (atomic_load(&file_load_state)) return;
    snprintf(file_load_path,sizeof(file_load_path),"%s",path);
    file_load_page=page;file_load_from=from;
    atomic_store(&file_load_state,-1);
    if (sg_file_task(file_load_task,"sg_card",sg_on_card(file_load_path))==pdPASS) {
        snprintf(feedback,sizeof(feedback),"Opening capture...");
        return;
    }
    atomic_store(&file_load_state,0);
#else
    if (player_read(path)) {
        file_show_loaded(path,from);
        return;
    }
#endif
    snprintf(feedback,sizeof(feedback),"Could not open capture");
}

static void file_load_poll(void)
{
#ifdef ESP_PLATFORM
    const int status=atomic_load(&file_load_state);
    if (status<=0) return;
    atomic_store(&file_load_state,0);
    if (page!=file_load_page) return;
    if (status==1) file_show_loaded(file_load_path,file_load_from);
    else snprintf(feedback,sizeof(feedback),"Could not read capture");
#endif
}

static void file_open(int i)
{
    if (i>=0 && i<saved_files) file_show(saved_file[i].path,page==PG_RAW?PG_RAW:PG_SAVED);
}
static void rem_add_signal(const char *path);
static void save_as_open(uint32_t id,void (*then)(const char *path));
static void imp_open(void);
static const char *path_name(const char *path);
static void saved_open(void)
{
    int at=0;
    char path[SGL_PATH];
    switch(saved_item(saved_sel,&at)) {
    case IT_CAPTURE:
        pick_at(at);
        if(saved_picking && picked())save_as_open(picked()->id,rem_add_signal);
        else capture_open();
        break;
    case IT_PLACE:
        if(at==PL_IMPORT){imp_open();break;}
        lib_plain();lib_go();lib_place=(uint8_t)at;
        break;
    case IT_FOLDER:
        if(lib_folder_path(at,path,sizeof(path)))saved_cd(path);
        break;
    case IT_FILE:
        if(saved_marking)lib_mark_set((uint16_t)at,!lib_marked((uint16_t)at));
        else if(!lib_file_path(at,path,sizeof(path)))break;
        else if(saved_picking)rem_add_signal(path);
        else file_show(path,PG_SAVED);
        break;
    default: break;
    }
}
static void tx_path(const char *path,bool iq)
{
    if (!tx_take_radio()) return;
    snprintf(pending_file,sizeof(pending_file),"%s",path);
    ls_mixrf_status_t mix;ls_mixrf_snapshot(&mix);
    tx_pend_dbm=tx_dbm(mix.cc && !iq?REC_SOURCE_CC1101:REC_SOURCE_SX1262);
    tx_pend_kind=3;
    snprintf(feedback,sizeof(feedback),"Sending %.48s...",path_name(path));
    tx_pump();
}
static void tx_file(int i)
{
    if (i>=0 && i<saved_files) tx_path(saved_file[i].path,!strcmp(saved_file[i].proto,"LR2021_IQ"));
}
static const char *lib_why(int id);
/* A file of the library: what is known to be refused is not tried. */
static void tx_lib(int id)
{
    char path[SGL_PATH];
    if(!lib_file_path(id,path,sizeof(path)))return;
    const char *why=lib_why(id);
    if(why){snprintf(feedback,sizeof(feedback),"Not sent: %s",why);return;}
    sgl_lock();
    const bool iq=sgl_model()->file[id].mod==SGM_IQ;
    sgl_unlock();
    tx_path(path,iq);
}
static void lib_sent_file(const char *path)
{
    lib_open();
    sgl_sent(path);
    lib_kick();
}
/* ------------------------------------------------------------ ORGANIZING */

static bool capture_what(int k,char *out,size_t n);
/* A name a card takes: letters, digits, - and _. A space becomes a _. */
static bool card_name(const char *text,char *name,size_t size)
{
    size_t n=0;
    for (const char *c=text;*c && n+1<size;c++)
        if ((*c>='a' && *c<='z') || (*c>='A' && *c<='Z') || (*c>='0' && *c<='9') || *c=='-' || *c=='_')
            name[n++]=*c;
        else if (*c==' ') name[n++]='_';
    name[n]=0;
    if (!n) snprintf(feedback,sizeof(feedback),"A name needs letters or digits");
    return n>0;
}
static const char *path_name(const char *path)
{
    const char *slash=strrchr(path,'/');
    return slash?slash+1:path;
}
static void path_stem(const char *path,char *out,size_t size)
{
    snprintf(out,size,"%s",path_name(path));
    const size_t n=strlen(out);
    if(n>4 && out[n-4]=='.')out[n-4]=0;
}
/* A .sub goes with what REC wrote beside it. Nothing is ever written over. */
static bool file_move(const char *from,const char *to)
{
    if(rec_capture_move(from,to,false)!=0)return false;
    (void)sgr_repath(SGR_DIR,from,to);           /* the remotes that send it */
    sgl_moved(from,to);
    return true;
}
/* dir/stem.sub, or dir/stem_2.sub and so on where that one is taken. */
static bool free_path(const char *dir,const char *stem,char *out,size_t size)
{
    struct stat st;
    for(int i=1;i<100;i++) {
        const int n=i==1?snprintf(out,size,"%s/%s.sub",dir,stem):snprintf(out,size,"%s/%s_%d.sub",dir,stem,i);
        if(n>=(int)size)return false;
        if(stat(out,&st)!=0)return true;
    }
    return false;
}

/* Work on the card for as many files as were picked, on its own task: each
   one is a few searches of a folder. */
#define ORG_MAX 4000
static char (*org_path)[SGL_PATH];         /* org_n of them, or one folder */
static int org_n,org_room;
static volatile int org_ok,org_at;
static char org_dest[SGL_PATH];
static bool org_erase,org_folder;
static _Atomic int org_state;      /* 0 idle, -1 at work, 1 done */
static bool org_space(int n)
{
    if(n<=org_room)return true;
    heap_caps_free(org_path);
    org_path=heap_caps_malloc((size_t)n*sizeof(*org_path),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    org_room=org_path?n:0;
    return org_path!=NULL;
}
/* A folder with all that is in it. `path` is worked in, and is the folder's again after. */
static bool erase_tree(char *path,size_t size,int depth)
{
    const size_t n=strlen(path);
    DIR *d=depth<24?opendir(path):NULL;
    if(!d)return false;
    bool ok=true;
    for(struct dirent *e;(e=readdir(d))!=NULL;) {
        if(!strcmp(e->d_name,".") || !strcmp(e->d_name,".."))continue;
        if(n+1+strlen(e->d_name)>=size){ok=false;continue;}
        path[n]='/';strcpy(path+n+1,e->d_name);
        if(unlink(path)==0)org_at++;
        else if(!erase_tree(path,size,depth+1))ok=false;
        path[n]=0;
    }
    closedir(d);
    return rmdir(path)==0 && ok;
}
/* A folder into another one, under its own name or the next free one. */
static bool folder_move(const char *from)
{
    char to[SGL_PATH],a[SGL_PATH+1],b[SGL_PATH+1];
    struct stat st;
    const size_t n=strlen(from);
    if(!strncmp(org_dest,from,n) && (!org_dest[n] || org_dest[n]=='/'))return false;      /* into itself */
    for(int i=1;i<100;i++) {
        const int len=i==1?snprintf(to,sizeof(to),"%s/%s",org_dest,path_name(from)):snprintf(to,sizeof(to),"%s/%s_%d",org_dest,path_name(from),i);
        if(len>=(int)sizeof(to))return false;
        if(stat(to,&st)!=0)break;
    }
    if(rename(from,to)!=0)return false;
    snprintf(a,sizeof(a),"%s/",from);snprintf(b,sizeof(b),"%s/",to);
    (void)sgr_repath(SGR_DIR,a,b);
    sgl_moved(from,to);
    return true;
}
static void org_work(void)
{
    org_ok=org_at=0;
    if(org_folder) {
        static EXT_RAM_BSS_ATTR char path[SGL_PATH+SGL_NAME];
        snprintf(path,sizeof(path),"%s",org_path[0]);
        org_ok=org_erase?erase_tree(path,sizeof(path),0):folder_move(org_path[0]);
        if(org_erase)sgl_gone(org_path[0]);
        sgl_check_all();
        return;
    }
    sgl_batch(true);
    for(int i=0;i<org_n;i++) {
        char to[SGL_PATH+16],stem[SGL_NAME];
        org_at=i;
        if(org_erase) {
            if(rec_capture_remove(org_path[i])==0){org_ok++;sgl_gone(org_path[i]);}
            continue;
        }
        const char *name=path_name(org_path[i]);
        const size_t dl=strlen(org_dest);
        if((size_t)(name-org_path[i])==dl+1 && !strncmp(org_path[i],org_dest,dl)){org_ok++;continue;}   /* there already */
        path_stem(org_path[i],stem,sizeof(stem));
        if(free_path(org_dest,stem,to,SGL_PATH) && file_move(org_path[i],to))org_ok++;
    }
    sgl_batch(false);
}
#ifdef ESP_PLATFORM
static void org_task(void *arg)
{
    (void)arg;
    org_work();
    atomic_store(&org_state,1);
    vTaskDeleteWithCaps(NULL);
}
#endif
static void org_start(void)
{
    if(!org_n)return;
    atomic_store(&org_state,-1);
    saved_marking=false;lib_unmark();
    snprintf(feedback,sizeof(feedback),org_erase?"Deleting...":"Moving...");
#ifdef ESP_PLATFORM
    if(sg_file_task(org_task,"sg_org",sg_on_card(org_path[0]))==pdPASS)return;
#endif
    org_work();
    atomic_store(&org_state,1);
}
static bool org_busy(void)
{
    if(!atomic_load(&org_state) && !tx_busy())return false;
    snprintf(feedback,sizeof(feedback),atomic_load(&org_state)?"Still at work on the card":"Wait for the send to finish");
    return true;
}
static void (*save_then)(const char *);
static char save_path[SGL_PATH];
static uint32_t save_path_id;              /* the capture that file came from */
static bool save_waiting;
/* What is done on the card, said and shown. */
static void org_poll(void)
{
    if(save_waiting && !s.exporting) {
        struct stat st;
        save_waiting=false;
        const bool ok=stat(save_path,&st)==0;
        void (*then)(const char *)=save_then;
        save_then=NULL;
        if(ok)snprintf(feedback,sizeof(feedback),"Saved %.60s",path_name(save_path));
        else snprintf(feedback,sizeof(feedback),"%.79s",s.export_status);
        saved_gen++;saved_refresh();
        if(ok && then)then(save_path);
    }
    if(atomic_load(&org_state)==-1) {
        if(org_folder && org_erase)snprintf(feedback,sizeof(feedback),"Deleting... %d files gone",org_at);
        else if(org_n>20)snprintf(feedback,sizeof(feedback),"%s %d of %d",org_erase?"Deleting":"Moving",org_at+1,org_n);
    }
    if(atomic_load(&org_state)!=1)return;
    atomic_store(&org_state,0);
    const char *word=org_erase?"Deleted":"Moved";
    if(org_folder)snprintf(feedback,sizeof(feedback),!org_ok?"The card did not take all of it":org_erase?"Deleted %.40s":"Moved %.40s",path_name(org_path[0]));
    else if(org_ok<org_n)snprintf(feedback,sizeof(feedback),"%s %d of %d, the card refused the rest",word,org_ok,org_n);
    else if(org_erase)snprintf(feedback,sizeof(feedback),"Deleted %d file%s",org_n,org_n==1?"":"s");
    else snprintf(feedback,sizeof(feedback),"Moved %d to %.48s",org_n,strcmp(org_dest,SAVED_ROOT)?path_name(org_dest):"SAVED");
    if(last_raw[0]) {struct stat st;if(stat(last_raw,&st)!=0)last_raw[0]=0;}
    saved_gen++;
    saved_refresh();
}

/* A folder to put something in, a level at a time: this one, those in it
   (one with folders of its own opens), or a new one. */
#define PICK_DIRS 44
static EXT_RAM_BSS_ATTR uint16_t pick_dir[PICK_DIRS];
static EXT_RAM_BSS_ATTR char pick_in[SGL_PATH],last_folder[SGL_PATH];
static char pick_title[24];
static int pick_dirs,pick_from;
static bool pick_last,pick_more;
static void (*pick_dir_done)(const char *dir);
static void pick_level(const char *dir,int from);
static void org_folder_named(const char *text)
{
    char name[41],dir[SGL_PATH];
    void (*done)(const char *)=pick_dir_done;
    pick_dir_done=NULL;
    if(!text || !card_name(text,name,sizeof(name)))return;
    const char *in=done?pick_in:saved_dir[0]?saved_dir:SAVED_ROOT;
    struct stat st;
    (void)card_mkdir(SAVED_ROOT);
    if(snprintf(dir,sizeof(dir),"%s/%s",in,name)>=(int)sizeof(dir)-50){snprintf(feedback,sizeof(feedback),"That name is too long");return;}
    if(stat(dir,&st)==0 && !done){snprintf(feedback,sizeof(feedback),"There is a folder %s already",name);return;}
    if(stat(dir,&st)!=0 && card_mkdir(dir)!=0){snprintf(feedback,sizeof(feedback),"No folder made: is a card in?");return;}
    snprintf(feedback,sizeof(feedback),"New folder %s",name);
    if(done)done(dir);
    else {saved_gen++;saved_refresh();}
}
static void org_new_folder(void (*done)(const char *dir))
{
    pick_dir_done=done;
    ls_keyboard_open("NEW FOLDER","",40,org_folder_named);
}
static void org_folder_picked(int i)
{
    void (*done)(const char *)=pick_dir_done;
    char dir[SGL_PATH];
    if(i<0 || !done)return;
    if(!i--){pick_dir_done=NULL;snprintf(last_folder,sizeof(last_folder),"%s",pick_in);done(pick_in);return;}
    if(pick_last && !i--){pick_dir_done=NULL;snprintf(dir,sizeof(dir),"%s",last_folder);done(dir);return;}
    if(!i--){org_new_folder(done);return;}
    if(i<pick_dirs) {
        sgl_lock();
        const bool ok=pick_dir[i]<sgl_model()->folders && sgl_folder_path(sgl_model(),pick_dir[i],dir,sizeof(dir));
        const bool deeper=ok && sgl_model()->folder[pick_dir[i]].child!=SGL_NONE;
        sgl_unlock();
        if(!ok)return;
        if(deeper){pick_level(dir,0);return;}
        pick_dir_done=NULL;snprintf(last_folder,sizeof(last_folder),"%s",dir);
        done(dir);
        return;
    }
    if(pick_more && i==pick_dirs){snprintf(dir,sizeof(dir),"%s",pick_in);pick_level(dir,pick_from+PICK_DIRS-2);}
}
static void pick_back(void)
{
    char up[SGL_PATH];
    if(pick_from){snprintf(up,sizeof(up),"%s",pick_in);pick_level(up,pick_from>PICK_DIRS-2?pick_from-(PICK_DIRS-2):0);return;}
    snprintf(up,sizeof(up),"%.*s",(int)(path_name(pick_in)-pick_in)-1,pick_in);
    pick_level(up,0);
}
static void pick_level(const char *dir,int from)
{
    char label[LS_PICKER_TEXT],count[32];
    snprintf(pick_in,sizeof(pick_in),"%s",dir);
    const bool top=!strcmp(pick_in,SAVED_ROOT);
    pick_dirs=0;pick_from=from;pick_more=false;
    ls_picker_open(pick_title,org_folder_picked);
    if(!top || from)ls_picker_back(pick_back);
    snprintf(label,sizeof(label),"%.31s",top?"SAVED":path_name(pick_in));
    /* The list puts plain rows before the ones that open or act, and these
       three belong at its top: no kind for them. */
    ls_picker_add(label,top?"Top level":"Right here");
    struct stat st;
    pick_last=top && !from && last_folder[0] && strcmp(last_folder,SAVED_ROOT) && stat(last_folder,&st)==0;
    if(pick_last) {
        snprintf(label,sizeof(label),"%.31s",path_name(last_folder));
        ls_picker_add(label,"Last used");
    }
    ls_picker_add("NEW FOLDER","Name one");
    static EXT_RAM_BSS_ATTR sgl_view_t v;
    sgl_query_t q={.what=SGV_FOLDER};
    sgl_lock();
    const sgl_model_t *m=sgl_model();
    const uint16_t d=m->folders?sgl_folder_at(pick_in):SGL_NONE;
    q.folder=d;
    if(d!=SGL_NONE && sgl_view(&v,&q))
        for(int i=from;i<v.folders;i++) {
            if(pick_dirs>=PICK_DIRS-2){pick_more=true;break;}
            const sgl_folder_t *f=&m->folder[v.id[i]];
            int in=0;
            for(uint16_t c=f->child;c!=SGL_NONE && in<9999;c=m->folder[c].next)in++;
            snprintf(label,sizeof(label),"%.31s",m->names+f->name);
            if(in)snprintf(count,sizeof(count),"%d folder%s",in,in==1?"":"s");
            else snprintf(count,sizeof(count),"%d file%s",f->total,f->total==1?"":"s");
            if(!ls_picker_add(label,count))break;
            if(in)ls_picker_as(LS_PICK_OPEN);
            pick_dir[pick_dirs++]=v.id[i];
        }
    sgl_unlock();
    sgl_view_free(&v);
    if(pick_more){ls_picker_add("MORE FOLDERS",NULL);ls_picker_as(LS_PICK_OPEN);}
}
static void org_pick_folder(const char *title,void (*done)(const char *dir))
{
    pick_dir_done=done;
    snprintf(pick_title,sizeof(pick_title),"%s",title);
    lib_open();
    pick_level(SAVED_ROOT,0);
}

/* SAVE AS: a name, then a folder. */
static uint32_t save_id;
static char save_name[41];
static void save_to(const char *dir)
{
    char stem[SGL_NAME];
    (void)card_mkdir(SAVED_ROOT);
    if(!free_path(dir,save_name,save_path,sizeof(save_path))){snprintf(feedback,sizeof(feedback),"That name is too long");return;}
    path_stem(save_path,stem,sizeof(stem));
    if(!rec_watch_request_export_to(save_id,stem,dir)) {
        LS_SNPUTS(t_scr_subghz_export_busy_or_pattern, feedback, sizeof(feedback), "Export busy or pattern unavailable");
        return;
    }
    named_capture=save_path_id=save_id;
    snprintf(capture_name,sizeof(capture_name),"%s",stem);
    snprintf(feedback,sizeof(feedback),"Saving %.60s.sub",stem);
    s.exporting=save_waiting=true;
}
static void save_named(const char *text)
{
    if(!text || !card_name(text,save_name,sizeof(save_name)))return;
    org_pick_folder("SAVE IN",save_to);
}
static void save_as_open(uint32_t id,void (*then)(const char *path))
{
    const int i=capture_index(id);
    if(i<0){snprintf(feedback,sizeof(feedback),"Capture is no longer in the archive");return;}
    char base[48],what[64];
    struct stat st;
    if(then && save_path_id==id && !save_waiting && stat(save_path,&st)==0){then(save_path);return;}   /* saved already */
    save_id=id;save_then=then;
    if(named_capture==id)snprintf(base,sizeof(base),"%s",capture_name);
    else if(capture_what(i,what,sizeof(what)) || s.decoded[i].repeats)snprintf(base,sizeof(base),"%.40s",what);
    else snprintf(base,sizeof(base),"%s %.0f MHz %lu",s.event[i].deviation_hz?"FSK":"OOK",s.event[i].frequency/1e6,(unsigned long)id);
    ls_keyboard_open("SAVE AS",base,40,save_named);
}

/* RENAME: a file's or a folder's, or the name a capture will be saved by. */
static char rename_from[SGL_PATH];
static void file_renamed(const char *text)
{
    if (!text) return;
    char name[81];
    if (!card_name(text,name,sizeof(name)))return;
    if (!rename_from[0]) {
        named_capture=card.capture;
        snprintf(capture_name,sizeof(capture_name),"%.40s",name);
        return;
    }
    const char *from=rename_from;
    const int dl=(int)(path_name(from)-from);
    const bool file=is_sub(from);
    char to[SGL_PATH];
    if (snprintf(to,sizeof(to),"%.*s%s%s",dl,from,name,file?".sub":"")>=(int)sizeof(saved_file[0].path)) {
        snprintf(feedback,sizeof(feedback),"That name is too long");
        return;
    }
    if (!strcmp(to,from)) return;
    struct stat st;
    if (file?!file_move(from,to):stat(to,&st)==0 || rename(from,to)!=0) {
        snprintf(feedback,sizeof(feedback),"Could not rename to %.50s%s",name,file?".sub":"");
        return;
    }
    if (!file) {
        sgl_moved(from,to);
        char a[SGL_PATH+1],b[SGL_PATH+1];
        snprintf(a,sizeof(a),"%s/",from);snprintf(b,sizeof(b),"%s/",to);
        (void)sgr_repath(SGR_DIR,a,b);
    }
    if (!strcmp(from,last_raw)) snprintf(last_raw,sizeof(last_raw),"%s",to);
    if (!strcmp(from,ls_rec_player_path())) ls_rec_player_rename(to);
    saved_gen++;
    saved_refresh();
    snprintf(feedback,sizeof(feedback),"Renamed to %.60s%s",name,file?".sub":"");
}
static void rename_open(const char *path)
{
    char base[81];
    if (org_busy()) return;
    snprintf(rename_from,sizeof(rename_from),"%s",path);
    path_stem(path,base,sizeof(base));
    ls_keyboard_open("RENAME",base,80,file_renamed);
}
static void file_rename_open(void)
{
    if (page!=PG_DETAIL) {rename_open(ls_rec_player_path());return;}
    if (tx_busy()) {snprintf(feedback,sizeof(feedback),"Wait for the send to finish");return;}
    if (capture_index(card.capture)<0) return;
    rename_from[0]=0;
    ls_keyboard_open("RENAME",named_capture==card.capture?capture_name:"",40,file_renamed);
}

static void file_delete_done(int index)
{
    if (index!=0) return;
    const char *path=ls_rec_player_path();
    char name[48];snprintf(name,sizeof(name),"%s",path_name(path));
    const bool ok=rec_capture_remove(path)==0;
    if (ok) sgl_gone(path);
    if (ok && !strcmp(last_raw,path)) last_raw[0]=0;
    card.info=false;
    (void)go_back();
    saved_refresh();
    snprintf(feedback,sizeof(feedback),ok?"Deleted %s":"Could not delete %s",name);
}
static void file_delete_open(void)
{
    if(!ls_rec_player_path()[0])return;
    if(tx_busy()){snprintf(feedback,sizeof(feedback),"Wait for the send to finish");return;}
    ls_picker_open("DELETE THIS FILE?",file_delete_done);
    ls_picker_add("DELETE",NULL);
    ls_picker_as(LS_PICK_ERASE);
    ls_picker_add("KEEP IT","Go back");
    ls_picker_select(1);
}

/* The files MOVE and DELETE act on: the marked ones, else the one whose
   menu was open. */
static char one_path[SGL_PATH];
static bool one_folder;
static bool org_take(void)
{
    if(org_busy())return false;
    org_n=0;org_folder=false;
    if(saved_marking) {
        if(!lib_marks){snprintf(feedback,sizeof(feedback),"Tap the files first");return false;}
        if(lib_marks>ORG_MAX){snprintf(feedback,sizeof(feedback),"%d at a time is the most",ORG_MAX);return false;}
        if(!org_space(lib_marks)){snprintf(feedback,sizeof(feedback),"Not enough memory for that many");return false;}
        sgl_lock();
        for(uint32_t i=0;i<sgl_model()->files && org_n<lib_marks;i++)
            if(lib_marked((uint16_t)i) && !(sgl_model()->file[i].flags&SGF_DEAD) && sgl_file_path(sgl_model(),(uint16_t)i,org_path[org_n],SGL_PATH))org_n++;
        sgl_unlock();
    } else if(one_path[0] && org_space(1)) {
        snprintf(org_path[0],SGL_PATH,"%s",one_path);
        org_n=1;org_folder=one_folder;
    }
    return org_n>0;
}
static void org_move_to(const char *dir)
{
    if(!org_take())return;
    snprintf(org_dest,sizeof(org_dest),"%s",dir);
    org_erase=false;
    org_start();
}
static void org_move_open(void)
{
    if(org_take())org_pick_folder("MOVE TO",org_move_to);
}
static void org_delete_done(int index)
{
    if(index!=0 || !org_take())return;
    org_erase=true;
    org_start();
}
static void org_delete_open(void)
{
    if(!org_take())return;
    char title[48];
    int in=0;
    if(org_folder) {
        sgl_lock();
        const uint16_t d=sgl_folder_at(org_path[0]);
        if(d!=SGL_NONE)in=sgl_model()->folder[d].total;
        sgl_unlock();
    }
    if(org_n==1)snprintf(title,sizeof(title),"DELETE %.32s?",path_name(org_path[0]));
    else snprintf(title,sizeof(title),"DELETE %d FILES?",org_n);
    ls_picker_open(title,org_delete_done);
    char all[40]="For good";
    if(in)snprintf(all,sizeof(all),"With %d file%s, for good",in,in==1?"":"s");
    ls_picker_add("DELETE",all);
    ls_picker_as(LS_PICK_ERASE);
    ls_picker_add("KEEP","Go back");
    ls_picker_select(1);
}

static void rem_add_from(const char *path);
static uint32_t one_capture;
static bool one_star,folder_here;           /* the menu is of the folder the page is in */
static void saved_menu_done(int index);
static void saved_menu_done(int index)
{
    if(index<0 || index>=menu_n)return;
    int at=0;
    const int kind=saved_item(saved_sel,&at);
    switch(menu_id[index]) {
    case 'O': action('O'); break;
    case 'T': action('t'); break;
    case 'S': save_as_open(one_capture,NULL); break;
    case 'P': (void)rec_watch_request_pin(one_capture,!s.event[at].pinned); break;
    case 'N': rename_open(one_path); break;
    case 'G': org_move_open(); break;
    case 'D': org_delete_open(); break;
    case 'V': if(kind==IT_FILE){sgl_favourite((uint16_t)at,!one_star);lib_kick();} break;
    case 'R':
        if(kind==IT_CAPTURE)save_as_open(one_capture,rem_add_from);
        else rem_add_from(one_path);
        break;
    default: break;
    }
}
static int menu_kind;
static void saved_menu_list(int kind,const char *title,int at)
{
    menu_kind=kind;menu_n=0;
    ls_picker_open(title,saved_menu_done);
    if(!folder_here){menu_add('O',"OPEN",NULL);ls_picker_as(LS_PICK_OPEN);}
    if(kind!=IT_FOLDER){menu_add('T',"SEND",NULL);ls_picker_as(LS_PICK_DO);}
    if(kind==IT_CAPTURE) {
        menu_add('S',"SAVE AS","Name it");
        menu_add('P',s.event[at].pinned?"UNPIN":"PIN","Keep it");
    } else {
        if(kind==IT_FILE)menu_add('V',one_star?"NO FAVOURITE":"FAVOURITE",NULL);
        menu_add('N',"RENAME",NULL);
        menu_add('G',"MOVE TO FOLDER",NULL);
    }
    if(kind!=IT_FOLDER)menu_add('R',"ADD TO REMOTE","A key that sends it");
    if(kind!=IT_CAPTURE){menu_add('D',"DELETE",NULL);ls_picker_as(LS_PICK_ERASE);}
}
/* The folder the page is in. */
static void folder_menu_open(void)
{
    char title[64];
    snprintf(one_path,sizeof(one_path),"%s",saved_dir);
    one_folder=folder_here=true;one_star=false;
    snprintf(title,sizeof(title),"FOLDER %.48s",path_name(one_path));
    saved_menu_list(IT_FOLDER,title,0);
}
static void saved_menu_open(int i)
{
    folder_here=false;
    int at=0;
    const int kind=saved_item(i,&at);
    if(kind==IT_NONE)return;
    char title[64],what[64];
    if(kind==IT_CAPTURE) {
        pick_at(at);
        at=capture_index(pick_id);
        if(at<0)return;
        one_capture=pick_id;one_path[0]=0;
        capture_what(at,what,sizeof(what));
        snprintf(title,sizeof(title),"#%lu %.40s",(unsigned long)one_capture,what);
    } else if(kind==IT_PLACE)return;
    else {
        one_folder=kind==IT_FOLDER;
        if(!(one_folder?lib_folder_path(at,one_path,sizeof(one_path)):lib_file_path(at,one_path,sizeof(one_path))))return;
        snprintf(title,sizeof(title),"%s%.48s",one_folder?"FOLDER ":"",path_name(one_path));
        one_star=!one_folder && sgl_model()->file[at].flags&SGF_FAV;
    }
    saved_menu_list(kind,title,at);
}
/* BACK inside SAVED: out of the marks, out of a folder, out of a pick. */
static bool saved_up(void)
{
    if(saved_marking){saved_marking=false;lib_unmark();return true;}
    if(lib_place || lib_q.text[0] || lib_filtered()){lib_plain();lib_go();return true;}
    if(saved_dir[0]) {
        char up[sizeof(saved_dir)],left[SGL_PATH];
        snprintf(left,sizeof(left),"%s",saved_dir);
        snprintf(up,sizeof(up),"%.*s",(int)(path_name(saved_dir)-saved_dir)-1,saved_dir);
        saved_cd(strcmp(up,SAVED_ROOT)?up:"");
        lib_follow();
        sgl_lock();
        const uint16_t d=sgl_folder_at(left);
        sgl_unlock();
        for(int i=0;i<lib_v.folders;i++)if(lib_v.id[i]==d)saved_sel=saved_base()+i;
        return true;
    }
    if(saved_picking){go(PG_REMOTE);return true;}
    return false;
}
static void tx_here(void)
{
    switch(page) {
    case PG_PLAYER: tx_player(); break;
    case PG_DETAIL: {
        const int i=capture_index(card.capture);
        tx_capture(i>=0?&s.event[i]:NULL);
        break;
    }
    case PG_SAVED:
        if(!saved_total()){snprintf(feedback,sizeof(feedback),"Nothing saved yet");break;}
        {
            int at=0;
            const int kind=saved_item(saved_sel,&at);
            if(kind==IT_CAPTURE){pick_at(at);tx_capture(picked());}
            else if(kind==IT_FILE)tx_lib(at);
            else snprintf(feedback,sizeof(feedback),"Pick a signal to send");
        }
        break;
    case PG_RECORD: case PG_RAW:
        saved_reload();
        if(!saved_files){snprintf(feedback,sizeof(feedback),"Nothing recorded yet - RECORD first");break;}
        tx_file(0);
        break;
    case PG_READ:
        if(!s.count){snprintf(feedback,sizeof(feedback),"Nothing captured yet - START, then press the remote");break;}
        tx_capture(picked());
        break;
    default:
        snprintf(feedback,sizeof(feedback),"Open a capture to send it");
        break;
    }
}
static bool watch_release(void)
{
    watch_before.active=false;
    watch_pending=false;
    ls_radio_borrow_leave(LS_BORROW_READ);
    if(!rec_watch_stop_nowait())return false;
    /* Not rec_disarm: it stops WATCH again and waits up to 1.5 s for the
       stop just queued, which froze the screen on every STOP. */
    rec_disarm_only();
    watch_mine=false;
    return true;
}
static bool watch_set(bool on)
{
    if(on && rec_watch_source()==REC_SOURCE_RTL) {
        const int64_t now=esp_timer_get_time();
        if(!watch_pending)watch_until=now+5000000;
        const char *endpoint=source_radio()==LS_RSEL_SDR_HACKRF ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB;
        const ls_borrow_result_t state=ls_radio_borrow(endpoint,LS_BORROW_READ,LS_BORROW_REC);
        watch_pending=state==LS_BORROW_PENDING;
#ifdef ESP_PLATFORM
        if(state==LS_BORROW_READY) {
            rec_hub_status_t rx;
            rec_get_hub_status(&rx);
            watch_pending=!rx.receiver_streaming;
        }
#endif
        if(watch_pending) {
            if(now<watch_until)return true;
            watch_pending=false;
            return false;
        }
        if(state!=LS_BORROW_READY)return false;
    }
    if(!on){watch_pending=false;ls_radio_borrow_leave(LS_BORROW_READ);}
    if(!rec_watch_enable(on))return false;
    if(on && rec_watch_source()==REC_SOURCE_RTL)rec_arm_request();
    else if(!on)rec_disarm_only();
    watch_mine=on;
    return true;
}

static void catch_return(void)
{
    ls_radio_borrow_leave(LS_BORROW_CATCH);
    if(catch_return_watch){catch_return_watch=false;(void)watch_set(true);}
}

/* RECORD, in place: what READ RAW was, without the page.
 *
 * One press arms REC's slicer on the SDR (or the LR2021's I/Q recorder) for
 * the next burst over the trigger; it lands on the card as a .sub, which
 * SAVED lists and SEND sends. The banner shows it armed, the level against
 * the trigger and the edges as they come; a tap on it opens REC's full
 * level view for setting the trigger.
 *
 * WATCH is stopped for it, because a running WATCH re-arms the same slicer
 * for its own list and the card write is skipped while it does. It comes
 * back by itself once the file is on the card: the write runs on REC's
 * worker after the burst ends, so WATCH - which re-arms and clears the
 * capture - waits for the worker to be idle (rec_save_busy) and a moment
 * past the burst. With autosave off the capture is only in memory, waiting
 * for a SAVE, so WATCH stays off and W brings it back. */
/* rec_arm_request only leaves a note while REC's receiver is still coming
   up, so IDLE straight after arming is not the end of anything. It is once
   the slicer has been seen armed, or when it never arms at all. */
static bool rec_seen_armed;
static int64_t rec_since;
static bool rec_resume;          /* WATCH was on when RECORD took the slicer */
static int64_t rec_landed_us;
#define RECORD_RESUME_US 500000
static void record_resume_now(void)
{
    rec_resume=false;rec_landed_us=0;
    if(!rec_watch_enabled() && watch_set(true)) {
        /* It was on before RECORD came to this page, so it is not this
           screen's to stop when the page is left. */
        watch_mine=false;
        const size_t n=strlen(feedback);
        /* Only where it still fits a portrait line; the banner says
           LISTENING either way. */
        if(n+10<=40)snprintf(feedback+n,sizeof(feedback)-n,"%sWATCH on",n?"; ":"");
    }
}
#define RECORD_ARM_US 5000000
static void record_adopt(bool iq)
{
    rec_hub_status_t rx;rec_get_hub_status(&rx);
    rec_mine=true;rec_iq=iq;rec_caps0=rx.captures;
    rec_seen_armed=iq || rx.phase==REC_ARMED || rx.phase==REC_CAPTURING;
    rec_since=esp_timer_get_time();
}
static void record_toggle(void)
{
    if(rec_mine) {
        if(rec_iq)rec_watch_iq_stop();
        else rec_disarm();
        rec_mine=false;card.waiting=false;
        snprintf(feedback,sizeof(feedback),"RECORD stopped");
        if(rec_resume)record_resume_now();
        return;
    }
    const bool was_watching=rec_watch_enabled();
    if(was_watching && !watch_set(false)) {
        snprintf(feedback,sizeof(feedback),"Could not stop WATCH to record");
        return;
    }
    ls_rec_tools_enter();
    const bool iq=rec_watch_source()==REC_SOURCE_SX1262;
    if(iq) {
        const uint32_t hz=rec_get_freq();
        if(!rec_watch_iq_record(hz)) {
            if(!ls_lora_rx_range_ok(ls_lora_caps(),hz,hz))
                LS_SNPUTS(t_scr_rec_i_q_outside_range, feedback, sizeof(feedback), "I/Q: frequency outside the radio's range");
            else LS_SNPUTS(t_scr_rec_i_q_busy, feedback, sizeof(feedback), "I/Q: receiver busy or still loading");
            /* Refused: WATCH as it was, and whose it was. */
            if(was_watching){watch_set(true);watch_mine=false;}
            return;
        }
    } else {
        card_arm();
        ls_tui_radio_want("REC");
#ifdef ESP_PLATFORM
        rec_arm_capture_card();
#else
        rec_arm_request();
#endif
    }
    record_adopt(iq);
    rec_resume=was_watching;rec_landed_us=0;
    snprintf(feedback,sizeof(feedback),"%s",was_watching?"WATCH off for the recording":"");
}
/* LS-1246: "Recording 915 doesn't show on the list": the card was read again only
   when a page was entered, so the recording RECORD RAW had just announced
   was missing from its own list until the page was left and opened again.
   The list is read again once REC's worker has the file on the card - the
   same wait WATCH's return makes, a moment past the burst and the worker
   idle. */
static bool saved_landed;
static int64_t saved_landed_us;
static void saved_landed_poll(const rec_hub_status_t *rx)
{
    if(!saved_landed || esp_timer_get_time()-saved_landed_us<=RECORD_RESUME_US ||
       rec_save_busy() || rx->phase==REC_CAPTURING)return;
    saved_landed=false;
    saved_refresh();
}
/* The burst landed, or something else let go of the slicer. */
static void record_poll(const rec_hub_status_t *rx)
{
    if (rec_resume && rec_landed_us &&
        esp_timer_get_time()-rec_landed_us>RECORD_RESUME_US && !rec_save_busy())
        record_resume_now();
    saved_landed_poll(rx);
    if(!rec_mine)return;
    if(rec_iq) {
        char result[112];
        if(rec_watch_iq_status(result,sizeof(result)))return;
        rec_mine=false;
        /* LS-1246: only a file on the card is news for SAVED: "no signal captured",
           a gapped stream or a full card wrote nothing, and used to mark
           SAVED NEW all the same. */
        const bool saved=!strncmp(result,"Saved ",6);
        if (saved) {
            last_raw[0]=0;
            const char *end=strstr(result+6," (I/Q");
            if (end) {
                snprintf(last_raw,sizeof(last_raw),"%.*s",(int)(end-result-6),result+6);
                last_raw_ms=(uint64_t)esp_timer_get_time()/1000;
            }
        }
        char packet[64];
        if(saved && rec_watch_iq_packet(packet,sizeof(packet)))
            snprintf(feedback,sizeof(feedback),"Recorded: FSK %s - in SAVED",packet);
        else snprintf(feedback,sizeof(feedback),"%s",result[0]?result:"I/Q recording ended");
        if(saved) {
            saved_new=true;ls_fresh_bump(&recorded_flash);
            /* The I/Q recorder has written its file by the time it reports. */
            saved_refresh();
            if (last_raw[0]) file_show(last_raw,page);
        }
        if (rec_resume) record_resume_now();
        return;
    }
    if(rx->phase==REC_ARMED || rx->phase==REC_CAPTURING)rec_seen_armed=true;
    if(rx->captures>rec_caps0 && rx->phase!=REC_CAPTURING) {
        rec_mine=false;
        LS_SNPRINTF(t_scr_subghz_recorded_d_edges_at, feedback,sizeof(feedback),"Recorded %d edges at %.4f MHz, in SAVED",
                 rx->edges,rx->freq_hz/1e6);
        saved_new=true;ls_fresh_bump(&recorded_flash);
        if(rec_get_autosave()){
            saved_landed=true;saved_landed_us=esp_timer_get_time();
            if (rec_resume) rec_landed_us=saved_landed_us;
        } else rec_resume=false;
    } else if(rx->phase==REC_IDLE && rec_seen_armed) {
        card.waiting=false;
        /* Disarmed from somewhere else: REC's own STOP, or a source change. */
        rec_mine=false;
        if(rec_resume)record_resume_now();
    } else if(!rec_seen_armed && esp_timer_get_time()-rec_since>RECORD_ARM_US) {
        rec_mine=false;
        card.waiting=false;
        snprintf(feedback,sizeof(feedback),"RECORD: the receiver never armed");
        if(rec_resume)record_resume_now();
    }
}

static const ls_opt_ctx_t *subghz_options(void);

/* Keys that change what is shown, not what the radio does. Every other key
   lets go of the LIVE I/Q stream first; these used to as well, so a power
   step or a notes toggle restarted the stream and the chart went blank for
   a moment on each press. */
static bool key_keeps_iq(char c)
{
    return c && strchr("+-iImoTHL", c);
}
static void action(char c)
{
    if(!key_keeps_iq(c))iq_view_stop();
    if(monitors(page))raw_monitor_stop();
    if(rem_action(c))return;
    if(page==PG_IMPORT && imp_action(c))return;
    if(page==PG_SAVED && c=='v'){lib_key(c);return;}
    feedback[0]=0;
    feedback_undo=false;
    if(retune_pending && c=='w') {
        watch_release();retune_pending=0;card.waiting=false;
        return;
    }
    if(retune_pending && c!='b') {
        snprintf(feedback,sizeof(feedback),LS_KEYS("Retuning - W stops it", "Retuning"));
        return;
    }
    /* Say why, then stop. Every branch below also guards itself, so this is
       about telling the operator rather than about safety. */
    {
        const char *no=c=='e' && page==PG_PLAYER?NULL:disabled_reason(c);
        if(no){snprintf(feedback,sizeof(feedback),"%s",no);return;}
    }
    if(c=='b') {
        (void)go_back();
    } else if(c=='w') {
        /* PAUSED reads STOP: READ is off for a send or LEARN and set to come
           back by itself. Pressing it means off - it used to read "not
           listening" here and start it, and then the resume started it too. */
        if(!rec_watch_enabled() && (tx_paused_watch || (rec_watch_learn_busy() && learn_resume))) {
            tx_paused_watch=false;learn_resume=false;watch_mine=false;
            snprintf(feedback,sizeof(feedback),"Stopped - it will not come back after the %s",
                     rec_watch_learn_busy()?"LEARN":"send");
            return;
        }
        if(watch_pending){watch_release();card.waiting=false;return;}
        bool on=!rec_watch_enabled();
        /* The key's STOP does not wait for the radio to come free. */
        if(!on && rec_watch_stop_nowait()) {
            ls_radio_borrow_leave(LS_BORROW_READ);
            rec_disarm_only();watch_mine=false;tx_paused_watch=false;card.waiting=false;
        } else if(!on) {
            const char *why=rec_watch_error();snprintf(feedback,sizeof(feedback),"%s",why && *why?why:"Could not stop - try again");
        } else if(watch_set(on)) {
            tx_paused_watch=false;
            if(on) {if(page!=PG_READ)go(PG_READ);card_arm();}
        } else {
            rec_watch_snapshot(&s);
            /* The receiver that refused knows why; ask it before falling back
               on a sentence about two other receivers. */
            const char *why=rec_watch_error();
            if(!s.ready) why="Still loading the archive from the card";
            else if(!why || !*why) switch(rec_watch_source()) {
                case REC_SOURCE_CC1101: why="No CC1101 - try PROBE in MIX-RF"; break;
                case REC_SOURCE_RTL:    why=ls_rsel_absent(LS_RSEL_SDR_RTL); break;
                default:                why=NULL; break;
            }
            if(!why) why="Receiver would not start";
            snprintf(feedback,sizeof(feedback),"%s",why);
        }
    } else if(c=='c') {
        capture_open();
    } else if(c=='6') {
        rec_watch_snapshot_all(&s);
        const uint32_t id=newest_capture();
        const int i=capture_index(id);
        const bool raw_newer=last_raw[0] &&
            (i<0 || s.event[i].last_boot!=s.boot_id || last_raw_ms>=s.event[i].last_ms);
        if (raw_newer) file_show(last_raw,PG_MENU);
        else if (id) show_capture(id,PG_MENU);
        else snprintf(feedback,sizeof(feedback),"Nothing captured yet");
    } else if(c=='I') {
        card.info=!card.info;
    } else if(c=='q') {
        const rec_watch_event_t *e=s.count?picked():NULL;
        if(!e){LS_SNPUTS(t_scr_subghz_nothing_captured_yet, feedback, sizeof(feedback), "Nothing captured yet");return;}
        char title[40];
        snprintf(title,sizeof(title),"CAPTURE #%lu",(unsigned long)e->id);
        menu_n=0;
        ls_picker_open(title,capture_menu_done);
        menu_add('P',e->pinned?"UNPIN":"PIN",e->pinned?"Allow eviction":"Keep it");
        menu_add('J',"JOURNAL",LS_TEXT(t_scr_subghz_mark_with_gps_and, "Mark with GPS and time"));
    } else if(c=='Q') {
        replay_power_open();
    } else if(c=='t') {
        tx_here();
    } else if(c=='+') {
        tx_power_step(1,true);
    } else if(c=='-') {
        tx_power_step(-1,false);
    } else if(c=='m' || c=='o') {
        ls_opt_open(subghz_options());
    } else if(c=='i') {notes=!notes;
    } else if(c=='n') {
        /* One press either way: a running sweep holds the radio, and letting
           go of it must never be a menu away. */
        if(page!=PG_BAND)go(PG_BAND);
        if(band_catch){action('x');return;}
        ls_scan_look_load();
        if(rec_watch_scan_busy()){sweep_stop();snprintf(feedback,sizeof(feedback),"Stopping sweep...");}
        else if(iq_live){iq_live=false;iq_view_stop();snprintf(feedback,sizeof(feedback),"Stopped");}
        else if(ls_scan_grain==SCAN_GRAIN_LIVE_IQ && iq_can()){iq_live=true;}
        else scan_start(analyzer_band);
    } else if(c=='L') {
        scan_results_open();
    } else if(c=='W') {
        scan_open();
    } else if(c=='T') {
        ls_numpad_open("DETECT ABOVE","dB over floor",
                       (double)rec_watch_scan_threshold(),scan_threshold_set);
    } else if(c=='H') {
        on_hit_open();
    } else if(c=='V') {
        sweep_hits=!sweep_hits;
    } else if(c=='Y') {
        ls_scan_look_load();style_open();
    } else if(c=='K') {
        ls_scan_look_load();colour_open();
    } else if(c=='l') {
        /* LEARN runs on READ, whichever page asked for it: the banner there
           is what counts it down. */
        if(page!=PG_READ)go(PG_READ);
        learn_toggle();
    } else if(c=='z') {
        learn_undo();
    } else if(c=='A') {
        /* What the last LEARN found, again - after an undo, say. Kept as
           LEARN's own apply would: the setup it replaces can be undone. */
        rec_learn_t r;
        if(!rec_watch_learn_result(&r)){LS_SNPUTS(t_scr_subghz_nothing_learned_yet_learn, feedback, sizeof(feedback), "Nothing learned yet - L learns");return;}
        if(rec_watch_learn_busy()){snprintf(feedback,sizeof(feedback),"LEARN is still measuring");return;}
        const bool was=rec_watch_enabled();
        if(was && !watch_set(false)){snprintf(feedback,sizeof(feedback),"Could not pause WATCH");return;}
        learn_resume=was;
        learn_finish(NULL);
    } else if(c=='d') {
        /* RECORD runs on READ too, and its full view comes back to READ. */
        if(page!=PG_RAW && page!=PG_RECORD)go(PG_RAW);
        record_toggle();
    } else if(c=='v') {
        /* On BAND, V is VIEW, as it always was there; elsewhere it opens
           RECORD's full view. */
        if(page==PG_BAND)sweep_hits=!sweep_hits;
        else go(PG_RECORD);
    } else if(c=='u') {
        /* CHART on BAND: this moment as bars, or the last passes as a fall. */
        ls_scan_look_load();
        style_done(ls_scan_grain==SCAN_GRAIN_WATERFALL?0:SCAN_GRAIN_WATERFALL);
    } else if(c=='N') {
        file_rename_open();
    } else if(c=='X') {
        file_delete_open();
    } else if(c=='F') {
        org_new_folder(NULL);
    } else if(c=='M') {
        saved_marking=!saved_marking;
        lib_unmark();
    } else if(c=='J') {
        const bool all=lib_all_marked();
        for(int i=lib_v.folders;i<lib_v.n;i++)lib_mark_set(lib_v.id[i],!all);
    } else if(c=='G') {
        org_move_open();
    } else if(c=='D') {
        org_delete_open();
    } else if(c=='.') {
        saved_menu_open(saved_sel);
    } else if(c=='O') {
        saved_open();
    } else if(c=='U') {
        saved_reload();
        LS_SNPRINTF(t_scr_subghz_d_file_s_on, feedback,sizeof(feedback),"%d file%s on the card",saved_files,saved_files==1?"":"s");
    } else if(c=='f') tune_open();
    else if(c=='p' && selected<s.count) {
        if(!rec_watch_request_pin(s.event[selected].id,!s.event[selected].pinned))
            snprintf(feedback,sizeof(feedback),"Pin request busy");
    } else if(c=='a') {
        memset(peers,0,sizeof(peers));
        ls_picker_open("DETECTION DM TARGET",peer_done);
        ls_picker_add("OFF",LS_TEXT(t_scr_subghz_no_detection_messages, "No detection messages"));
        ls_mesh_peer_t peer;
        for(int j=0;j<LS_MESH_MAX_PEERS && ls_mesh_peer_at(j,&peer);j++) {
            snprintf(peers[j],sizeof(peers[j]),"%s",peer.id);
            ls_picker_add(peer.name[0]?peer.name:peer.id,LS_TEXT(t_scr_subghz_new_patterns_max_one, "New patterns; max one/min; Mesh TX must be armed"));
        }
    } else if(c=='e' && page==PG_PLAYER) {
        snprintf(feedback,sizeof(feedback),"Already saved as a .sub file");
    } else if(c=='e' && selected<s.count) {
        const uint32_t id=s.event[selected].id;
        save_as_open(id,NULL);
    } else if(c=='j' && selected<s.count) {
        const rec_watch_event_t *e=&s.event[selected];
        char title[48],text[480];
        snprintf(title,sizeof(title),"SubGHz pattern #%lu",(unsigned long)e->id);
        /* What actually made the recording, named from its source. */
        LS_SNPRINTF(fmt_scr_subghz_not_a_decoded_device, text,sizeof(text),"%s; not a decoded device identity. "
            "%.4f MHz, %u edges, %.2f ms, %lu observations. "
            "First: boot %08lx uptime %llu ms. Last: boot %08lx uptime %llu ms. "
            "GPS and motion attachment describe this bookmark, not the original capture. "
            "Export the representative from SUB-GHZ for pulse data.",
            e->deviation_hz?"Demodulated 2-FSK bitstream":"OOK timing pattern",
            e->frequency/1e6,e->edges,e->span_us/1000.,
            (unsigned long)e->count,(unsigned long)e->first_boot,(unsigned long long)e->first_ms,
            (unsigned long)e->last_boot,(unsigned long long)e->last_ms);
        size_t used=strlen(text);
        if(s.decoded[selected].repeats)LS_SNPRINTF(t_scr_subghz_ook24_payload_06lx_u, text+used,sizeof(text)-used," OOK24 payload %06lX, %u matching frames.",(unsigned long)s.decoded[selected].value,s.decoded[selected].repeats);
        bool ok=ls_field_mark_radio(title,text,e->source==REC_SOURCE_CC1101?LS_FIELD_CC1101:e->source==REC_SOURCE_SX1262?LS_FIELD_LORA:LS_FIELD_RTL,e->frequency,e->count);
        snprintf(feedback,sizeof(feedback),"%s",ok?"Note queued; check Journal save status":"Journal busy; try again shortly");
    } else if(c=='r' || c=='R') {
        /* One radio for the whole app. SCAN sweeps with the LoRa chip
           whichever radio READ uses, and says so on its page. */
        if(host_radio)host_radio();else source_open();
    } else if(c=='g') {
        if(host_files)host_files();
    } else if(c=='x') {
#if !LS_LR_EDITION_BUILD
        /* CATCH spots bursts with an RTL-SDR: nothing to start with the USB
           host left off. */
        if(LS_LR_EDITION){snprintf(feedback,sizeof(feedback),"CATCH needs the USB port: 'board usb on'");return;}
        /* CATCH is BAND's other way of finding a transmitter, so it starts
           there, and lets go of the sweep and WATCH as SCAN does. */
        if(catch_pending){catch_pending=false;catch_return();return;}
        if(!ls_catch_running()) {
            catch_return_watch=watch_mine && rec_watch_enabled();
            (void)ls_radio_borrow(LS_RADIO_ENDPOINT_RTL_USB,LS_BORROW_CATCH,LS_BORROW_DIRECT);
            if(page!=PG_BAND)go(PG_BAND);
            if(rec_watch_scan_busy())sweep_stop();
            if(rec_watch_enabled() && rec_watch_source()!=REC_SOURCE_RTL)watch_set(false);
            band_catch=true;
            catch_pending=true;
            return;
        }
        ls_catch_toggle();
#endif
    } else if(c=='h') {
        ls_catch_watch_cycle();
    } else if(c=='E') {
        ls_catch_save_selected();
    } else if(c=='s') {
        if(rec_watch_source()==REC_SOURCE_SX1262){fsk_setup_open();return;}
        ls_picker_open("CAPTURE SETUP",setup_done);
        ls_picker_add("Threshold","0 = automatic");
        ls_picker_add("End gap","Silence to end");
        ls_picker_add("Minimum pulse","Glitch filter");
        ls_picker_add("Maximum capture","4096 edges max");
        ls_picker_add("Minimum edges","Reject fragments");
        ls_picker_add("Restore defaults","Auto / 30ms gap / auto bw");
    }
}

/* WHAT A PAGE STARTED, IT STOPS.

   READ's receiver and LEARN belong to READ and a capture opened from it;
   the armed recorder to RECORD RAW; the sweep, CATCH and the live I/Q to the
   analyzer. Going anywhere else lets go of the radio, by the same calls the
   keys make - so there is one way a session ends, and no page can leave the
   LR2021 held behind a menu. A hand-off (LISTEN HERE, FREQS) starts the
   receiver for the page it is going to, which keeps it. */
static bool read_group(sg_page_t p) { return p==PG_READ || (p==PG_DETAIL && detail_from==PG_READ); }
static bool raw_group(sg_page_t p) { return p==PG_RAW || p==PG_RECORD ||
    ((p==PG_PLAYER || p==PG_DETAIL) && (detail_from==PG_RAW || detail_from==PG_RECORD)); }
static void read_stop(void)
{
    if(learn_mine && rec_watch_learn_busy())rec_watch_scan_stop();
    learn_mine=false;learn_resume=false;learn_since=0;
    if(watch_pending || retune_pending || (watch_mine && rec_watch_enabled()))watch_release();
    retune_pending=0;
    watch_mine=false;tx_paused_watch=false;read_when_ready=false;
    listen_pending=0;
}
static void raw_stop(void)
{
    raw_monitor_stop();
    if(rec_mine) {
        if(rec_iq)rec_watch_iq_stop();
        else rec_disarm();
        rec_mine=false;
    }
    /* A WATCH that RECORD set aside was not this page's to keep off. */
    if(rec_resume)record_resume_now();
    rec_resume=false;rec_landed_us=0;
}
static void band_stop(void)
{
    iq_live=false;iq_view_stop();
    if(ls_catch_running())ls_catch_stop();
    catch_pending=catch_borrowed=false;
    catch_return();
    band_catch=false;
    if(tune_only_pending){tune_only_pending=false;listen_pending=0;}
    scan_next=-1;zoom_next=0;scan_took_watch=false;scan_wait_until=0;
    /* A sweep being handed to READ is already stopping, to a frequency. */
    if(scan_mine && rec_watch_scan_busy() && !listen_pending && !rec_watch_learn_busy())sweep_stop();
    scan_mine=false;
}
static sg_page_t page_parent(sg_page_t p)
{
    return p==PG_DETAIL || p==PG_PLAYER?detail_from:p==PG_IMPORT?PG_SAVED:p==PG_RECORD?PG_RAW:p==PG_REMOTE?PG_REMOTES:PG_MENU;
}
static void rem_leave(sg_page_t to);
static void go(sg_page_t p)
{
    static bool w16_seen;                 /* its first sweep is of the band its antenna is for */
    if(p==PG_BAND && !w16_seen && ls_tui_is_square() && ls_wf_source_w16()){w16_seen=true;analyzer_band=4;}
    /* The full recorder view is the SDR's meters: RECORD RAW has the rest. */
    if(p==PG_RECORD && ls_tui_is_square() && rec_watch_source()!=REC_SOURCE_RTL)p=PG_RAW;
    if(p!=page) {
        rem_leave(p);
        air_tx_open=false;
        air_rx_open=p==PG_READ && air_mode==AIR_BOTH;
        if(page==PG_BAND)band_stop();
        if(monitors(page))raw_monitor_stop();
        if(p==PG_MENU || p==PG_SAVED)card.waiting=false;
        if(raw_group(page) && !raw_group(p))raw_stop();
        if(read_group(page) && !read_group(p) && !(page==PG_READ && p==PG_DETAIL))read_stop();
        feedback[0]=0;feedback_undo=false;
        saved_marking=false;lib_unmark();
        if(p!=PG_SAVED && p!=PG_PLAYER && p!=PG_DETAIL) {
            saved_picking=false;
            if(!lib_top())saved_cd("");
        }
    }
    button_focus=-1;button_slot=0;
    if(p==PG_SAVED && page!=PG_PLAYER && page!=PG_DETAIL) {
        lib_open();lib_stale=true;
        saved_refresh();saved_sel=0;saved_free=false;saved_new=false;
    }
    if(p==PG_RAW && page!=PG_PLAYER){saved_gen++;saved_refresh();}
    if(p==PG_RECORD)ls_rec_tools_enter();
    /* Opening a capture used up the wait for the next one: back on READ, a
       receiver that is on (or is coming back after a SEND) opens it again. */
    if(p==PG_READ && page!=PG_READ && (rec_watch_enabled() || tx_paused_watch || listen_pending || retune_pending))card_arm();
    page=p;
    if(p==PG_BAND && !rec_watch_scan_busy() && s.scan_result[0])
        snprintf(feedback,sizeof(feedback),"%s",s.scan_result);
}

/* FREQS hands a frequency over the way BAND does: LISTEN HERE, from
   outside. It is run once WATCH's receiver is ready - opening the app
   starts it loading, and a WATCH asked for before then is refused - or
   after LISTEN_IN_US, to say why not. The entry's mode picks the LR2021's
   receiver: OOK off its I/Q, or 2-FSK. */
static uint32_t listen_in;
static int8_t listen_in_fsk = -1;      /* 1 FSK, 0 OOK, -1 as it is */
static ls_rsel_radio_t listen_in_radio=LS_RSEL_NONE;
static int64_t listen_in_since;
#define LISTEN_IN_US 20000000
bool ls_scr_subghz_listen_on(uint32_t hz, const char *mode, ls_rsel_radio_t radio)
{
    for(int i=0;i<ls_app_count();i++)
        if(!strcmp(ls_app_at(i)->id,"subghz")) {
            listen_in=hz;listen_in_since=0;
            listen_in_radio=radio;
            listen_in_fsk=!mode?-1:!strcmp(mode,"FSK")?1:!strcmp(mode,"OOK")?0:-1;
            ls_app_open(i);return true;
        }
    return false;
}
bool ls_scr_subghz_listen(uint32_t hz, const char *mode)
{ return ls_scr_subghz_listen_on(hz,mode,LS_RSEL_NONE); }
static int open_pending;
void ls_scr_subghz_show(int which);
extern const ls_tui_screen_t ls_scr_subghz;
/* SUB-GHZ opens on a radio that is there. A saved CC1101 the keyboard
   turned out not to have, or an SDR since unplugged, left READ asking for
   hardware the board lacks while the LoRa chip, which receives 2-FSK on
   every T-Display, sat idle. Nothing running is ever switched under. */
static void source_fallback(void)
{
    if(rec_watch_enabled() || rec_watch_scan_busy() || rec_watch_learn_busy() || rec_mine || listen_in)return;
    bool gone=ls_rsel_absent(source_radio())!=NULL;
    if(!gone && rec_watch_source()==REC_SOURCE_CC1101) {
        ls_mixrf_status_t cc;ls_mixrf_snapshot(&cc);
        gone=cc.ready && !cc.busy && !cc.cc;
    }
    if(!gone)return;
    ls_rsel_radio_t want=ls_rsel_resolved(LS_RSEL_SUBGHZ_READ);
    if(want==source_radio() || ls_rsel_absent(want)) {
        want=LS_RSEL_NONE;
        static const ls_rsel_radio_t TRY[]={LS_RSEL_SDR_RTL,LS_RSEL_LORA};
        for(unsigned i=0;i<sizeof(TRY)/sizeof(TRY[0]) && want==LS_RSEL_NONE;i++)
            if(!ls_rsel_absent(TRY[i]) && rec_source_of_radio(TRY[i])<REC_SOURCE_COUNT)want=TRY[i];
    }
    if(want!=LS_RSEL_NONE && rec_source_of_radio(want)<REC_SOURCE_COUNT)
        (void)ls_scr_subghz_choose_source(want);
}
static void enter(void)
{
    button_focus=-1;button_slot=0;rec_watch_screen_front(true);rec_watch_start();ls_field_start();ls_field_watch(true);ls_catch_enter();
    /* The capture source is the truth for READ's RADIO button. */
    ls_rsel_track(LS_RSEL_SUBGHZ_READ,source_radio);
    saved_dir[0]=0;lib_plain();saved_marking=saved_picking=false;
    atomic_store(&lib_halt,false);
    rec_watch_set_expander(lib_expand);
    feedback[0]=0;page=PG_MENU;menu_sel=0;menu_cursor=false;pick_follow=true;
    /* The menu's cards say how many recordings and files there are. */
    saved_refresh();
    rem_path[0]=0;rem_stop();rem_scan();
    expert_load();
    source_fallback();
    if(ls_tui_is_square())feedback[0]=0;   /* its home names the radio */
    if(open_pending>=0){const int w=open_pending;open_pending=-1;ls_scr_subghz_show(w);}
    if(listen_in)listen_in_since=esp_timer_get_time();
}
/* Leaving the app is leaving every page: whatever this screen started is
   stopped, through the same three stops a page change uses, and then the
   runtime is told the screen has gone (rec_watch_screen_left), which lets go
   of a sweep, a LEARN or an armed I/Q record whoever started it - each holds
   the LoRa chip in the foreground and kept it from every other app. */
static void leave(void)
{
    burst_leave();
    air_tx_open=air_rx_open=air_visible=false;
    band_stop();waterfall_free();
    raw_stop();
    read_stop();
    rem_stop();rem_save();
    /* A FREQS hand-off still waiting for the receiver is for this visit. */
    listen_in=0;listen_in_since=0;
    rec_watch_screen_left();
    if(tune_radio!=LS_RSEL_NONE) {
        tune_radio=LS_RSEL_NONE;
        if(rec_watch_select_source(tune_old_source))(void)rec_set_freq(tune_old_hz);
    }
    ls_field_watch(false);
    lib_leave();
}

/* ------------------------------------------------------------ the chrome */

/* BACK first, always in the same place; then at most a few controls of the
   page's own; then its ONE primary key. A portrait pane is driven by a
   thumb, so the primary key is a full-width bar along the bottom; a
   landscape pane has no rows to spare and puts it at the end of the top row.
   The count is kept so the bench can hold every page to it. */
static tui_rect page_body;
static rec_hub_status_t bar_rx_now;
static const rec_hub_status_t *bar_rx;
static uint8_t bar_fresh;
static const char *read_mode(void);
static void banner(tui_surface *sf,tui_rect *a,const rec_hub_status_t *rx,uint8_t fresh);
/* The second line of a square face's key: how the thing stands, never its
   letter, which there is no keyboard for. */
static const char *key_note(const ls_btn_t *b,char *out,size_t n)
{
    if(page==PG_IMPORT)return b->value;
    switch(b->key) {
    case 'f': snprintf(out,n,"%.3f",rec_get_freq()/1e6); return out;
    case 'W': return b->value;
    case 'I': return "decode";
    case 'N': return "name";
    case 'X': return "file";
    case 'p': return "keep";
    case 'j': return "log";
    case 'e': return page==PG_PLAYER?"list":b->value;
    case 'd': if(!b->value || b->value[1])return b->value;
              snprintf(out,n,"%d file%s",saved_files,saved_files==1?"":"s"); return out;
    case 'w': if(!b->value || b->value[1])return b->value;
              snprintf(out,n,"%d caught",s.count); return out;
    default:  return b->value && b->value[0] && b->value[1]?b->value:NULL;
    }
}
static void page_keys(tui_surface *sf,tui_rect *a,const char *back,const ls_btn_t *side,int ns,
                      const ls_btn_t *primary,bool with_banner)
{
    ls_btn_t row[8];
    int m=0;
    row[m++]=(ls_btn_t){"BACK",back,'b',false,false};
    for(int i=0;i<ns && m<7-(primary!=NULL);i++)row[m++]=side[i];
    controls_drawn=ns+(primary?1:0);
    if(ls_tui_is_square() && a->h>=14) {
        const uint8_t main_hue=page==PG_RAW?TUI_RED:TUI_GREEN;
        /* BACK is the left edge and SETTINGS the bottom sheet: the row is the
           page's own keys, its main one two keys wide. */
        const ls_btn_t *k[4];
        int n=0;
        const int most=primary?3:4;
        for(int i=0;i<ns && n<most;i++)if(side[i].key!='o' || (primary && ns<2))k[n++]=&side[i];
        if(primary)k[n++]=primary;
        const int units=n+(primary?1:0),y=a->y+a->h-SQUARE_KEY_H;
        for(int i=0;i<n;i++) {
            const bool main_key=k[i]==primary;
            const int x0=a->x+a->w*i/units,x1=main_key?a->x+a->w:a->x+a->w*(i+1)/units;
            thumb_hit[i]=tui_rect_make(x0,y,x1-x0-(i<n-1),SQUARE_KEY_H);
            thumb_key[i]=k[i]->key;
            char note[24];
            square_key(sf,thumb_hit[i],k[i]->key=='f'?"TUNE":k[i]->label,key_note(k[i],note,sizeof(note)),
                       k[i]->dim?TUI_BLUE:main_key?main_hue:i?TUI_CYAN:TUI_YELLOW,k[i]->on);
        }
        const int keys_h=n?SQUARE_KEY_H:0;
        if(primary && m<8)row[m++]=*primary;
        if(!ls_tui_keys_shown())   /* a value that only names its key */
            for(int i=0;i<m;i++)if(row[i].value && row[i].value[0] && !row[i].value[1])row[i].value=NULL;
        ls_btn_bar_raised_slot(sf,tui_rect_make(a->x,a->y,a->w,0),row,m,-1,LS_BTN_SLOT_SCREEN);
        bar_letters(row,m,primary);
        a->h-=keys_h;
        if(with_banner && bar_rx)banner(sf,a,bar_rx,bar_fresh);
        return;
    }
    const bool wide=a->w>a->h*2;
    if(wide && !ls_tui_compact() && ls_tui_keyboard_mode()) {
        ls_btn_clear_hits();
        bar_letters(row,m,primary);bar_hidden=true;button_focus=-1;
        if(with_banner && bar_rx)banner(sf,a,bar_rx,bar_fresh);
        return;
    }
    const bool hero=primary && (page==PG_DETAIL || page==PG_PLAYER || page==PG_RAW);
    const bool beside=hero && a->w>=68 && (wide || ls_tui_compact());
    const bool below=primary && !wide && !beside && a->h>=30 && !ls_tui_compact();
    if(primary && !below && !beside)row[m++]=*primary;
    const int main_w=beside?a->w*7/10:a->w;
    int grid_rows=!wide && !ls_tui_compact() && a->h>=37 && m>2?(m+1)/2:0;
    /* Keep the units and modulation with the frequency on split screens.
       The five controls need two rows when a single equal slot is too narrow. */
    if (wide && !beside && !ls_tui_compact() && a->h>=18 && m>2)
        for (int i=0;i<m;i++)
            if (row[i].key=='f' && row[i].value && (int)strlen(row[i].value)+3>main_w/m)
                grid_rows=2;
    int h=grid_rows?4*grid_rows:wide?(ls_btn_compact_fits(tui_rect_make(a->x,a->y,main_w,3),row,m)?3:4):5;
    if(h>a->h-6)h=a->h>9?3:0;
    if(ls_tui_compact())h=1;
    low_key=0;
    if(h>0) {
        /* Stretched: three keys share the row, they are not three small
           keys in the middle of it. */
        /* BACK by itself is a key at the corner, not a bar across the page. */
        const int bw=m==1?(main_w/2>16?main_w/2:16):main_w;
        const tui_rect bar=tui_rect_make(a->x,a->y,bw<main_w?bw:main_w,h);
        const int focus=button_slot==LS_BTN_SLOT_SCREEN?button_focus:-1;
        if(grid_rows)ls_btn_bar_radio(sf, bar, row, m, focus, LS_BTN_SLOT_SCREEN,
                                      LS_BTN_RADIO_RAISED, grid_rows, NULL);
        else ls_btn_bar_radio(sf, bar, row, m, focus, LS_BTN_SLOT_SCREEN,
                              LS_BTN_RADIO_TRANSPORT, 0, NULL);
        if(beside) {
            const tui_rect key=tui_rect_make(a->x+main_w,a->y,a->w-main_w,h);
            const int focus=button_slot==LS_BTN_SLOT_WATERFALL?button_focus:-1;
            const uint8_t hue=page==PG_RAW?TUI_RED:TUI_GREEN;
            ls_btn_bar_radio(sf, key, primary, 1, focus, LS_BTN_SLOT_WATERFALL,
                             LS_BTN_RADIO_RAISED, 1, &hue);
            low_key=primary->key;
        }
        bar_n=m<(int)sizeof(bar_keys)?m:(int)sizeof(bar_keys);
        for(int i=0;i<bar_n;i++)bar_keys[i]=row[i].key;
        a->y+=h;a->h-=h;
        if(ls_dui_desk() && h==1 && a->w>40){a->x++;a->w-=2;}   /* a desk page: a cell off the frame under its toolbar */
    }
    if(below) {
        const int ph=a->h>=44?7:5;
        const tui_rect key=tui_rect_make(a->x,a->y+a->h-ph,a->w,ph);
        const int focus=button_slot==LS_BTN_SLOT_WATERFALL?button_focus:-1;
        if(hero) {
            const uint8_t hue=page==PG_RAW?TUI_RED:TUI_GREEN;
            ls_btn_bar_radio(sf, key, primary, 1, focus, LS_BTN_SLOT_WATERFALL,
                             LS_BTN_RADIO_RAISED, 1, &hue);
        } else ls_btn_bar_radio(sf, key, primary, 1, focus, LS_BTN_SLOT_WATERFALL,
                                LS_BTN_RADIO_TRANSPORT, 0, NULL);
        low_key=primary->key;
        a->h-=ph;
    }
    if(with_banner && bar_rx)banner(sf,a,bar_rx,bar_fresh);
}

static void banner(tui_surface *sf,tui_rect *a,const rec_hub_status_t *rx,uint8_t fresh)
{
    if(a->h<20)return;
    if (s.enabled && !listening_since) listening_since = esp_timer_get_time();
    if (!s.enabled) listening_since = 0;
    /* Inset by a column each side: the pane's edge columns belong to the
       frame around the screen. */
    state_banner(sf,tui_rect_make(a->x+1,a->y,a->w-2,2),&s,rx,esp_timer_get_time(),fresh);
    a->y+=2;a->h-=2;
}

/* SETTINGS, on every page: that page's own list (subghz_options), so the
   radio, how it listens and how hard it sends are changed where they are
   used, not from a card on the menu. */
static ls_btn_t settings_key(const char *what)
{
    return (ls_btn_t){"SETTINGS",what,'o',false,false};
}
/* The frequency as a key: what it is tuned to and how it listens, and a tap
   opens the presets. */
static ls_btn_t freq_key(void)
{
    static char text[32];
    snprintf(text,sizeof(text),"%.3f MHz %s",rec_get_freq()/1e6,read_mode());
    return (ls_btn_t){"FREQUENCY",text,'f',false,disabled_reason('f')!=NULL};
}

/* ------------------------------------------------------------------ MENU */

#define MENU_N 7
/* Each place as SET draws its cards: its own colour, its own picture, what
   it is for, and how it stands now. */
static const struct { const char *name,*what,*brief; sg_page_t to; uint8_t hue; int icon; } MENU[MENU_N]={
    {"READ","Decode a remote it knows","Decode remotes",PG_READ,TUI_GREEN,LS_ICON_SUBGHZ},
    {"RECORD RAW","Capture one burst","Capture one burst",PG_RAW,TUI_RED,LS_ICON_RECORD},
    {"SAVED","Captures and .sub files","Captures, .sub",PG_SAVED,TUI_YELLOW,LS_ICON_FILES},
    {"FREQUENCY ANALYZER","Find a remote's frequency","Find the frequency",PG_BAND,TUI_MAGENTA,LS_ICON_SWEEP},
    {"SETTINGS","Radio, TX power, expert","Radio, TX, expert",PG_MENU,TUI_BLUE,LS_ICON_GEAR},
    {"LAST CAPTURE","Its capture card","Open capture",PG_DETAIL,TUI_CYAN,LS_ICON_SUBGHZ},
    {"REMOTES","Build your own from saved signals","Build your own",PG_REMOTES,TUI_MAGENTA,LS_ICON_NONE},
};
#define MENU_KEY(i) ((i)==6?8:(i)+1)     /* 7 is the 2.4 GHz burst */
static tui_rect menu_hit[MENU_N+1];     /* and a square face's RADIO */
static void draw_menu_square(tui_surface *sf,tui_rect a);
static const ls_opt_ctx_t *subghz_options(void);
static void menu_open(int i)
{
    if(i==MENU_N){action('r');return;}
    if(i<0 || i>=MENU_N)return;
    menu_sel=i;
    if(i==5)action('6');
    else if(MENU[i].to==PG_MENU)action('o');
    else {
        go(MENU[i].to);
        if(i==0)read_listen();
    }
}
static int rem_listed;
/* The card's lines under its name: how this place stands right now. */
/* A card narrower than the full sentences (landscape's three across) says
   the same in fewer words rather than losing the ends of them. */
static int menu_facts(int i,char out[3][64],bool brief)
{
    const char *radio=source_name();
    switch(i) {
    case 0:
        snprintf(out[0],64,brief?"%.3f %s":"%.3f MHz %s",rec_get_freq()/1e6,read_mode());
        snprintf(out[1],64,brief?"%s":"on %s",radio);
        return 2;
    case 1:
        snprintf(out[0],64,"Next burst to .sub");
        snprintf(out[1],64,saved_files==1?"1 recording":"%d recordings",saved_files);
        return 2;
    case 2:
        snprintf(out[0],64,s.count==1?"1 capture":"%d captures",s.count);
        snprintf(out[1],64,brief?"%d files":saved_files==1?"1 file on the card":"%d files on the card",saved_files);
        return 2;
    case 3:
        snprintf(out[0],64,brief?"around %.3f":"sweeps around %.3f MHz",rec_get_freq()/1e6);
        snprintf(out[1],64,brief?"finds go to READ":"then hands the find to READ");
        return 2;
    case 6:
        snprintf(out[0],64,rem_listed==1?"1 remote":"%d remotes",rem_listed);
        return 1;
    case 5:
        snprintf(out[0],64,"%s",last_raw[0] || s.count?"Ready":"Nothing captured yet");
        return 1;
    default:
        snprintf(out[0],64,brief?"%s":"radio  %s",radio);
        snprintf(out[1],64,brief?"TX %s":"TX power  %s",TX_STEP_NAME(tx_step));
        return 2;
    }
}
/* One place, as SET draws a card: the frame and a chip with its number and
   name in its colour, its picture, what it is for, how it stands, and a
   '>' for "this opens". Running, the chip on the right says what it is
   doing; chosen with the keys, the card is shaded in its colour. */
static void menu_icon(tui_surface *sf,tui_rect in,int x,int y,int i,uint8_t ink)
{
    if(MENU[i].icon!=LS_ICON_NONE){ls_icon_draw(sf,in,x,y,MENU[i].icon,ink);return;}
    emblem_dots(sf,in,x,y,REMOTES_ART[0],LS_ICON_COLS*2,LS_ICON_ROWS*3,MENU[i].hue);
}
static void menu_item(tui_surface *sf,tui_rect r,int i,const char *state,bool on,bool focus)
{
    const uint8_t hue=MENU[i].hue,hi=(uint8_t)(hue|TUI_BRIGHT);
    ls_panel_box(sf,r,NULL,focus || on?hi:hue);
    char line[64];
    if(ls_tui_keys_shown())snprintf(line,sizeof(line)," %d %s ",MENU_KEY(i),MENU[i].name);
    else snprintf(line,sizeof(line)," %s ",MENU[i].name);
    tui_put_str(sf,r,r.x+1,r.y,line,ls_ink(LS_INK_CAPTION,TUI_ATTR(TUI_BLACK,hi)));
    if(r.h>=3)tui_put_char(sf,r,r.x+r.w-2,r.y+r.h/2,'>',ls_ink_hue(TUI_ATTR(hi,TUI_BLACK)));
    const tui_rect in=tui_rect_make(r.x+1,r.y+1,r.w-3,r.h-2);
    ls_fill_dither(sf,in,focus?LS_DITHER_MEDIUM:LS_DITHER_LIGHT,on?TUI_GREEN:hue);
    if(state && state[0]) {
        snprintf(line,sizeof(line)," %s ",state);
        const int x=r.x+r.w-1-(int)strlen(line);
        if(x>r.x+(int)strlen(MENU[i].name)+6)
            tui_put_str(sf,r,x,r.y,line,TUI_ATTR(TUI_BLACK,(on?TUI_GREEN:TUI_YELLOW)|TUI_BRIGHT));
    }
    int tx=in.x+1,ty=in.y,tw=in.w-1,th=in.h;
    if(in.h>=LS_ICON_ROWS && in.w>=LS_ICON_COLS+20) {
        menu_icon(sf,in,in.x+1,in.y+(in.h-LS_ICON_ROWS)/2,i,ls_ink_hue(TUI_ATTR(hi,TUI_BLACK)));
        tx=in.x+LS_ICON_COLS+3;tw=in.x+in.w-tx;
    } else if(in.h>=LS_ICON_ROWS+3 && in.w>=LS_ICON_COLS+2) {
        menu_icon(sf,in,in.x+(in.w-LS_ICON_COLS)/2,in.y,i,ls_ink_hue(TUI_ATTR(hi,TUI_BLACK)));
        ty=in.y+LS_ICON_ROWS;th=in.h-LS_ICON_ROWS;
    }
    if(tw<6 || th<1)return;
    char facts[3][64];
    bool brief=tw<(int)strlen(MENU[i].what);
    int nf=menu_facts(i,facts,brief);
    for(int k=0;k<nf && !brief;k++)brief=(int)strlen(facts[k])>tw;
    if(brief)nf=menu_facts(i,facts,true);
    /* The text block is centred on the picture, as it is on SET's cards. */
    const int lines=1+nf<th?1+nf:th;
    int y=ty+(th-lines)/2;
    tui_rect lens;
    while(ls_tui_cutout(&lens) && y>=lens.y && y<lens.y+lens.h && lens.x+lens.w>tx && lens.x<tx+tw && y+lines<ty+th)y++;
    const tui_rect clip=tui_rect_make(tx,ty,tw,th);
    const char *desc=brief?MENU[i].brief:MENU[i].what;
    if((int)strlen(desc)<=tw)tui_put_str(sf,clip,tx,y++,desc,LS_ATTR_DIM);
    for(int k=0;k<nf && y<ty+th;k++) {
        if((int)strlen(facts[k])<=tw)
            tui_put_str(sf,clip,tx,y++,facts[k],k==0?TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK):ls_ink_hue(TUI_ATTR(hue,TUI_BLACK)));
    }
}
#if LS_TUI_HAS_COMPACT
/* The menu in a desk window: the five places as the rows of a list in a
   well, each with its number, what it is for and how it stands. A click
   opens one; the arrows and Enter do too. */
static void draw_menu_desk(tui_surface *sf,tui_rect a)
{
    page_body=a;
    const bool sweeping=rec_watch_scan_busy() && !rec_watch_learn_busy();
    char count[16],line[160],facts[3][64];
    snprintf(count,sizeof(count),"%d",s.count);
    const char *state[MENU_N]={
        rec_watch_learn_busy()?"learning":s.enabled?"listening":NULL,
        rec_mine?"armed":NULL,
        saved_new?"new":s.count?count:NULL,
        sweeping?"sweeping":ls_catch_running()?"catch":NULL,
        NULL};
    const tui_rect in=ls_dui_well(sf,tui_rect_make(a.x+1,a.y,a.w-2,a.h),"Sub-GHz");
    const int nw=22,ww=in.w>=90?27:0;
    tui_put_str(sf,in,in.x+1,in.y,"Name",LS_ATTR_DIM);
    if(ww)tui_put_str(sf,in,in.x+1+nw,in.y,"For",LS_ATTR_DIM);
    tui_put_str(sf,in,in.x+1+nw+ww,in.y,"Now",LS_ATTR_DIM);
    for(int i=0;i<MENU_N;i++) {
        const int y=in.y+2+i*2;
        menu_hit[i]=tui_rect_make(0,0,0,0);
        if(y>=in.y+in.h)continue;
        menu_hit[i]=tui_rect_make(in.x,y,in.w,1);
        const bool on=i==menu_sel && menu_cursor;
        const uint8_t band=ls_dui_line(sf,menu_hit[i],on,true);
        const uint8_t hue=MENU[i].hue;
        snprintf(line,sizeof(line),"%d %s",MENU_KEY(i),MENU[i].name);
        tui_put_str(sf,in,in.x+1,y,line,band?band:ls_ink_hue(TUI_ATTR(hue|TUI_BRIGHT,TUI_BLACK)));
        if(ww)tui_put_str(sf,tui_rect_make(in.x+1+nw,y,ww-1,1),in.x+1+nw,y,MENU[i].what,band?band:LS_ATTR_DIM);
        const int nf=menu_facts(i,facts,false);
        snprintf(line,sizeof(line),"%s%s%s",facts[0],nf>1?", ":"",nf>1?facts[1]:"");
        const int sx=in.x+in.w-12;
        tui_put_str(sf,tui_rect_make(in.x+1+nw+ww,y,sx-(in.x+1+nw+ww)-1,1),in.x+1+nw+ww,y,line,
                    band?band:ls_ink(LS_INK_TEXT,TUI_ATTR(TUI_WHITE,TUI_BLACK)));
        if(state[i])tui_put_str(sf,in,sx,y,state[i],band?band:ls_ink(LS_INK_GOOD,TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)));
    }
    controls_drawn=0;
    ls_tui_status_set(feedback[0]?feedback:NULL,NULL);
}
#endif
static void draw_menu(tui_surface *sf,tui_rect a)
{
#if LS_TUI_HAS_COMPACT
    if(ls_dui_desk()){draw_menu_desk(sf,a);return;}
#endif
    if(ls_tui_is_square()){draw_menu_square(sf,a);return;}
    const bool wide=a.w>a.h*2;
    const int cols=wide?(a.w>=96?3:2):1;
    const int rows=(MENU_N+cols-1)/cols;
    tui_rect body=tui_rect_make(a.x+1,a.y,a.w-2,a.h-1);
    page_body=a;
    /* The items share the pane: a menu of five is five large targets, not a
       short list at the top of an empty screen. */
    int ih=body.h/rows;
    const int gap=ih>=6?1:0;
    ih-=gap;
    if(ih>12)ih=12;
    if(ih<3)ih=3;
    const bool sweeping=rec_watch_scan_busy() && !rec_watch_learn_busy();
    char count[16];
    snprintf(count,sizeof(count),"%d",s.count);
    const char *state[MENU_N]={
        rec_watch_learn_busy()?"LEARNING":s.enabled?"LISTENING":NULL,
        rec_mine?"ARMED":NULL,
        saved_new?"NEW":s.count?count:NULL,
        sweeping?"SWEEPING":ls_catch_running()?"CATCH":NULL,
        NULL};
    const bool on[MENU_N]={s.enabled || rec_watch_learn_busy(),rec_mine,false,sweeping || ls_catch_running(),false};
    for(int i=0;i<MENU_N;i++) {
        const int c=i%cols,r=i/cols,across=r<rows-1?cols:MENU_N-r*cols;   /* the last row fills its width */
        menu_hit[i]=ls_key_slot(tui_rect_make(body.x,body.y+r*(ih+gap),body.w,ih),across,c);
        if(menu_hit[i].y+ih>body.y+body.h){menu_hit[i]=tui_rect_make(0,0,0,0);continue;}
        menu_item(sf,menu_hit[i],i,state[i],on[i],i==menu_sel && menu_cursor);
    }
    controls_drawn=0;
    if(ls_tui_compact()) ls_tui_status_set(feedback[0]?feedback:NULL,NULL);   /* desk: the status bar */
    else ls_safe_line(sf,a,a.y+a.h-1,feedback,LS_ATTR_DIM);
}

/* ------------------------------------------------------------ ON THE AIR */

/* AIR renders the replay worker's snapshot. Unsent columns stay dim;
   completed SEND and READ snapshots are frozen until dismissed. */
enum { AIR_PRE, AIR_SYNC, AIR_LEN, AIR_DATA, AIR_CRC };
static const uint8_t AIR_HUE[]={TUI_YELLOW,TUI_MAGENTA,TUI_BLUE,TUI_GREEN,TUI_CYAN};
static const char *const AIR_NAME[]={"PRE","SYNC","LEN","DATA","CRC"};
static const uint8_t AIR_RAINBOW[]={TUI_RED,TUI_YELLOW,TUI_GREEN,TUI_CYAN,TUI_BLUE,TUI_MAGENTA};
static EXT_RAM_BSS_ATTR rec_air_t air_view;
/* The signal runs through lanes, one under the other, and a finger carries
   them: what is drawn starts at lane air_first. */
static struct {
    uint32_t seq;
    int first,lanes,rows,zoom;
    bool touched;               /* a finger or a key has it: it no longer follows the send */
    tui_rect glass,strip;
    ls_drag_scroll_t drag;
} air_at;
static const char *const AIR_ZOOM[]={"1X","2X","4X","ALL"};
static void air_lane(int to)
{
    const int last=air_at.lanes>air_at.rows?air_at.lanes-air_at.rows:0;
    air_at.first=to>last?last:to<0?0:to;
    air_at.touched=true;
}
static void air_zoom_next(void)
{
    const int at=air_at.first,was=air_at.lanes;
    air_at.zoom=(air_at.zoom+1)%4;
    /* About the same moment stays at the top; the next frame clamps it. */
    static const uint8_t TIMES[]={1,2,4,1};
    const int from=TIMES[(air_at.zoom+3)%4],to=TIMES[air_at.zoom];
    air_at.first=air_at.zoom==3 || !was?0:at*to/from;
    air_at.touched=true;
}

static unsigned air_field(const rec_air_t *v,unsigned b)
{
    if(b<v->pre_bits)return AIR_PRE;
    b-=v->pre_bits;
    if(b<v->sync_bits)return AIR_SYNC;
    const unsigned k=(b-v->sync_bits)/8u;
    if(v->crc && k+2>=v->nbytes)return AIR_CRC;
    return v->length_byte && !k?AIR_LEN:AIR_DATA;
}

static bool air_bit(const rec_air_t *v,unsigned b)
{
    if(b<v->pre_bits)return !(b&1u);
    b-=v->pre_bits;
    if(b<v->sync_bits)return (v->sync>>(31u-b))&1u;
    b-=v->sync_bits;
    return (v->bytes[b/8u]>>(7u-b%8u))&1u;
}

static void air_chip(tui_surface *sf,tui_rect r,int x,int y,const char *text,uint8_t hue)
{
    tui_put_str(sf,r,x,y,text,TUI_ATTR(TUI_BLACK,hue|TUI_BRIGHT));
}

/* Field headings and bytes are aligned in columns. More payload bytes wrap
   below DATA, so a narrow screen can still show the complete packet. */
static int air_fields(tui_surface *sf,tui_rect r,int y,const rec_air_t *v)
{
    const unsigned crc=v->crc && v->nbytes>=2?2:0;
    const unsigned len=v->length_byte && v->nbytes>crc?1:0;
    const unsigned data=v->nbytes-crc-len;
    const unsigned count[]={v->pre_bits/8u,v->sync_bits/8u,len,data,crc};
    int w[]={7,10,7,r.w-33,9};
    const unsigned bits[]={v->pre_bits,v->sync_bits,8*len,8*data,8*crc};
    const unsigned total=v->pre_bits+v->sync_bits+8u*v->nbytes;
    if(total) {
        int aligned[5],last=0;
        unsigned at=0;
        bool fit=true;
        for(unsigned f=0;f<5;f++) {
            at+=bits[f];
            const int end=(int)(at*(unsigned)r.w/total);
            aligned[f]=end-last;
            if(aligned[f]<(f==AIR_DATA?8:w[f]))fit=false;
            last=end;
        }
        if(fit)memcpy(w,aligned,sizeof(w));
    }
    char text[112];
    int x=r.x;
    for(unsigned f=0;f<5;f++) {
        snprintf(text,sizeof(text),"%s %uB",AIR_NAME[f],count[f]);
        air_chip(sf,r,x,y,text,AIR_HUE[f]);
        x+=w[f];
    }
    snprintf(text,sizeof(text),"%s",v->pre_bits?"AA...":"--");
    air_chip(sf,r,r.x,y+1,text,AIR_HUE[AIR_PRE]);
    if(v->sync_bits)
        snprintf(text,sizeof(text),"%0*lX",(v->sync_bits+3)/4,(unsigned long)(v->sync>>(32-v->sync_bits)));
    else snprintf(text,sizeof(text),"--");
    air_chip(sf,r,r.x+w[AIR_PRE],y+1,text,AIR_HUE[AIR_SYNC]);
    if(len)snprintf(text,sizeof(text),"%02X",v->bytes[0]);
    else snprintf(text,sizeof(text),"--");
    air_chip(sf,r,r.x+w[AIR_PRE]+w[AIR_SYNC],y+1,text,AIR_HUE[AIR_LEN]);
    if(crc)snprintf(text,sizeof(text),"%02X%02X %s",v->bytes[v->nbytes-2],v->bytes[v->nbytes-1],v->crc_bad?"BAD":"OK");
    else snprintf(text,sizeof(text),"--");
    air_chip(sf,r,r.x+r.w-w[AIR_CRC],y+1,text,v->crc_bad?TUI_RED:AIR_HUE[AIR_CRC]);

    const int dx=r.x+w[AIR_PRE]+w[AIR_SYNC]+w[AIR_LEN];
    if(!data)air_chip(sf,r,dx,y+1,"--",AIR_HUE[AIR_DATA]);
    for(unsigned k=0;k<data && y+1<r.y+r.h-1;) {
        const int start=y==r.y?dx:r.x;
        const int room=y==r.y?w[AIR_DATA]-1:r.w;
        unsigned take=(unsigned)(room+1)/3;
        if(take>data-k)take=data-k;
        if(!take){y++;continue;}
        if(take>sizeof(text)/3)take=sizeof(text)/3;
        for(unsigned i=0;i<take;i++)
            snprintf(text+3*i,sizeof(text)-3*i,"%02X%s",v->bytes[len+k+i],i+1<take?" ":"");
        air_chip(sf,r,start,y+1,text,AIR_HUE[AIR_DATA]);
        k+=take;
        if(k<data)y++;
    }
    return y+2;
}

static uint32_t air_elapsed(const rec_air_t *v,bool settled)
{
    const int64_t age=esp_timer_get_time()-v->start_us;
    const uint32_t active=age>=v->active_us?v->active_us:age>0?(uint32_t)age:0;
    const uint64_t played=(uint64_t)v->played_us+active;
    return settled || played>=v->dur_us?v->dur_us:(uint32_t)played;
}

static unsigned air_repeat(const rec_air_t *v,uint32_t elapsed)
{
    if(v->kind!=REC_AIR_OOK)return v->repeat?v->repeat:1;
    unsigned i=1;
    while(i<v->repeats && i<sizeof(v->repeat_starts)/sizeof(v->repeat_starts[0]) &&
          elapsed>=v->repeat_starts[i])i++;
    return i;
}

/* What the signal does from t0 to t1: bit 0 off or the lower tone, bit 1 on or
   the upper one. The walk only goes forward; start another to go back. */
typedef struct { unsigned edge; uint64_t at; } air_walk_t;
static bool air_is_packet(const rec_air_t *v){return v->kind==REC_AIR_PACKET && v->baud;}
static unsigned air_units(const rec_air_t *v)
{
    return air_is_packet(v)?v->pre_bits+v->sync_bits+8u*v->nbytes:v->sampled?v->nedges:0;
}
static unsigned air_levels(const rec_air_t *v,air_walk_t *w,uint64_t t0,uint64_t t1)
{
    const uint64_t dur=v->dur_us?v->dur_us:1;
    unsigned got=0;
    if(t1<=t0)t1=t0+1;
    if(t0>=dur)return 0;
    const unsigned units=air_units(v);
    if(units) {
        const bool packet=air_is_packet(v);
        unsigned i=(unsigned)(t0*units/dur),end=(unsigned)((t1*units-1)/dur);
        if(end>=units)end=units-1;
        for(;i<=end && got!=3;i++)got|=(packet?air_bit(v,i):v->edge[i]>0)?2:1;
        return got;
    }
    while(w->edge<v->nedges && w->at+pulse_us(v->edge[w->edge])<=t0)w->at+=pulse_us(v->edge[w->edge++]);
    uint64_t at=w->at;
    for(unsigned i=w->edge;i<v->nedges && at<t1 && got!=3;i++) {
        got|=v->edge[i]>0?2:1;
        at+=pulse_us(v->edge[i]);
    }
    return got;
}
/* A pulse's width under it, a packet's bit under each: where there is room. */
static void air_labels(tui_surface *sf,tui_rect r,const rec_air_t *v,int lane,int y,uint64_t cell_ns,uint32_t elapsed)
{
    char text[12];
    const uint64_t lane_ns=cell_ns*(unsigned)r.w,from=lane_ns*(unsigned)lane;
    const unsigned units=air_units(v);
    const bool packet=air_is_packet(v);
    if(units && !packet)return;
    uint64_t at=0;
    for(unsigned i=0;i<(packet?units:v->nedges);i++) {
        const uint64_t us=packet?0:pulse_us(v->edge[i]);
        const uint64_t a=packet?(uint64_t)i*v->dur_us*1000/units:at*1000;
        const uint64_t b=packet?(uint64_t)(i+1)*v->dur_us*1000/units:(at+us)*1000;
        at+=us;
        if(b<=from)continue;
        if(a>=from+lane_ns)break;
        const int x0=a<=from?0:(int)((a-from+cell_ns/2)/cell_ns);
        int x1=(int)((b-from+cell_ns/2)/cell_ns);
        if(x1>r.w)x1=r.w;
        const bool high=packet?air_bit(v,i):v->edge[i]>0;
        if(packet)snprintf(text,sizeof(text),"%d",high);
        else snprintf(text,sizeof(text),"%lu",(unsigned long)us);
        const int n=(int)strlen(text);
        if(x1-x0<n+(packet?0:1))continue;
        const uint8_t ink=a>=(uint64_t)elapsed*1000?LS_ATTR_DIM:
                          packet?signal_ink(AIR_HUE[air_field(v,i)]):high?TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK):LS_ATTR_DIM;
        tui_put_str(sf,r,r.x+x0+(x1-x0-n)/2,y,text,ink);
    }
}
/* One run of the signal as a square wave in dots, two across a cell, in the
   rainbow or a packet's field inks. What has not gone out yet is grey. */
static void air_dots(tui_surface *sf,tui_rect r,const rec_air_t *v,uint32_t elapsed,uint64_t from_ns,uint64_t cell_ns,int turn)
{
    const uint32_t dur=v->dur_us?v->dur_us:1;
    const bool packet=air_is_packet(v);
    const unsigned units=air_units(v);
    air_walk_t walk={0};
    unsigned was=from_ns>=1000?air_levels(v,&walk,from_ns/1000-1,from_ns/1000):0;
    for(int x=0;x<r.w;x++) {
        const uint64_t ns=from_ns+(unsigned)x*cell_ns,t=ns/1000;
        if(t>=dur)break;
        uint8_t dot[2];
        for(unsigned k=0;k<2;k++) {
            const unsigned got=air_levels(v,&walk,(ns+k*cell_ns/2)/1000,(ns+(k+1)*cell_ns/2)/1000);
            dot[k]=(uint8_t)(got && was && was!=3 && got!=was?3:got);   /* a change between two dots has its upright too */
            was=got;
        }
        const uint8_t hue=packet?AIR_HUE[air_field(v,(unsigned)(t*units/dur))]:AIR_RAINBOW[(x*6/r.w+turn)%6];
        for(int y=0;y<r.h;y++) {
            const int bits=subghz_wave_cell(dot[0],dot[1],y,r.h);
            if(bits)ls_braille_put(sf,r,r.x+x,r.y+y,(int16_t)(0x2800+bits),t<elapsed?signal_ink(hue):LS_ATTR_DIM);
        }
    }
}
static void air_wave(tui_surface *sf,tui_rect r,const rec_air_t *v,uint32_t elapsed,uint64_t cell_ns,int lane_h)
{
    const int words=lane_h>=6?2:lane_h>=4?1:0;
    for(int k=0;k<air_at.rows && air_at.first+k<air_at.lanes;k++) {
        const int lane=air_at.first+k,top=r.y+k*lane_h;
        air_dots(sf,tui_rect_make(r.x,top,r.w,lane_h-words),v,elapsed,cell_ns*(unsigned)r.w*(unsigned)lane,cell_ns,lane);
        if(words)air_labels(sf,r,v,lane,top+lane_h-words,cell_ns,elapsed);
    }
}
/* All of it in two rows, and under it which part is above. */
static void air_overview(tui_surface *sf,tui_rect r,const rec_air_t *v,uint32_t elapsed,uint64_t cell_ns)
{
    const uint32_t dur=v->dur_us?v->dur_us:1;
    const int rows=r.h-2;
    if(rows>0)air_dots(sf,tui_rect_make(r.x,r.y,r.w,rows),v,elapsed,0,(uint64_t)dur*1000/(unsigned)r.w+1,0);
    const uint64_t lane_ns=cell_ns*(unsigned)r.w;
    const int axis=r.y+rows;
    int a=(int)(lane_ns*(unsigned)air_at.first*r.w/1000/dur),b=(int)(lane_ns*(unsigned)(air_at.first+air_at.rows)*r.w/1000/dur);
    if(b>r.w)b=r.w;
    if(a>=b)a=b>0?b-1:0;
    const bool all=air_at.lanes<=air_at.rows;
    for(int x=0;x<r.w;x++) {
        const bool in=!all && x>=a && x<b;
        tui_put_char(sf,r,r.x+x,axis,in?x==a?'[':x==b-1?']':'=':'-',in?signal_ink(TUI_YELLOW):LS_ATTR_DIM);
    }
    air_chip(sf,r,r.x+(int)((uint64_t)elapsed*(r.w-1)/dur),axis,"^",TUI_YELLOW);
    char right[24],mid[24];
    snprintf(right,sizeof(right),"%.2f ms",dur/1000.);
    put_lr(sf,r,axis+1,"0 ms",right,signal_ink(TUI_CYAN),signal_ink(TUI_CYAN));
    if(all)snprintf(mid,sizeof(mid),"%.2f",dur/2000.);
    else snprintf(mid,sizeof(mid),"%.1f - %.1f",lane_ns*(unsigned)air_at.first/1e6,
                  lane_ns*(unsigned)(air_at.first+air_at.rows)/1e6>dur/1000.?dur/1000.:lane_ns*(unsigned)(air_at.first+air_at.rows)/1e6);
    air_chip(sf,r,r.x+(r.w-(int)strlen(mid))/2,axis+1,mid,all?TUI_CYAN:TUI_YELLOW);
}

static void air_ribbon(tui_surface *sf,tui_rect r,const rec_air_t *v,uint32_t elapsed,unsigned repeat)
{
    char line[112],right[48];
    const bool packet=air_is_packet(v);
    const uint32_t dur=v->dur_us?v->dur_us:1;
    snprintf(line,sizeof(line)," %s %.4f MHz ",v->tx?"TX":"RX",v->freq_hz/1e6);
    air_chip(sf,r,r.x,r.y,line,v->tx?TUI_RED:TUI_GREEN);
    if(v->tx)snprintf(right,sizeof(right)," %d dBm  %u/%u ",v->dbm,repeat,v->repeats?v->repeats:1);
    else snprintf(right,sizeof(right)," %s ",packet?"PACKET":v->kind==REC_AIR_OOK?"OOK":"2-FSK");
    air_chip(sf,r,r.x+r.w-(int)strlen(right),r.y,right,TUI_CYAN);

    int y=r.y+(r.h>=18?2:1);
    if(packet)snprintf(line,sizeof(line),"%lu bd / +/-%.1f kHz / %.2f ms",
                       (unsigned long)v->baud,v->dev_hz/1000.,dur/1000.);
    else snprintf(line,sizeof(line),"%s / %lu pulses / %.2f ms",v->kind==REC_AIR_OOK?"OOK":"2-FSK",
                  (unsigned long)(v->pulses?v->pulses:v->nedges),dur/1000.);
    tui_put_str(sf,r,r.x,y++,line,signal_ink(TUI_CYAN));
    if(!packet) {
        snprintf(line,sizeof(line),"Shortest %lu us / longest %lu us",
                 (unsigned long)v->shortest_us,(unsigned long)v->longest_us);
        tui_put_str(sf,r,r.x,y++,line,signal_ink(TUI_MAGENTA));
    }
    const int field_rows=packet?2+(v->nbytes*3+r.w-1)/r.w:0;
    const int room=r.y+r.h-y-field_rows;
    const int strip=room>=14?5:room>=8?3:2;
    if(room>=18)y++;
    const int h=r.y+r.h-y-field_rows-strip-(room>=14);
    air_at.glass=air_at.strip=tui_rect_make(0,0,0,0);
    if(h<2)return;
    air_at.glass=tui_rect_make(r.x,y,r.w,h);
    air_at.rows=h/8>0?h/8:1;
    const int lane_h=h/air_at.rows;
    if(air_at.seq!=v->seq){air_at.seq=v->seq;air_at.first=air_at.zoom=0;air_at.touched=false;}

    /* 1X is two cells for the shortest pulse, and at most eight screens. */
    const unsigned units=air_units(v);
    uint32_t least=units?dur/units:v->shortest_us;
    if(!least)least=1;
    const uint64_t all=((uint64_t)dur*1000+(unsigned)(r.w*air_at.rows)-1)/(unsigned)(r.w*air_at.rows);
    uint64_t cell=(uint64_t)least*500;
    if(cell<all/8)cell=all/8;
    if(cell>all || air_at.zoom==3)cell=all;
    if(air_at.zoom==1 || air_at.zoom==2)cell/=air_at.zoom==1?2:4;
    if(!cell)cell=1;
    const uint64_t lane_ns=cell*(unsigned)r.w;
    air_at.lanes=(int)(((uint64_t)dur*1000+lane_ns-1)/lane_ns);
    if(!air_at.touched)          /* it follows the send, and is at its start again once sent */
        air_at.first=elapsed<dur?(int)((uint64_t)elapsed*1000/lane_ns)/air_at.rows*air_at.rows:0;
    const int last=air_at.lanes>air_at.rows?air_at.lanes-air_at.rows:0;
    if(ls_drag_scroll(&air_at.drag,air_at.glass,lane_h,&air_at.first,air_at.lanes,air_at.rows))air_at.touched=true;
    if(air_at.first>last)air_at.first=last;
    if(air_at.first<0)air_at.first=0;
    air_wave(sf,air_at.glass,v,elapsed,cell,lane_h);
    air_at.strip=tui_rect_make(r.x,y+h+(room>=14),r.w,strip);
    air_overview(sf,air_at.strip,v,elapsed,cell);
    if(packet) {
        const int fy=air_at.strip.y+strip;
        air_fields(sf,tui_rect_make(r.x,fy,r.w,r.y+r.h-fy),fy,v);
    }
}

/* The acknowledgement comes from the worker, never from the progress clock. */
static bool air_panel(tui_surface *sf,tui_rect body,bool tx)
{
    if(!air_mode || (tx?!air_tx_open:!air_rx_open) || body.w<38 || body.h<13)return false;
    const bool have=rec_watch_air(tx,&air_view) && (!tx || air_view.seq!=air_tx_press);
    const bool pending=tx && tx_busy();
    const bool failed=tx && !pending && !tx_sent_ok();
    if(!tx && !have)return false;
    air_visible=true;
    page_box(sf,body,failed?"NOT SENT":"ON THE AIR",failed?TUI_RED:tx?TUI_MAGENTA:TUI_CYAN);
    const int kh=body.h>=32?4:body.h>=18?3:2;
    tui_rect in=tui_rect_make(body.x+2,body.y+1,body.w-4,body.h-3-kh);
    air_at.glass=air_at.strip=tui_rect_make(0,0,0,0);
    char line[160];
    const uint32_t elapsed=have?air_elapsed(&air_view,!pending):0;
    const unsigned repeat=have?air_repeat(&air_view,elapsed):0;
    if(have && !failed)air_ribbon(sf,in,&air_view,elapsed,repeat);
    if(failed) {
        const char *reason=tx_result[0]?tx_result:"Send failed";
        for(int y=in.y;*reason && y<in.y+in.h;y++) {
            snprintf(line,sizeof(line),"%.*s",in.w,reason);
            air_chip(sf,in,in.x,y,line,TUI_RED);
            reason+=strlen(line);
        }
    } else if(pending && !have) {
        rec_watch_replay_status(line,sizeof(line));
        air_chip(sf,in,in.x,in.y,tx_pend_kind || !line[0]?"Waiting for the radio":line,TUI_YELLOW);
    }
    if(!failed) {
        if(!tx)snprintf(line,sizeof(line),"READ / LAST HEARD");
        else if(pending && have)snprintf(line,sizeof(line),"REPEAT %u/%u",repeat,air_view.repeats);
        else if(pending)snprintf(line,sizeof(line),"PREPARING");
        else if(have)snprintf(line,sizeof(line),"SENT x%u at %d dBm",repeat,air_view.dbm);
        else snprintf(line,sizeof(line),"%s",tx_result);
        air_chip(sf,body,in.x,body.y+body.h-2-kh,line,pending?TUI_YELLOW:TUI_GREEN);
    }
    const ls_btn_t under[]={{"DISMISS",kh>2?"SPACE":NULL,' ',false,false},{"ZOOM",kh>2?AIR_ZOOM[air_at.zoom]:NULL,'z',air_at.zoom!=0,false}};
    ls_btn_bar_radio(sf, tui_rect_make(in.x,body.y+body.h-1-kh,in.w,kh), under, have && !failed?2:1, -1, LS_BTN_SLOT_QUICK,
                     LS_BTN_RADIO_RAISED, 1, NULL);
    return true;
}

#include "subghz_remotes_ui.h"
static void rem_leave(sg_page_t to)
{
    if(page==PG_REMOTE) {
        rem_stop();rem_save();rem_moving=-1;
        if(to!=PG_SAVED){rem_path[0]=0;rem_edit=false;}
    }
    if(to==PG_REMOTES){rem_path[0]=0;rem_cursor=rem_free=false;rem_scan();}
}

/* ------------------------------------------------------------------ READ */

/* LS-1247: what a capture is, in words. A device rtl_433's decoders know
   comes first - it is an identity; the rest are timing patterns, and a
   burst nothing decoded says so plainly instead of "RAW?" or "LIMIT".
   True for a device. */
static bool capture_what(int k,char *out,size_t n)
{
    const rec_watch_event_t *e=&s.event[k];
    if(s.ism[k][0]){snprintf(out,n,"%s",s.ism[k]);return true;}
    char what[64];
    subghz_pwm_format(&s.pwm[k],what,sizeof(what));
    if(!what[0])subghz_nrz_format(&s.nrz[k],what,sizeof(what));
    const char *mod=e->deviation_hz?"FSK":"OOK";
    if(what[0])snprintf(out,n,"%s",what);
    else if(s.decoded[k].repeats)snprintf(out,n,"OOK24 %06lX",(unsigned long)s.decoded[k].value);
    else if(e->count>1)snprintf(out,n,"repeating %s burst",mod);
    else if(e->end_reason!=REC_END_GAP)snprintf(out,n,"%s burst, cut short",mod);
    else snprintf(out,n,"unknown %s burst",mod);
    return false;
}
/* An earlier boot's milliseconds count from a different start: no age can be
   told from them. */
static void capture_age(const rec_watch_event_t *e,char *out,size_t n)
{
    const uint64_t now=(uint64_t)esp_timer_get_time()/1000;
    const uint64_t age=now>e->last_ms?(now-e->last_ms)/1000:0;
    if(e->last_boot!=s.boot_id)snprintf(out,n,"earlier boot");
    else if(age<60)snprintf(out,n,"just now");
    else if(age<3600)snprintf(out,n,ls_tui_is_square()?"%lum ago":"%lu min ago",(unsigned long)(age/60));
    else snprintf(out,n,"%lu h ago",(unsigned long)(age/3600));
}
/* LS-1247: one capture's two lines, as READ and SAVED list it. Line 1 is the
   frequency and what it is, with how often it was heard on the right; line 2
   the radio and when, with the capture's number on the right. "[RX]" and
   "[SD]" meant this boot and an earlier one; it says so now. */
static bool capture_rows(int w,int k,char *top,size_t tn,char *top_r,size_t trn,
                         char *low,size_t ln,char *low_r,size_t lrn)
{
    const rec_watch_event_t *e=&s.event[k];
    char what[64];
    const bool device=capture_what(k,what,sizeof(what));
    /* A square screen has no room for all of it: the mark that is missing
       there is "this boot"; an earlier one still says so. */
    const bool slim=w<46;
    if(slim && !strncmp(what,"repeating ",10))what[strcspn(what+10," ")+10]=0;
    snprintf(top,tn,"%.3f MHz  %s",e->frequency/1e6,what);
    snprintf(top_r,trn,"%s %lux",e->pinned?"PINNED":"heard",(unsigned long)e->count);
    const char *radio=ls_rsel_name(rec_source_radio((rec_source_t)e->source));
    char age[24];
    capture_age(e,age,sizeof(age));
    snprintf(low,ln,"%s  %s%s",radio,slim || e->last_boot!=s.boot_id?"":"this boot, ",age);
    snprintf(low_r,lrn,"#%lu",(unsigned long)e->id);
    return device;
}

/* A burst as it was on the air, to scale in time: carrier on along the top,
   off along the bottom, two dots a cell across. */
static void wave_line(tui_surface *sf,tui_rect r,const int32_t *edge,int n,uint8_t hue)
{
    if(r.w<4 || r.h<1 || n<1)return;
    if(n>REC_WATCH_EDGES)n=REC_WATCH_EDGES;
    uint8_t col[2*120];
    const int cols=r.w>120?120:r.w,dots=cols*2;
    subghz_wave_columns(edge,n,col,dots);
    for(int cx=0;cx<cols;cx++)for(int row=0;row<r.h;row++) {
        const int bits=subghz_wave_cell(col[cx*2],col[cx*2+1],row,r.h);
        if(bits)ls_braille_put(sf,r,r.x+cx,r.y+row,(int16_t)(0x2800+bits),signal_ink(hue));
    }
}
static uint8_t capture_hue(const rec_watch_event_t *e){return e->deviation_hz?TUI_MAGENTA:TUI_GREEN;}
static int capture_wave(tui_surface *sf,tui_rect r,int slot)
{
    const rec_watch_event_t *e=&s.event[slot];
    const int n=e->edges<48?e->edges:48;
    wave_line(sf,r,s.preview[slot],n,capture_hue(e));
    return n;
}
/* The receiver as it hears it, scrolling right to left the way a Flipper's
   Read RAW does: a pair of dots across is a few milliseconds, the height is
   how far the loudest moment in it rose over the noise floor, and it is lit
   green where that stood out as signal. A quiet band is a thin line along
   the middle; a remote is a block of tall green bars. The label row says how
   loud the last moment was. Nothing feeding it (a CC1101, or the receiver
   not running) draws the flat line and says so. */
#define TRACE_FULL_DB 60
#define TRACE_WINDOW  250   /* columns across the trace: 1 s at 4 ms */
static void live_trace(tui_surface *sf,tui_rect r,bool running,bool raw)
{
    if(r.w<8 || r.h<2)return;
    const bool live=running && rec_scope_age_ms()<500;
    EXT_RAM_BSS_ATTR static uint8_t col[REC_SCOPE_N];
    const int n=live?rec_scope_read(col,TRACE_WINDOW):0;
    const bool hot_now=n && (col[n-1]&REC_SCOPE_HOT);
    char label[80];
    if(live) {
        const float over=rec_scope_now_db();
        if(rec_scope_dbm())snprintf(label,sizeof(label),"%s  %.0f dBm  floor %.0f",hot_now?"SIGNAL":"LIVE  ",
                                    rec_scope_floor_db()+over,rec_scope_floor_db());
        else snprintf(label,sizeof(label),"%s  +%.0f dB over the floor",hot_now?"SIGNAL":"LIVE  ",over);
    } else snprintf(label,sizeof(label),running?"LIVE  no trace from this radio":"LIVE  stopped");
    tui_put_str(sf,r,r.x,r.y,raw?"LAST SECOND":label,hot_now?signal_ink(TUI_GREEN):LS_ATTR_DIM);
    const tui_rect g=tui_rect_make(r.x,r.y+1,r.w,r.h-1);
    /* Braille: two dots across and four down a cell, so a remote's bursts
       draw as a fine dotted waveform rather than a block. */
    static const uint8_t BIT[4][2]={{0,3},{1,4},{2,5},{6,7}};
    const int dots_w=g.w*2,dots_h=g.h*4,mid=dots_h/2;
    int per=(TRACE_WINDOW+dots_w-1)/dots_w;if(per<1)per=1;
    for(int cx=0;cx<g.w;cx++) {
        int h[2];bool hot=false;
        for(int sub=0;sub<2;sub++) {
            const int back=(dots_w-1-(cx*2+sub))*per;
            int v=-1;
            for(int k=0;k<per;k++) {
                const int at=n-1-back-k;
                if(at<0)break;
                const int db=col[at]&REC_SCOPE_DB;
                if(db>v)v=db;
                if(col[at]&REC_SCOPE_HOT)hot=true;
            }
            /* No column yet is no dot at all, so the trace grows in from
               the right as it starts; a quiet one is the middle line. */
            h[sub]=v<0?0:1+v*(dots_h-1)/TRACE_FULL_DB;
            if(h[sub]>dots_h)h[sub]=dots_h;
            /* Not running: the flat line the Flipper shows before START. */
            if(!n && !raw)h[sub]=1;
        }
        const uint8_t attr=hot?ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)):
                           live?TUI_ATTR(TUI_CYAN,TUI_BLACK):LS_ATTR_DIM;
        for(int row=0;row<g.h;row++) {
            unsigned bits=0;
            for(int sub=0;sub<2;sub++) {
                const int top=mid-h[sub]/2,bottom=top+h[sub];
                for(int dr=0;dr<4;dr++) {
                    const int y=row*4+dr;
                    if(h[sub] && y>=top && y<bottom)bits|=1u<<BIT[dr][sub];
                }
            }
            if(bits)ls_braille_put(sf,g,g.x+cx,g.y+row,(int16_t)(0x2800+bits),attr);
            else if(raw && row==g.h/2)tui_put_char(sf,g,g.x+cx,g.y+row,cx%8==0?'+':'.',LS_ATTR_DIM);
            else tui_put_char(sf,g,g.x+cx,g.y+row,' ',attr);
        }
    }
}
/* How tall the trace is on a page this tall, its label row included. */
/* A square face's rows are a finger high: two of words, one with the burst. */
static int square_row(int rows,int n){const int h=n>0?rows/n:3;return h<3?3:h>7?7:h;}
/* Never under three cells: two are 34 px, less than a finger. */
static int list_row_height(tui_rect body){return !ls_tui_is_square() && body.h>=29 && body.w<body.h*2?4:3;}
/* Room for the burst itself: beside the words on a wide list, under them on a tall one. */
static bool wave_beside(tui_rect l){return l.w>=80;}
static int capture_height(tui_rect l,int n)
{
    if(ls_tui_is_square())return square_row(l.h,n);
    const int least=wave_beside(l)?3:4,h=n>0?l.h/n:least;
    if(least==4 && l.h<27)return 3;
    return h<least?least:h>7?7:h;
}
/* One capture as READ and SAVED list it. */
static void capture_row(tui_surface *sf,tui_rect r,int k,bool picked,bool sending)
{
    char top[112],top_r[24],low[64],low_r[16];
    const bool beside=wave_beside(r);
    tui_rect t=tui_rect_make(r.x,r.y,beside?r.w/2-2:r.w,r.h),w=tui_rect_make(r.x,r.y+2,r.w,r.h>4?r.h-3:r.h-2);
    if(beside)w=tui_rect_make(r.x+r.w/2,r.y,r.w-r.w/2,r.h>2?r.h-1:2);
    if(picked && !ls_tui_is_square())ls_fill_dither(sf,tui_rect_make(t.x,t.y,t.w,2),sending?LS_DITHER_MEDIUM:LS_DITHER_LIGHT,sending?TUI_YELLOW:TUI_CYAN);
    capture_wave(sf,w,k);
    const bool device=capture_rows(t.w,k,top,sizeof(top),top_r,sizeof(top_r),low,sizeof(low),low_r,sizeof(low_r));
    const tui_rect row=signal_row(sf,t,r.y+1,s.event[k].deviation_hz?"2-FSK":"OOK",picked);
    put_lr(sf,t,r.y,top,top_r,device?ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)):
                                     TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK),LS_ATTR_DIM);
    put_lr(sf,row,r.y+1,low,low_r,LS_ATTR_DIM,LS_ATTR_DIM);
}

static int trace_rows(int body_h){ return body_h>=40?7:body_h>=24?5:4; }

static void draw_read(tui_surface *sf,tui_rect a,const rec_hub_status_t *rx,
                      const ls_mixrf_status_t *cc,uint8_t fresh)
{
    (void)fresh;
    const bool cc_source=rec_watch_source()==REC_SOURCE_CC1101;
    const bool sending=tx_busy();
    const bool learning=rec_watch_learn_busy();
    /* The key reads PAUSED for as long as something that will hand the
       receiver back holds the radio: a send, LEARN, or an app the LoRa chip is lent to. */
    const bool paused=tx_paused_watch || (learning && learn_resume) || (s.enabled && rec_watch_lent());
    ls_btn_t side[]={freq_key(),{"RAW","D",'d',false,false},settings_key(NULL)};
    if(a.w<75 && a.w<=a.h*2)side[0].value="TUNE";
    const ls_btn_t primary=learning?(ls_btn_t){"STOP","LEARNING",'l',true,false}:
        (ls_btn_t){s.enabled || paused?"STOP":"START",paused?"PAUSED":s.enabled?"LISTENING":"LISTEN",'w',
                   s.enabled || paused,disabled_reason('w')!=NULL};
    page_keys(sf,&a,"MENU",side,3,&primary,true);
    tui_rect body=body_of(a);
    page_body=body;
    tui_rect content=tui_rect_make(body.x+1,body.y+1,body.w-2,body.h-2);
    char panel_title[48];
    snprintf(panel_title,sizeof(panel_title),"READ / %s %s",source_name(),mod_name());
    if(!notes && air_panel(sf,body,false)){list.h=0;return;}
    /* The frame flashes green when LEARN has just set the receiver: the
       change is to the whole of READ, not to one number on it. */
    const uint8_t learned=ls_fresh_level(&learned_flash,1500);
    page_box(sf,body,panel_title,learned>=128?TUI_GREEN:TUI_CYAN);
    char line[110];
    snprintf(line,sizeof(line),"%.3f MHz %s",rec_get_freq()/1e6,read_mode());
    const int at=body.x+body.w-(int)strlen(line)-3;
    /* The frequency and the busy rail share this corner. */
    if(!ls_tui_is_square() && at>body.x+2+(int)strlen(panel_title))
        tui_put_str(sf,body,at,body.y,line,signal_ink(TUI_CYAN));
    else ls_motion_busy(sf,body,s.exporting || sending || (s.enabled && rx->receiver_streaming));
    if(cc_source && cc->raw_overflows) {
        snprintf(line,sizeof(line),"CC buffer overflows %lu",(unsigned long)cc->raw_overflows);
        tui_put_str(sf,content,body.x+2,body.y+1,line,ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
    }
    /* Listening, the trace sits over the list: what is on the air now,
       above what has been caught. */
    int trace_h=0;
    const bool square=ls_tui_is_square();
    if((s.enabled || paused || (!s.count && !square)) && !notes) {
        trace_h=!s.count?body.h-3:trace_rows(body.h);
        const tui_rect tr=tui_rect_make(body.x+2,body.y+1,body.w-4,trace_h);
        LS_DF_ART(sf,tr,live_trace(sf,tr,s.enabled && !paused,false));   /* the trace on its own glass */
        trace_h++;
    }
    list=tui_rect_make(body.x+2,body.y+2+trace_h,body.w-4,body.h-4-trace_h);
    if(square){list.y--;list.h+=2;}
    read_row_h=capture_height(list,ord_n);
    list.h=list.h/read_row_h*read_row_h;
    int rows=list.h/read_row_h;if(rows<1)rows=1;
    if(!read_free)read_first=pick_pos/rows*rows;
    if(ord_n>rows && ls_drag_scroll(&read_drag,list,read_row_h,&read_first,
                                    drag_span(&read_drag,read_first,ord_n,rows),rows))read_free=true;
    if(read_first>=ord_n)read_first=ord_n-1;
    if(read_first<0)read_first=0;
    const int first=read_first;
    if(!s.count && !trace_h)tui_put_str(sf,content,list.x,list.y,"Nothing captured yet",LS_ATTR_DIM);
    for(int i=0;i<rows && first+i<ord_n;i++)
        capture_row(sf,tui_rect_make(list.x,list.y+i*read_row_h,list.w,read_row_h),ord[first+i],first+i==pick_pos,sending);
    if(notes) {
        tui_rect info=tui_rect_make(body.x+1,body.y+1,body.w-2,body.h-2);
        tui_fill(sf,info,' ',LS_ATTR_DIM);
        ls_panel_box(sf,info,"WHAT THE LIST MEANS",TUI_CYAN);
        tui_put_str(sf,info,info.x+2,info.y+1,s.storage,LS_ATTR_DIM);
        LS_SNPRINTF(t_scr_subghz_loss_lu_skipped_cc, line,sizeof(line),"Loss: %lu skipped / CC buffer overflows %lu",(unsigned long)s.dropped,(unsigned long)cc->raw_overflows);
        tui_put_str(sf,info,info.x+2,info.y+2,line,LS_ATTR_DIM);
        tui_put_str(sf,info,info.x+2,info.y+3,"Unknown burst: heard, not decoded",LS_ATTR_DIM);
        tui_put_str(sf,info,info.x+2,info.y+4,"Earlier boot: kept from before a restart",LS_ATTR_DIM);
        tui_put_str(sf,info,info.x+2,info.y+5,"Pattern match is not a device identity.",LS_ATTR_DIM);
        if(cc_source) LS_SNPUTS(t_scr_subghz_cc_650khz_ook_40us, line, sizeof(line), "CC: 650kHz OOK / 40us filter / 30ms gap");
        else if(lr_ook()) LS_SNPRINTF(t_scr_subghz_s_ook_from_its, line,sizeof(line),"%s: OOK from its I/Q stream / 30ms gap",source_name());
        else if(rec_watch_source()==REC_SOURCE_SX1262) snprintf(line,sizeof(line),"%s: 2-FSK, rate and deviation in SETTINGS",source_name());
        else LS_SNPRINTF(t_scr_subghz_s_configurable_ook_pulse, line,sizeof(line),"%s: configurable OOK pulse capture",source_name());
        tui_put_str(sf,info,info.x+2,info.y+6,line,LS_ATTR_DIM);
        LS_SNPRINTF(t_scr_subghz_dm_queued_lu_refused, line,sizeof(line),"DM queued %lu / refused %lu / limited %lu",(unsigned long)s.alert_sent,(unsigned long)s.alert_failed,(unsigned long)s.alert_suppressed);
        tui_put_str(sf,info,info.x+2,info.y+7,line,LS_ATTR_DIM);
        /* What LEARN measured last, in full: the rows its own page had. */
        rec_learn_t lr;
        if(rec_watch_learn_result(&lr) && info.h>11) {
            LS_SNPRINTF(t_scr_subghz_last_learn_lu_baud, line,sizeof(line),"LEARN: %lu baud, %.1f kHz dev, sync %08lX",
                     (unsigned long)lr.bitrate,lr.deviation_hz/1000.0,(unsigned long)lr.sync_word);
            tui_put_str(sf,info,info.x+2,info.y+9,line,TUI_ATTR(TUI_MAGENTA|TUI_BRIGHT,TUI_BLACK));
            snprintf(line,sizeof(line),"%u%% confident: %s",lr.confidence,lr.note);
            tui_put_str(sf,info,info.x+2,info.y+10,line,LS_ATTR_DIM);
        }
    }
    /* LEARN's result and a hand-off from the analyzer are lit on arrival
       and cool to the usual grey; LEARN's stays cyan while its UNDO is a
       tap on it. */
    const uint8_t hand=ls_fresh_level(&handoff,1500);
    const uint8_t heat=learned>hand?learned:hand;
    const uint8_t fb_at=!feedback[0]?LS_ATTR_DIM:
                        heat>=128?ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)):
                        feedback_undo?TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK):LS_ATTR_DIM;
    hint_line(sf,a,feedback[0]?feedback:s.export_status,fb_at);
    feedback_hit=feedback_undo?tui_rect_make(a.x,a.y+a.h-1,a.w,1):tui_rect_make(0,0,0,0);
}

/* ------------------------------------------------------------ RECORD RAW */

/* One press arms the recorder for the next burst; it lands on the card as a
   .sub and is listed here, newest first, to open and SEND. The trigger and
   the level meter at full size are REC's view, on SETTINGS. */
static tui_rect raw_list;
static int raw_first;   /* raw_sel is with the saved list */
/* "Can't scroll on the raw list": the files follow a finger as READ's do; a
   dragged window stays put until a key moves the pick again. */
static ls_drag_scroll_t raw_drag;
static bool raw_free;
#ifdef ESP_PLATFORM
static void raw_monitor_stop(void)
{
    rec_watch_raw_monitor(0);
}

static bool raw_monitor_live(void)
{
    if(ls_picker_active() || ls_numpad_active())return false;
    if(rec_mine || s.enabled || rec_watch_source()==REC_SOURCE_RTL)return true;
    if(tx_busy() || rec_watch_iq_status(NULL,0) || rec_watch_scan_busy() || rec_watch_learn_busy()) {
        raw_monitor_stop();
        return false;
    }
    return rec_watch_raw_monitor(rec_get_freq());
}
#else
static void raw_monitor_stop(void) {}
static bool raw_monitor_live(void) { return true; }
#endif

/* ------------------------------------------------------- A SQUARE FACE */

/* Whether the level is really arriving, for the trace. */
static bool raw_live(void)
{
    return raw_monitor_live() && rec_scope_age_ms()<500 &&
           (rec_watch_source()==REC_SOURCE_SX1262 || (bar_rx->receiver_streaming && bar_rx->freq_hz==rec_get_freq()));
}
/* The newest capture in `r`: a row of what and when, its burst under it, and
   its figures when there is height. The whole of it opens the capture. */
static void last_capture(tui_surface *sf,tui_rect r)
{
    const int slot=capture_index(newest_capture());
    if(slot<0 || r.h<2) {
        tui_put_str(sf,r,r.x,r.y,"Nothing captured yet",LS_ATTR_DIM);
        return;
    }
    const rec_watch_event_t *e=&s.event[slot];
    char what[64],line[112],age[24];
    capture_what(slot,what,sizeof(what));
    if(!strncmp(what,"repeating ",10))what[strcspn(what+10," ")+10]=0;
    snprintf(line,sizeof(line),"LAST %.3f %s",e->frequency/1e6,what);
    capture_age(e,age,sizeof(age));
    put_lr(sf,r,r.y,line,age,signal_ink(TUI_YELLOW),LS_ATTR_DIM);
    const int foot=r.h>=6?1:0;
    const int n=capture_wave(sf,tui_rect_make(r.x,r.y+1,r.w,r.h-1-foot),slot);
    if(foot) {
        snprintf(line,sizeof(line),n<e->edges?"first %d of %d edges":"%d edges",n<e->edges?n:e->edges,e->edges);
        snprintf(what,sizeof(what),"%.1f ms",subghz_span_us(s.preview[slot],n)/1000.);
        put_lr(sf,r,r.y+r.h-1,line,what,LS_ATTR_DIM,LS_ATTR_DIM);
    }
}
/* A key in the middle of a page. */
static void mid_key(tui_surface *sf,tui_rect r,int slot,const char *label,char c,uint8_t hue)
{
    ls_key_paint(sf,r,label,NULL,hue,false,"widget",0);
    mid_hit[slot]=r;mid_char[slot]=c;
}
/* The fitted radio that can do what the one in use cannot. */
static ls_rsel_radio_t other_radio(void)
{
    static const ls_rsel_radio_t TRY[]={LS_RSEL_SDR_RTL,LS_RSEL_SDR_HACKRF,LS_RSEL_LORA};
    for(unsigned i=0;i<sizeof(TRY)/sizeof(TRY[0]);i++)
        if(TRY[i]!=source_radio() && !ls_rsel_absent(TRY[i]) && rec_source_of_radio(TRY[i])<REC_SOURCE_COUNT &&
           (TRY[i]!=LS_RSEL_LORA || lr_wf_available()))return TRY[i];
    return LS_RSEL_NONE;
}
/* Why it cannot, and the key that mends it; answers the row under them. */
static int radio_fix(tui_surface *sf,tui_rect in,int y,const char *why)
{
    if(ls_wf_source_w16()) {                /* it sweeps; catching a remote takes an SDR */
        const tui_rect k=tui_rect_make(in.x+(in.w-27)/2,y,27,4);
        mid_key(sf,k,0,"SWEEP 915 MHz",'n',TUI_GREEN);
        ls_rframe(sf,k,k,'=',signal_ink(TUI_GREEN));
        return y+4;
    }
    const int n=(int)strlen(why)<=in.w?(int)strlen(why):ls_fit_words(why,in.w);
    char line[64];
    snprintf(line,sizeof(line),"%.*s",n,why);
    tui_put_str(sf,in,in.x+(in.w-n)/2,y,line,signal_ink(TUI_YELLOW));
    const ls_rsel_radio_t to=other_radio();
    if(to!=LS_RSEL_NONE)snprintf(line,sizeof(line),"USE %s",ls_rsel_name(to));
    else snprintf(line,sizeof(line),"PICK RADIO");
    mid_key(sf,tui_rect_make(in.x+(in.w-23)/2,y+1,23,3),0,line,to!=LS_RSEL_NONE?'!':'r',TUI_GREEN);
    return y+4;
}

/* One place on the home: its name, how it stands, and for the two that are
   pressed first a stroke of what they do. */
static void home_key(tui_surface *sf,tui_rect row,int count,int index,int i,const char *name,const char *now,bool on)
{
    const bool dark=!now;                    /* nothing here can do it */
    const uint8_t hue=dark?TUI_WHITE:i<MENU_N?MENU[i].hue:TUI_CYAN;
    if(dark)now="needs an SDR";
    menu_hit[i]=ls_key_slot(row,count,index);
    ls_key_paint(sf,menu_hit[i],name,now,hue,on || (menu_cursor && menu_sel==i),
                 "page",ls_key_split(row.w,count,index));
}
static void draw_menu_square(tui_surface *sf,tui_rect a)
{
    page_body=a;
    controls_drawn=0;
    const int keys_h=10,fh=a.h-keys_h;
    const tui_rect box=tui_rect_make(a.x,a.y,a.w,fh),in=tui_rect_make(a.x+2,a.y+1,a.w-4,fh-2);
    const char *none=ls_rsel_absent(source_radio());
    const bool live=!none && (s.enabled?rec_scope_age_ms()<500:can_record() && raw_live());
    char line[64];
    const bool w16=none && ls_wf_source_w16();
    ls_panel_box(sf,box,NULL,none && !w16?TUI_RED:live?TUI_GREEN:TUI_CYAN);
    if(w16)snprintf(line,sizeof(line)," W16 ");
    else snprintf(line,sizeof(line)," %s %s ",source_name(),mod_name());
    tui_put_str(sf,box,box.x+2,box.y,line,TUI_ATTR(TUI_BLACK,(none && !w16?TUI_RED:TUI_CYAN)|TUI_BRIGHT));
    const char *state=w16?rec_watch_scan_busy()?" SWEEPING ":" RECEIVE ONLY ":none?" NOT FITTED ":rec_watch_learn_busy()?" LEARNING ":rec_watch_scan_busy()?" SWEEPING ":
                      s.enabled?" LISTENING ":live?" LIVE ":"";
    tui_put_str(sf,box,box.x+box.w-2-(int)strlen(state),box.y,state,signal_ink(none && !w16?TUI_RED:TUI_GREEN));
    frequency_hero(sf,tui_rect_make(in.x,in.y,in.w,5),w16?915000000u:rec_get_freq());   /* the W16 has a 915 antenna */
    mid_hit[1]=w16?tui_rect_make(0,0,0,0):tui_rect_make(box.x,box.y+1,box.w,5);mid_char[1]='f';
    int y=in.y+5;
    if(none)y=radio_fix(sf,in,y,none);
    else if(live) {
        const int h=in.h-5-3;
        live_trace(sf,tui_rect_make(in.x,y,in.w,h),true,false);
        y+=h;
    }
    const tui_rect last=tui_rect_make(in.x,y,in.w,in.y+in.h-y);
    last_capture(sf,last);
    if(s.count || last_raw[0])menu_hit[5]=last;
    if(feedback[0])edge_say(sf,box,feedback,LS_ATTR_DIM);
    const int ky=a.y+fh;
    snprintf(line,sizeof(line),s.enabled?"listening":s.count==1?"1 caught":"%d caught",s.count);
    home_key(sf,tui_rect_make(a.x,ky,a.w,6),2,0,0,"READ",w16?NULL:line,s.enabled);
    snprintf(line,sizeof(line),rec_mine?"armed":saved_files==1?"1 recording":"%d recordings",saved_files);
    home_key(sf,tui_rect_make(a.x,ky,a.w,6),2,1,1,"RECORD",w16?NULL:line,rec_mine);
    snprintf(line,sizeof(line),saved_new?"NEW":"%d",saved_total());
    static const char *const NAME[]={"SAVED","REMOTES","ANALYZE","RADIO","SETUP"};
    static const uint8_t PLACE[]={2,6,3,MENU_N,4};
    char analyzer[16],tx[16],remotes[16];
    snprintf(remotes,sizeof(remotes),"%d",rem_listed);
    snprintf(analyzer,sizeof(analyzer),"%.0f MHz",w16?915.0:rec_get_freq()/1e6);
    snprintf(tx,sizeof(tx),"%s",TX_STEP_NAME(tx_step));
    const char *const now[]={line,remotes,rec_watch_scan_busy()?"SWEEPING":analyzer,w16?"W16":source_name(),w16?"NO SEND":tx};
    for(int i=0;i<5;i++)
        home_key(sf,tui_rect_make(a.x,ky+6,a.w,4),5,i,PLACE[i],NAME[i],now[i],false);
}


/* The square face's upper half: the level as it comes in, or with nothing
   coming in the last burst; the recordings take what is left. */
static int raw_square(tui_surface *sf,tui_rect in,int y,const char *no)
{
    const int end=in.y+in.h,files=saved_files>3?3:saved_files,list_h=files?1+files*list_row_height(in):0;
    if(no)y=radio_fix(sf,in,y,no);
    const bool live=!no && raw_live();
    if(live) {
        char line[48];
        const int thresh=bar_rx->mag_thresh;
        const bool sdr=rec_watch_source()!=REC_SOURCE_SX1262 && thresh>0,meter=sdr && !rec_mine;  /* the banner has it while recording */
        const int h=end-y-list_h-(s.count && !files?6:0)-meter;
        live_trace(sf,tui_rect_make(in.x,y,in.w,h),true,false);
        if(!sdr)snprintf(line,sizeof(line),"trigger +10 dB");
        else snprintf(line,sizeof(line),"trigger %d",thresh);
        tui_put_str(sf,in,in.x+in.w-(int)strlen(line),y,line,signal_ink(TUI_YELLOW));
        y+=h;
        if(meter)level_meter(sf,in,in.x,y++,in.w,bar_rx);
        if(files || !s.count)return y;
    }
    const tui_rect last=tui_rect_make(in.x,y,in.w,end-y-list_h);
    last_capture(sf,last);
    if(s.count){mid_hit[2]=last;mid_char[2]='6';}
    return end-list_h;
}
static void draw_raw(tui_surface *sf,tui_rect a)
{
    const char *no=can_record()?NULL:disabled_reason('d');
    const ls_btn_t side[]={freq_key(),{"READ","W",'w',false,false},settings_key(NULL)};
    const ls_btn_t primary={rec_mine?"STOP":"RECORD",rec_mine?"ARMED":"NEXT BURST",'d',rec_mine,
                            !rec_mine && disabled_reason('d')!=NULL};
    page_keys(sf,&a,"MENU",side,3,&primary,rec_mine);
    tui_rect body=body_of(a);
    page_body=body;
    char title[48],label[48],trigger[40];
    snprintf(title,sizeof(title),"RECORD RAW / %s",source_name());
    const uint8_t recorded=ls_fresh_level(&recorded_flash,1500);
    page_box(sf,body,title,recorded>=128?TUI_GREEN:rec_mine?TUI_RED:TUI_CYAN);
    tui_rect in=tui_rect_make(body.x+2,body.y+1,body.w-4,body.h-2);
    raw_list=tui_rect_make(0,0,0,0);
    const int hh=in.h>=17?5:in.h>=10?3:1;
    frequency_hero(sf,tui_rect_make(in.x,in.y,in.w,hh),rec_get_freq());
    int y=in.y+hh;
    const bool square=ls_tui_is_square();
    if(square)y=raw_square(sf,in,y,no);
    else if(no) {
        tui_put_str(sf,in,in.x,y++,no,signal_ink(TUI_YELLOW));
        tui_put_str(sf,in,in.x,y++,"SETTINGS > Radio",LS_ATTR_DIM);
    } else {
        const bool lr=rec_watch_source()==REC_SOURCE_SX1262;
        const bool live=raw_monitor_live() && rec_scope_age_ms()<500 &&
                        (lr || (bar_rx->receiver_streaming && bar_rx->freq_hz==rec_get_freq()));
        const uint8_t cyan=signal_ink(TUI_CYAN),yellow=signal_ink(TUI_YELLOW);
        const float over=live?rec_scope_now_db():0;
        if(!live)snprintf(label,sizeof(label),"RX LEVEL  /  WAITING FOR SAMPLES");
        else if(rec_scope_dbm())snprintf(label,sizeof(label),"RSSI  %.0f dBm",rec_scope_floor_db()+over);
        else snprintf(label,sizeof(label),"RX LEVEL  +%.0f dB over floor",over);
        if(lr)snprintf(trigger,sizeof(trigger),"TRIGGER  +10 dB");
        else if(live && bar_rx->mag_thresh>0)snprintf(trigger,sizeof(trigger),"TRIGGER  %d",bar_rx->mag_thresh);
        else snprintf(trigger,sizeof(trigger),"TRIGGER  %s",rec_get_thresh()>0?"FIXED":"AUTO");
        const bool one_line=strlen(label)+strlen(trigger)+3<=(size_t)in.w;
        put_lr(sf,in,y++,label,one_line?trigger:NULL,cyan,yellow);
        if(!one_line)tui_put_str(sf,in,in.x,y++,trigger,yellow);
        if(!lr && live && bar_rx->mag_thresh>0)level_meter(sf,in,in.x,y++,in.w,bar_rx);
        else {
            const int mark=in.w/6;
            const int fill=(int)(over*in.w/60);
            for(int x=0;x<in.w;x++)
                tui_put_char(sf,in,in.x+x,y,x==mark && lr?'|':x<fill?'=':'.',x==mark && lr?yellow:x<fill?cyan:LS_ATTR_DIM);
            y++;
        }
        const int left=in.y+in.h-y;
        if(left>=4) {
            const int h=saved_files?trace_rows(body.h):in.h>=26?10:in.h>=15?6:3;
            const int history=h<left-2?h:left-2;
            const tui_rect trace=tui_rect_make(in.x,y,in.w,history);
            LS_DF_ART(sf,trace,live_trace(sf,trace,live,true));
            y+=history;
            put_lr(sf,in,y++,"LEVEL HISTORY","NOW",LS_ATTR_DIM,cyan);
        }
        if(rec_mine && y<in.y+in.h)tui_put_str(sf,in,in.x,y,"Armed - press the remote.",signal_ink(TUI_RED));
        y++;
        if(!saved_files && y+4<in.y+in.h) {
            last_capture(sf,tui_rect_make(in.x,y+1,in.w,in.y+in.h-y-1));
            y=in.y+in.h;
        }
    }
    if(square?y+2<in.y+in.h && saved_files:y+3<in.y+in.h) {
        if(square)snprintf(label,sizeof(label),saved_files==1?"1 RECORDING":"%d RECORDINGS",saved_files);
        tui_put_str(sf,in,in.x,y,square?label:saved_files?"FILES ON THE CARD":"",
                    ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
        y++;
        raw_row_h=list_row_height(body);
        raw_list=tui_rect_make(in.x,y,in.w,(in.y+in.h-y)/raw_row_h*raw_row_h);
        const int rows=raw_list.h/raw_row_h;
        if(raw_sel>=saved_files)raw_sel=saved_files?saved_files-1:0;
        if(!raw_free) {
            if(raw_sel<raw_first)raw_first=raw_sel;
            if(rows>0 && raw_sel>=raw_first+rows)raw_first=raw_sel-rows+1;
        }
        if(rows>0 && saved_files>rows &&
           ls_drag_scroll(&raw_drag,raw_list,raw_row_h,&raw_first,saved_files,rows))raw_free=true;
        if(rows>0 && raw_first>saved_files-rows)raw_first=saved_files-rows;
        if(raw_first<0)raw_first=0;
        char top[112],top_r[24],low[64],low_r[16];
        for(int i=0;i<rows && raw_first+i<saved_files;i++) {
            const saved_file_t *f=&saved_file[raw_first+i];
            const int ry=raw_list.y+i*raw_row_h;
            if(raw_first+i==raw_sel && !square)ls_fill_dither(sf,tui_rect_make(raw_list.x,ry,raw_list.w,raw_row_h),LS_DITHER_LIGHT,TUI_CYAN);
            file_row(f,top,sizeof(top),top_r,sizeof(top_r),low,sizeof(low),low_r,sizeof(low_r));
            put_lr(sf,raw_list,ry,top,top_r,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK),LS_ATTR_DIM);
            put_lr(sf,raw_list,ry+1,low,low_r,LS_ATTR_DIM,LS_ATTR_DIM);
        }
    }
    hint_line(sf,a,feedback,recorded>=128?ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)):LS_ATTR_DIM);
}

/* ---------------------------------------------------- FREQUENCY ANALYZER */

/* THE SWEEP AND WHAT IT FOUND, ON ONE PAGE.
 *
 * Nothing here takes the radio until START is pressed: the page used to
 * open straight onto the LR2021's live I/Q, as a waterfall, under a key that
 * read CHART BARS. The chart is one setting now - BARS, ASCII, WATERFALL or
 * LIVE I/Q - its name is in the frame's title, and one function draws
 * whichever it names.
 *
 * CATCH is the analyzer's other way of finding something - the RTL spots a
 * burst in a 2.4 MHz slice and the LoRa chip decodes it - so it is here
 * rather than on a page of its own; while it is in use its slice and bursts
 * take the body, and BACK brings the sweep back. */
/* WHAT IT FOUND, ONE LINE UNDER THE CHART.

   The strongest first, as the table lists them, each with how many times it
   went off. The picked one is lit and is the dotted line on the chart; a
   tap picks another, a tap on the lit one opens it, and LIST is the whole
   table. It scrolls to keep the picked one in sight. */
static void found_strip(tui_surface *sf,tui_rect r)
{
    static EXT_RAM_BSS_ATTR rec_scan_bin_t hit[REC_SCAN_BINS];
    const int n=hits_sorted(hit);
    if(n<=0 || r.w<24)return;
    if(det_sel>=n)det_sel=n-1;
    if(det_sel<0)det_sel=0;
    band_mark_hz=hit[det_sel].hz;
    static const char head[]="FOUND",more[]="LIST >";
    const int x0=r.x+(int)sizeof(head);
    const int end=r.x+r.w-(int)sizeof(more);   /* a space before LIST */
    char e[STRIP_MAX][24];
    int w[STRIP_MAX];
    const int m=n<STRIP_MAX?n:STRIP_MAX;
    for(int i=0;i<m;i++) {
        snprintf(e[i],sizeof(e[i]),"%.4f x%lu",hit[i].hz/1e6,(unsigned long)hit[i].seen);
        w[i]=(int)strlen(e[i])+1;
    }
    /* The first shown is the lowest that still lets the picked one fit. */
    int first=0;
    for(;first<det_sel && first<m;first++) {
        int x=x0;
        for(int i=first;i<=det_sel && i<m;i++)x+=w[i];
        if(x<=end)break;
    }
    tui_put_str(sf,r,r.x,r.y,head,ls_ink(LS_INK_GOOD,TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK)));
    if(first>0)tui_put_char(sf,r,x0-1,r.y,'<',LS_ATTR_DIM);
    int x=x0;
    for(int i=first;i<m && x+w[i]-1<=end;i++) {
        const bool picked=i==det_sel;
        tui_put_str(sf,r,x,r.y,e[i],picked?TUI_ATTR(TUI_BLACK,TUI_YELLOW|TUI_BRIGHT):
                                            TUI_ATTR(TUI_GREEN|TUI_BRIGHT,TUI_BLACK));
        strip_x0[strip_n]=(int16_t)x;strip_x1[strip_n]=(int16_t)(x+w[i]-1);
        strip_hz[strip_n]=hit[i].hz;strip_idx[strip_n]=(int8_t)i;strip_n++;
        x+=w[i];
    }
    tui_put_str(sf,r,end+1,r.y,more,TUI_ATTR(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    strip_list=tui_rect_make(r.x,r.y,r.w,1);
}
static void band_armed(tui_surface *sf,tui_rect body,bool sweeping)
{
    /* What a hit will do, on the frame's bottom edge: a sweep set to hand
       off says so before it does. */
    const rec_scan_on_hit_t on_hit=rec_watch_scan_on_hit_get();
    if(on_hit==REC_SCAN_ON_HIT_NOTHING || body.w<34)return;
    if(ls_tui_is_square() && feedback[0])return;        /* the same row says how the sweep went */
    char chip[32];
    const bool armed=sweeping && on_hit==REC_SCAN_ON_HIT_CATCH;
    if(ls_dui_desk()) {
        /* A desk window: not on the well's frame; the status bar says it. */
        snprintf(s_status_note,sizeof(s_status_note),armed?"Armed: the first hit goes to READ":"On a hit: %s",
                 on_hit==REC_SCAN_ON_HIT_CATCH?"listen":"buzz");
        return;
    }
    if(armed)snprintf(chip,sizeof(chip)," ARMED: 1ST HIT > READ ");
    else snprintf(chip,sizeof(chip)," ON HIT: %s ",on_hit==REC_SCAN_ON_HIT_CATCH?"LISTEN":"BUZZ");
    const int x=body.x+body.w-2-(int)strlen(chip);
    tui_put_str(sf,body,x,body.y+body.h-1,chip,
                armed?TUI_ATTR(TUI_BLACK,TUI_GREEN|TUI_BRIGHT):
                      TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
}
/* Whether the LoRa chip's live I/Q can be the chart: that radio, nothing else
   holding it, and no SDR fitted to do the job better. */
static bool iq_can(void)
{
    ls_rsel_hw_t hw; ls_rsel_hw(&hw);
    return !rec_watch_scan_busy() && !band_catch && !rec_watch_enabled() && (hw.lora_lr20xx || hw.sx_iq) &&
           hw.present[LS_RSEL_LORA] && !hw.present[LS_RSEL_SDR_RTL] &&
           !hw.present[LS_RSEL_SDR_HACKRF];
}
/* The chart the analyzer will draw: the one chosen, or BARS where the live
   I/Q is not to be had. The title and the drawing both ask this. */
static int chart_mode(void)
{
    ls_scan_look_load();
    return ls_scan_grain==SCAN_GRAIN_LIVE_IQ && !iq_can()?0:ls_scan_grain;
}
/* What the last frame actually drew: a SCAN_GRAIN_*, or -1 for no chart. */
static int chart_drawn=-1;
/* THE ONE PLACE THE ANALYZER'S CHART IS DRAWN. Bars, the text ramp and the
   waterfall are the sweep's bins through spectrum(); LIVE I/Q is the
   LR2021's stream through the shared mini waterfall. */
static void analyzer_chart(tui_surface *sf,tui_rect r)
{
    const int mode=chart_mode();
    if(mode==SCAN_GRAIN_LIVE_IQ) {
        gate_hit=tui_rect_make(0,0,0,0);chart_n=0;
        s_iq_view=true;
        ls_wf_source_select(LS_WF_SRC_LORA);
        ls_wf_source_view(rec_get_freq());
        ls_wf_source_pump();
        ls_wf_draw_mini(sf,r);
    } else {
        /* spectrum() reads the grain itself; it draws the one named. */
        const int chosen=ls_scan_grain;
        ls_scan_grain=mode;
        spectrum(sf,r);
        ls_scan_grain=chosen;
    }
    chart_drawn=mode;
}
/* A square face with no sweep yet: the band, and in it every capture there
   is, how often it was heard on its frequency. OOK green, 2-FSK magenta. */
static void analyzer_heard(tui_surface *sf,tui_rect r)
{
    uint32_t lo,hi;
    scan_limits(analyzer_band,&lo,&hi);
    if(chart_mode()==SCAN_GRAIN_LIVE_IQ){lo=rec_get_freq()-62500;hi=rec_get_freq()+62500;}
    if(r.w>120)r.w=120;
    if(hi<=lo || r.h<8)return;
    static EXT_RAM_BSS_ATTR unsigned n[2][120];
    static EXT_RAM_BSS_ATTR uint32_t hz[120];
    unsigned most=0,in_band=0;
    memset(n,0,sizeof(n));
    for(int i=0;i<s.count;i++) {
        const rec_watch_event_t *e=&s.event[i];
        if(e->frequency<lo || e->frequency>hi)continue;
        const int x=(int)((uint64_t)(e->frequency-lo)*(unsigned)(r.w-1)/(hi-lo));
        n[e->deviation_hz?1:0][x]+=e->count;
        hz[x]=e->frequency;in_band++;
        if(n[0][x]+n[1][x]>most)most=n[0][x]+n[1][x];
    }
    char a[40],b[20];
    snprintf(a,sizeof(a),in_band?"HEARD IN %s":"Nothing heard in %s yet",SCAN_AT[analyzer_band].name);
    put_lr(sf,r,r.y,a,NULL,in_band?signal_ink(TUI_YELLOW):LS_ATTR_DIM,0);
    if(in_band) {
        tui_put_str(sf,r,r.x+r.w-9,r.y,"OOK",signal_ink(TUI_GREEN));
        tui_put_str(sf,r,r.x+r.w-5,r.y,"2-FSK",signal_ink(TUI_MAGENTA));
    }
    const int base=r.y+r.h-2,room=(r.h-5)*4;
    for(int x=0;x<r.w;x++) {
        const unsigned both=n[0][x]+n[1][x];
        tui_put_char(sf,r,r.x+x,base,(x==0 || x==r.w-1 || x==r.w/2)?'+':'-',signal_ink(TUI_CYAN));
        if(!both)continue;
        const int tall=1+(int)((uint64_t)both*(unsigned)(room-1)/most),ook=(int)((uint64_t)tall*n[0][x]/both);
        for(int d=0;d<tall;d+=4) {
            const int left=tall-d;
            const uint8_t bits=ls_braille_column(left>4?4:(unsigned)left,0)|ls_braille_column(left>4?4:(unsigned)left,1);
            ls_braille_put(sf,r,r.x+x,base-1-d/4,(int16_t)(0x2800|bits),signal_ink(d<ook?TUI_GREEN:TUI_MAGENTA));
        }
        snprintf(b,sizeof(b),"%.3f x%u",hz[x]/1e6,both);
        int at=r.x+x-(int)strlen(b)/2;
        if(at+(int)strlen(b)>r.x+r.w)at=r.x+r.w-(int)strlen(b);
        if(at<r.x)at=r.x;
        tui_put_str(sf,r,at,base-1-(tall+3)/4,b,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    }
    snprintf(a,sizeof(a),"%.3f",lo/1e6);
    snprintf(b,sizeof(b),"%.3f MHz",hi/1e6);
    put_lr(sf,r,base+1,a,b,signal_ink(TUI_CYAN),signal_ink(TUI_CYAN));
}
static void draw_band(tui_surface *sf,tui_rect a)
{
    const bool sweeping=rec_watch_scan_busy();
    const bool catching=ls_catch_running();
    const int mode=chart_mode();
    if(iq_live && (mode!=SCAN_GRAIN_LIVE_IQ || sweeping)){iq_live=false;}
    if(!iq_live)iq_view_stop();
    const int found=rec_watch_scan_result(NULL,0);
    chart_drawn=-1;
    ls_btn_t side[3];int ns=0;
    ls_btn_t primary;
#if !LS_LR_EDITION_BUILD
    if(band_catch) {
        bool watch_on=false;
        const char *watch_label=ls_catch_watch_label(&watch_on);
        side[ns++]=(ls_btn_t){"WATCH",watch_label,'h',watch_on,false};
        side[ns++]=(ls_btn_t){"RAW","SAVE",'E',false,false};
        primary=(ls_btn_t){"CATCH",catching?"STOP":"START",'x',catching,false};
    } else
#endif
    {
        const bool live=mode==SCAN_GRAIN_LIVE_IQ;
        side[ns++]=live?freq_key():
            (ls_btn_t){"BAND",SCAN_AT[analyzer_band].name,'W',false,disabled_reason('n')!=NULL && !sweeping};
        primary=(ls_btn_t){sweeping || iq_live?"STOP":"START",sweeping?"SWEEPING":iq_live?"LIVE":live?"LIVE I/Q":"SWEEP",'n',
                           sweeping || iq_live,disabled_reason('n')!=NULL};
    }
    /* The banner once there is a sweep to report: its state, and the count
       of detections, which is a key on a pane too small for both views. */
    side[ns++]=settings_key(band_catch?"CATCH":"SWEEP");
    page_keys(sf,&a,band_catch?"SWEEP":"MENU",side,ns,&primary,
              !band_catch && (sweeping || rec_watch_scan_events()>0));
    tui_rect body=body_of(a);
    page_body=body;
    band_mark_hz=0;
#if !LS_LR_EDITION_BUILD
    if(band_catch) {
        ls_catch_body_draw(sf,body);
        hint_line(sf,a,feedback,LS_ATTR_DIM);
        return;
    }
#endif
    char title[48];
    snprintf(title,sizeof(title),"ANALYZER / %s",SCAN_GRAIN_NAME[mode]);
    page_box(sf,body,title,TUI_CYAN);
    ls_motion_busy(sf,body,sweeping || iq_live);
    const tui_rect inner=tui_rect_make(body.x+2,body.y+1,body.w-4,body.h-2);
    if(iq_live) {
        LS_DF_ART(sf,inner,analyzer_chart(sf,inner));
        hint_line(sf,a,feedback[0]?feedback:
                     lr_wf_sx()?"SX IQ / 125 kHz around READ's frequency":"LR IQ / 125 kHz around READ's frequency",LS_ATTR_DIM);
        return;
    }
    band_armed(sf,body,sweeping);
    if(sweeping)hit_flash_poll();
    const bool listing=found>0 || sweeping;
    if(!listing) {
        analyzer_heard(sf,ls_tui_is_square()?inner:tui_rect_make(inner.x,inner.y+1,inner.w,inner.h-1));
        hint_line(sf,a,feedback[0]?feedback:"",LS_ATTR_DIM);
        gate_hit=tui_rect_make(0,0,0,0);chart_n=0;
        return;
    }
    /* THE CHART HAS THE WHOLE PANE while it sweeps.

       It was cut to a little over half the height (side by side in
       landscape) to put the detections table under it, and the jump of a
       column - the one thing this page is for - shrank with it. The table
       is a VIEW away (V, the DETECTED chip, LIST on the strip); what it
       said at a glance is one line under the axis, and every detection is
       a tick on the axis itself. */
    tui_rect table=inner,chart=tui_rect_make(0,0,0,0);
    strip_n=0;strip_list=tui_rect_make(0,0,0,0);
    if(sweeping && !sweep_hits) {
        table=tui_rect_make(0,0,0,0);
        chart=inner;
        if(found>0 && inner.h>=12) {
            chart.h--;
            found_strip(sf,tui_rect_make(inner.x,inner.y+inner.h-1,inner.w,1));
        }
    }
    if(table.w>0) {
        hits_table(sf,table);
        if(det_row_n && det_sel>=det_first && det_sel-det_first<det_row_n)
            band_mark_hz=det_row_hz[det_sel-det_first];
    }
    if(chart.w>0)LS_DF_ART(sf,chart,analyzer_chart(sf,chart));
    else {gate_hit=tui_rect_make(0,0,0,0);chart_n=0;}
    hint_line(sf,a,feedback,LS_ATTR_DIM);
}

/* ----------------------------------------------------------------- SAVED */

/* The tap target at the end of a row, as wide as a thumb: OPEN, SEND, RENAME,
   MOVE, DELETE and the rest. */
static void more_key(tui_surface *sf,tui_rect row,int w,uint8_t hue,const char *face,bool lit)
{
    const int h=row.h>4?4:row.h;
    const tui_rect k=tui_rect_make(row.x+row.w-w+1,row.y,w-1,h>3?h-1:h);
    ls_key_paint(sf,k,face,NULL,hue,lit,"widget",0);
}
#include "subghz_library_ui.h"

/* ---------------------------------------------------------------- DETAIL */

static bool inspector=true;

static uint8_t signal_ink(uint8_t hue)
{
    return ls_ink_hue(TUI_ATTR(hue|TUI_BRIGHT,TUI_BLACK));
}

static int signal_badge(tui_surface *sf,tui_rect r,int x,int y,const char *label,uint8_t hue)
{
    char text[72];
    snprintf(text,sizeof(text),"[ %s ]",label);
    air_chip(sf,r,x,y,text,hue);
    return x+(int)strlen(text)+2;
}

static void frequency_hero(tui_surface *sf,tui_rect r,uint32_t hz)
{
    char mhz[24];
    snprintf(mhz,sizeof(mhz),r.w>=45?"%.4f MHz":"%.3f MHz",hz/1e6);
    /* No ghost segments: on a small panel 433 read as 888. */
    ls_dui_vfd(sf,r,mhz,LS_DUI_VFD_CYAN|LS_DUI_VFD_BARE);
}

static uint64_t pulse_us(int32_t edge) { return edge<0?-(int64_t)edge:edge; }

/* A square face: the burst itself over the whole of `r`, the pulse a finger
   picked in yellow with its width under it. */
static void card_wave(tui_surface *sf,tui_rect r,const int32_t *edges,int n,int total,int pick,uint64_t span)
{
    char line[72],ms[20];
    snprintf(line,sizeof(line),n<total?"FIRST %d OF %d EDGES":"%d EDGES",n,total);
    snprintf(ms,sizeof(ms),"%.2f ms",span/1000.);
    put_lr(sf,r,r.y,line,ms,signal_ink(TUI_YELLOW),LS_ATTR_DIM);
    pulse_hit=tui_rect_make(r.x,r.y+1,r.w,r.h-2);
    pulse_total=span;
    wave_line(sf,pulse_hit,edges,n,TUI_GREEN);
    if(pick<0 || pick>=n)return;
    uint64_t at=0;
    for(int i=0;i<pick;i++)at+=pulse_us(edges[i]);
    int x0=(int)(at*(unsigned)r.w/span),x1=(int)((at+pulse_us(edges[pick]))*(unsigned)r.w/span);
    if(x0>=r.w)x0=r.w-1;
    if(x1>=r.w)x1=r.w-1;
    for(int x=x0;x<=x1;x++)for(int y=pulse_hit.y;y<pulse_hit.y+pulse_hit.h;y++) {
        tui_cell *c=&sf->back[y*sf->w+r.x+x];
        if(c->ch>=0x2800 && c->ch<=0x28ff)c->attr=signal_ink(TUI_YELLOW);
    }
    snprintf(line,sizeof(line),"#%d %s %lu us",pick+1,edges[pick]>0?"ON":"OFF",(unsigned long)pulse_us(edges[pick]));
    int lx=r.x+(x0+x1)/2-(int)strlen(line)/2;
    if(lx+(int)strlen(line)>r.x+r.w)lx=r.x+r.w-(int)strlen(line);
    if(lx<r.x)lx=r.x;
    tui_put_str(sf,r,lx,r.y+r.h-1,line,signal_ink(TUI_YELLOW));
}
/* Each cell covers elapsed time. A stroke is a transition, and a colon
   marks several transitions in a column too coarse to resolve them. */
static void card_trace(tui_surface *sf,tui_rect r,const int32_t *edges,int n,int total,int pick)
{
    const uint64_t span=subghz_span_us(edges,n);
    if(!span || r.h<5 || r.w<12) {
        tui_put_str(sf,r,r.x,r.y,"No stored pulse edges",LS_ATTR_DIM);
        return;
    }
    const uint8_t high=signal_ink(TUI_GREEN),low=signal_ink(TUI_CYAN),selected_ink=signal_ink(TUI_YELLOW);
    char line[72];
    if(ls_tui_is_square() || r.h>=8){card_wave(sf,r,edges,n,total,pick,span);return;}
    snprintf(line,sizeof(line),n<total?"PULSE TRACE  /  FIRST %d OF %d":"PULSE TRACE",n,total);
    put_lr(sf,r,r.y,line,"HIGH +  LOW -",selected_ink,LS_ATTR_DIM);
    pulse_hit=tui_rect_make(r.x,r.y+1,r.w,r.h>=6?3:2);
    pulse_total=span;
    const int top=pulse_hit.y,bottom=top+pulse_hit.h-1;
    uint64_t end=pulse_us(edges[0]);
    int edge=0;
    for(int x=0;x<r.w;x++) {
        const uint64_t until=(uint64_t)(x+1)*span/r.w;
        const int before=edge;
        int crossed=0;
        while(edge+1<n && end<until) {
            crossed+=(edges[edge]>0)!=(edges[edge+1]>0);
            end+=pulse_us(edges[++edge]);
        }
        const int col=r.x+x;
        const bool marked=pick>=before && pick<=edge;
        if(crossed==1) {
            tui_put_char(sf,r,col,top,'+',high);
            if(bottom>top+1)tui_put_char(sf,r,col,top+1,'|',marked?selected_ink:LS_ATTR_DIM);
            tui_put_char(sf,r,col,bottom,'+',low);
        } else {
            if(crossed>1 && bottom>top+1)tui_put_char(sf,r,col,top+1,':',marked?selected_ink:LS_ATTR_DIM);
            if(edges[edge]>0)tui_put_char(sf,r,col,top,'-',marked?selected_ink:high);
            else tui_put_char(sf,r,col,bottom,'-',marked?selected_ink:low);
        }
        tui_put_char(sf,r,col,bottom+1,x==0 || x==r.w/2 || x==r.w-1?'+':'.',LS_ATTR_DIM);
    }
    snprintf(line,sizeof(line),"%.2f ms",span/1000.);
    put_lr(sf,r,bottom+2,"0 ms",line,LS_ATTR_DIM,LS_ATTR_DIM);
    if(pick>=0 && bottom+3<r.y+r.h) {
        snprintf(line,sizeof(line),"#%d %s %lu us",pick+1,edges[pick]>0?"ON":"OFF",(unsigned long)pulse_us(edges[pick]));
        tui_put_str(sf,r,r.x,bottom+3,line,selected_ink);
    }
}

static int pulse_time_pick(int x,const int32_t *edges,int n)
{
    const uint64_t t=(uint64_t)(x-pulse_hit.x)*pulse_total/pulse_hit.w;
    uint64_t end=0;
    for(int i=0;i<n;i++) {
        end+=pulse_us(edges[i]);
        if(end>t)return i;
    }
    return 0;
}

typedef struct {
    const char *mod,*identity,*preset,*radio,*time,*path;
    uint32_t hz,baud,dev,sync,heard,samples;
    uint64_t span;
    const int32_t *pulse;
    int edges,preview,pick,rssi;
    const press_set_t *set;                 /* the other presses of it; NULL for a file */
} signal_card_t;

static bool card_wrap(tui_rect r) { return !ls_tui_is_wide() && r.h>=28 && r.w>=32; }

/* Portrait is indexed by pulse so even widths below a display cell stay
   visible. The inspector reports the real time for the selected pulse. */
enum { PULSE_LANE_ROWS=5 };
static void card_wrap_trace(tui_surface *sf,tui_rect r,const signal_card_t *v)
{
    const int n=v->preview;
    if(!n){card_trace(sf,r,v->pulse,0,v->edges,-1);return;}
    const int cols=r.w/4;
    if(n>(r.h-3)/PULSE_LANE_ROWS*cols) {
        const ls_btn_t keys[]={{"PREV","<",'<',false,false},{"NEXT",">",'>',false,false}};
        r.h-=3;
        ls_btn_bar_radio(sf, tui_rect_make(r.x,r.y+r.h,r.w,3), keys, 2, -1, LS_BTN_SLOT_QUICK,
                         LS_BTN_RADIO_RAISED, 1, NULL);
    }
    const int per_page=(r.h-3)/PULSE_LANE_ROWS*cols;
    const int first=v->pick/per_page*per_page;
    const int end=first+per_page<n?first+per_page:n;
    pulse_window.columns=cols;
    pulse_window.first=first;
    pulse_window.page=per_page;
    pulse_window.count=n;
    pulse_window.cursor=v->pick;
    const uint8_t gold=signal_ink(TUI_YELLOW),high=signal_ink(TUI_GREEN),low=signal_ink(TUI_CYAN);
    char line[40];
    snprintf(line,sizeof(line),"< %d-%d / %d >",first+1,end,v->edges);
    put_lr(sf,r,r.y,"PULSE TRACE",line,gold,LS_ATTR_DIM);
    const int pick=v->heard && !inspector?-1:v->pick;
    if(pick>=0) {
        snprintf(line,sizeof(line),"#%d %s %lu us",pick+1,v->pulse[pick]>0?"ON":"OFF",(unsigned long)pulse_us(v->pulse[pick]));
        tui_put_str(sf,r,r.x,r.y+1,line,gold);
    }
    pulse_hit=tui_rect_make(r.x,r.y+3,cols*4,((end-first+cols-1)/cols)*PULSE_LANE_ROWS);
    if(!ls_tui_is_square())ls_fill_dither(sf,pulse_hit,LS_DITHER_LIGHT,TUI_BLUE);     /* the glass the pulses stand on, no longer than they need */
    for(int i=first;i<end;i++) {
        const int col=(i-first)%cols;
        const int x=r.x+col*4,y=pulse_hit.y+(i-first)/cols*PULSE_LANE_ROWS;
        const bool up=v->pulse[i]>0;
        if(!col) {
            snprintf(line,sizeof(line),"#%d",i+1);
            tui_put_str(sf,r,r.x,y+3,line,LS_ATTR_DIM);
        } else if(up!=(v->pulse[i-1]>0)) {
            tui_put_char(sf,r,x,y+1,'|',LS_ATTR_DIM);
            tui_put_char(sf,r,x,y+(up?2:0),'+',LS_ATTR_DIM);
        }
        const uint32_t us=(uint32_t)pulse_us(v->pulse[i]);
        tui_put_str(sf,r,x,y+(up?0:2),us<250?"+-..":us<500?"+--.":"+---",i==pick?gold:up?high:low);
    }
}

static void pulse_turn(int direction)
{
    const int step=pulse_window.count>pulse_window.page?pulse_window.page:1;
    int pick=pulse_window.cursor+direction*step;
    if(pick<0)pick=0;
    if(pick>=pulse_window.count)pick=pulse_window.count-1;
    pulse_window.cursor=pick;
    if(page==PG_PLAYER)ls_rec_player_select(pick);
    else pulse_selected=pick;
}

static int pulse_pick(int x,int y,const int32_t *edges,int n)
{
    if(!pulse_window.page)return pulse_time_pick(x,edges,n);
    const int pick=pulse_window.first+(y-pulse_hit.y)/PULSE_LANE_ROWS*pulse_window.columns+(x-pulse_hit.x)/4;
    return pick<pulse_window.count?pick:pulse_window.count-1;
}

/* Returns the row under the last one. On/off keying has no rate, deviation or sync word to name. */
static void key_words(char *bits,size_t bn,char *key,size_t kn)
{
    snprintf(bits,bn,"%u",player_key.bits);
    if(!player_key.has_key){snprintf(key,kn,"--");return;}
    key[0]=0;
    const int bytes=player_key.bits>56?8:player_key.bits?(player_key.bits+7)/8:8;
    for(int i=bytes-1;i>=0;i--){const size_t l=strlen(key);snprintf(key+l,kn-l,i?"%02X ":"%02X",(unsigned)(player_key.key>>(8*i)&0xff));}
}
/* A key file with no pulses to show: what it holds, and why it stays here. */
static void draw_key_card(tui_surface *sf,tui_rect in,uint32_t hz)
{
    const sgk_class_t cls=(sgk_class_t)player_key.cls;
    char bits[8],key[32];
    key_words(bits,sizeof(bits),key,sizeof(key));
    const int hh=in.h>=17?5:3;
    int y=in.y+(in.h>=32?in.h/8:0);
    frequency_hero(sf,tui_rect_make(in.x,y,in.w,hh),hz);
    y+=hh+(in.h>=24);
    const uint8_t hue=cls==SGK_ROLLING?TUI_RED:TUI_YELLOW;
    const int x=signal_badge(sf,in,in.x,y,player_key.proto,TUI_YELLOW);
    signal_badge(sf,in,x,y,cls==SGK_ROLLING?"ROLLING CODE":cls==SGK_FIXED?"FIXED CODE":"KEY FILE",hue);
    y+=2;
    static const char *const LABEL[]={"BITS","KEY"};
    const char *const value[]={bits,key};
    for(int i=0;i<2 && y<in.y+in.h;i++,y++) {
        air_chip(sf,in,in.x,y,LABEL[i],TUI_CYAN);
        tui_put_str(sf,in,in.x+7,y,value[i],TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
    }
    y++;
    /* A closed lock: this one does not open anything from here. */
    static const char *const LOCK[]={"   .------.   ","  /  .--.  \\  ","  | |    | |  ",".-'-'----'-'-.","|     ()     |","|     ||     |","'------------'"};
    const int art=(int)(sizeof(LOCK)/sizeof(LOCK[0]));
    tui_put_str(sf,in,in.x,y,player_why,signal_ink(TUI_RED));
    y+=2;
    const int room=in.y+in.h-y;
    if(room>=art)for(int i=0;i<art;i++)tui_put_str(sf,in,in.x+(in.w-14)/2,y+(room-art)/2+i,LOCK[i],signal_ink(hue));
}
/* FAVOURITE, in the corner of the file's card. */
static tui_rect star_hit;
static void star_key(tui_surface *sf,tui_rect body,const char *path)
{
    sgl_file_t f;
    star_hit=tui_rect_make(0,0,0,0);
    if(!lib_entry(path,&f,NULL))return;
    const bool on=(f.flags&SGF_FAV)!=0;
    star_hit=tui_rect_make(body.x+body.w-6,body.y,6,3);
    ls_key_paint(sf,star_hit,on?"\\*/":"*",NULL,TUI_YELLOW,on,"widget",0);
}
static int card_facts(tui_surface *sf,tui_rect r,const signal_card_t *v)
{
    const bool fsk=strcmp(v->mod,"OOK")!=0;
    char baud[16]="--",dev[16]="--",sync[12]="--",edges[16],span[24];
    if(v->baud)snprintf(baud,sizeof(baud),"%lu baud",(unsigned long)v->baud);
    if(v->dev)snprintf(dev,sizeof(dev),"%lu Hz",(unsigned long)v->dev);
    if(v->sync)snprintf(sync,sizeof(sync),"%08lX",(unsigned long)v->sync);
    snprintf(edges,sizeof(edges),"%d",v->edges);
    snprintf(span,sizeof(span),"%.2f ms",v->span/1000.);
    const char *const labels[]={"PRESET","BAUD","DEVIATION","SYNC","EDGES","LENGTH","SOURCE RADIO","TIME","FILE PATH"};
    const char *const values[]={v->preset,fsk || v->baud?baud:NULL,fsk?dev:NULL,fsk || v->sync?sync:NULL,edges,span,v->radio,v->time,v->path};
    const int column=14;
    int y=r.y;
    const int width=r.w-column;
    if(width<1)return y;
    const int stride=r.h>=27?2:1;
    for(int i=0;i<9;i++) {
        if(!values[i])continue;
        air_chip(sf,r,r.x,y,labels[i],TUI_CYAN);
        tui_put_char(sf,r,r.x+column-2,y,'|',LS_ATTR_DIM);
        const char *value=values[i];
        for(;;) {
            tui_put_str(sf,r,r.x+column,y,value,TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
            if((int)strlen(value)<=width || y>=r.y+r.h-(9-i))break;
            y++;
            value+=width;
        }
        y+=stride;
    }
    return y;
}

/* The codes of one sender under each other, oldest first: what changed is
   magenta with a mark under it, what stays is green. */
static uint8_t presses_ink(const press_set_t *p)
{
    return signal_ink(p->verdict==PRESS_ROLLING?TUI_MAGENTA:p->verdict==PRESS_FIXED?TUI_GREEN:TUI_YELLOW);
}
static void draw_presses(tui_surface *sf,tui_rect r,const press_set_t *p,uint32_t opened)
{
    enum { NAME=10 };
    if(r.h<2 || r.w<30)return;
    char line[80];
    snprintf(line,sizeof(line),p->codes==1?"1 CODE":"%u CODES",p->codes);
    put_lr(sf,r,r.y,subghz_presses_word(p),p->codes?line:NULL,presses_ink(p),LS_ATTR_DIM);
    subghz_presses_why(p,line,sizeof(line));
    tui_put_str(sf,r,r.x,r.y+1,line,TUI_ATTR(TUI_WHITE,TUI_BLACK));
    if(p->others) {
        snprintf(line,sizeof(line),p->others==1?"1 capture from another of the same kind":"%u captures from others of the same kind",p->others);
        tui_put_str(sf,r,r.x,r.y+2,line,signal_ink(TUI_YELLOW));
        r.y++;r.h--;
    }
    const int per=(r.w-NAME+1)/5*4,blocks=p->cols?(p->cols+per-1)/per:1,mark=p->changes?1:0;
    /* the limit is said where two presses still stand under each other */
    if(p->verdict==PRESS_ROLLING && (r.h-3)/blocks>=2+mark) {
        tui_put_str(sf,r,r.x,r.y+2,"Two numbered in a row would look like one",LS_ATTR_DIM);
        r.y++;r.h--;
    }
    if(!p->cols)return;
    int each=(r.h-2)/blocks,show=each-mark;
    if(show<1)return;
    if(show>p->shown)show=p->shown;
    const bool apart=blocks*(show+mark+1)<=r.h-2;
    int y=r.y+2+(apart?1:0);
    for(int b=0;b<blocks;b++) {
        int skip=p->shown-show;                 /* the oldest go first, never the opened one */
        for(int k=0;k<p->shown;k++) {
            const press_code_t *c=&p->code[k];
            if(skip && c->id!=opened){skip--;continue;}
            snprintf(line,sizeof(line),"%c#%lu x%lu",c->id==opened?'>':' ',(unsigned long)c->id,(unsigned long)c->heard);
            tui_put_str(sf,tui_rect_make(r.x,y,NAME-1,1),r.x,y,line,signal_ink(c->id==opened?TUI_YELLOW:TUI_CYAN));
            for(int i=0;i<per && b*per+i<p->cols;i++) {
                const int col=b*per+i,at=col-c->at;
                const bool known=at>=0 && at<c->n;
                tui_put_char(sf,r,r.x+NAME+i+i/4,y,!known?'.':c->bit[at]?'1':'0',
                             !known?LS_ATTR_DIM:p->tally[col]==3?signal_ink(TUI_MAGENTA):TUI_ATTR(TUI_GREEN,TUI_BLACK));
            }
            y++;
        }
        for(int i=0;mark && i<per && b*per+i<p->cols;i++)
            if(p->tally[b*per+i]==3)tui_put_char(sf,r,r.x+NAME+i+i/4,y,'^',signal_ink(TUI_MAGENTA));
        y+=mark+(apart?1:0);
    }
}
static EXT_RAM_BSS_ATTR int32_t widths[REC_WATCH_EDGES];
/* Worked out again when anything new was heard. */
static const press_set_t *presses_of(int slot)
{
    static EXT_RAM_BSS_ATTR press_set_t set;
    static uint32_t made;
    uint32_t now=s.event[slot].id;
    for(int i=0;i<s.count;i++)now=now*31+s.event[i].id*7+s.event[i].count;
    if(now!=made){subghz_presses(&set,s.event,s.count,slot,rec_watch_pulses,widths);made=now;}
    return &set;
}

static void draw_signal_card(tui_surface *sf,tui_rect in,const signal_card_t *v)
{
    const bool wrap=card_wrap(in);
    const int hh=in.h>=17?5:in.h>=9?3:1;
    const int headroom=!wrap && in.h>=32?in.h/8:0;
    frequency_hero(sf,tui_rect_make(in.x,in.y+headroom,in.w,hh),v->hz);
    int y=in.y+headroom+hh;
    const uint8_t hue=!strcmp(v->mod,"2-FSK")?TUI_MAGENTA:!strcmp(v->mod,"OOK")?TUI_GREEN:TUI_BLUE;
    const int x=signal_badge(sf,in,in.x,y,v->mod,hue);
    if(v->identity[0]) {
        const int room=in.x+in.w-x-4;
        char identity[64];
        snprintf(identity,sizeof(identity),"%.*s",room>0?room:0,v->identity);
        if(identity[0])signal_badge(sf,in,x,y,identity,TUI_YELLOW);
    }
    if(in.w>=82 && v->radio[0] && strcmp(v->radio,"--")) {
        const int w=(int)strlen(v->radio)+4;
        signal_badge(sf,in,in.x+in.w-w,y,v->radio,TUI_CYAN);
    }
    const int plot_y=ls_tui_is_square()?y+1:wrap?y+5:in.h>=32?in.y+in.h*9/16:y+2;
    const int stat_rows=in.w>=72 || !v->baud?1:2;
    const int stats_y=wrap?y+1:in.y+in.h-stat_rows-1;
    tui_rect trace=tui_rect_make(in.x,plot_y,in.w,(wrap?in.y+in.h:stats_y)-plot_y-1);
    if(trace.h<5) {
        trace.y=y+1;
        trace.h=in.y+in.h-trace.y;
    }
    LS_DF_ART(sf,trace, {
        if(wrap)card_wrap_trace(sf,trace,v);
        else {
            if(!ls_tui_is_square())ls_fill_dither(sf,trace,LS_DITHER_LIGHT,TUI_BLUE);
            card_trace(sf,trace,v->pulse,v->preview,v->edges,v->pick);
        }
    });
    if(!wrap && stats_y<trace.y+5)return;
    y=stats_y;
    if(!wrap)for(int col=0;col<in.w;col++)tui_put_char(sf,in,in.x+col,y-1,'-',LS_ATTR_DIM);
    char line[90],rate[40]="";
    if(v->samples)snprintf(line,sizeof(line),"%d edges in %lu I/Q pairs  |  %.0f ms",v->edges,(unsigned long)v->samples,v->span/1000.);
    else if(v->heard)snprintf(line,sizeof(line),"%d edges  |  %.2f ms  |  heard x%lu",v->edges,v->span/1000.,(unsigned long)v->heard);
    else snprintf(line,sizeof(line),"%d edges  |  %.2f ms",v->edges,v->span/1000.);
    if(v->baud)snprintf(rate,sizeof(rate),"%lu bd  /  %lu Hz dev",(unsigned long)v->baud,(unsigned long)v->dev);
    put_lr(sf,in,y++,line,!wrap && stat_rows==1?rate:NULL,signal_ink(TUI_CYAN),signal_ink(TUI_MAGENTA));
    if(wrap || stat_rows==2)tui_put_str(sf,in,in.x,y++,rate,signal_ink(TUI_MAGENTA));
    if(wrap) {
        snprintf(line,sizeof(line),"SOURCE  %s",v->radio);
        rate[0]=0;
        if(v->rssi<0)snprintf(rate,sizeof(rate),"RSSI %d dBm",v->rssi);
        put_lr(sf,in,y++,line,rate,signal_ink(TUI_CYAN),LS_ATTR_DIM);
    }
    if(v->set && v->set->verdict!=PRESS_NOTHING && y<in.y+in.h) {
        subghz_presses_why(v->set,line,sizeof(line));
        const size_t word=strlen(subghz_presses_word(v->set))+3;
        /* how many presses that rests on, when not in full then as a number */
        if(strlen(line)+word>(size_t)in.w)snprintf(line,sizeof(line),v->set->codes==1?"1 code":"%u codes",v->set->codes);
        put_lr(sf,in,y,subghz_presses_word(v->set),strlen(line)+word>(size_t)in.w?NULL:line,presses_ink(v->set),TUI_ATTR(TUI_WHITE,TUI_BLACK));
    }
}

static void draw_detail(tui_surface *sf,tui_rect a)
{
    const int slot=capture_index(card.capture);
    const rec_watch_event_t *e=slot<0?NULL:&s.event[slot];
    if(e){selected=slot;pick_id=e->id;}
    const bool sending=tx_busy();
    char txv[16];
    snprintf(txv,sizeof(txv),"%+d dBm",tx_face_dbm());
    const ls_btn_t side[]={
        {"SAVE",".SUB",'e',false,!e || s.exporting},
        {"RENAME","N",'N',false,!e || sending},
        {"INFO","I",'I',false,!e}};
    const ls_btn_t info[]={
        {e && e->pinned?"UNPIN":"PIN","P",'p',false,!e},
        {"JOURNAL","J",'j',false,!e},
        {"POWER",txv,'Q',false,sending}};
    const ls_btn_t send={"SEND",sending?"BUSY":txv,'t',sending,!e || (!sending && tx_blocked()!=NULL)};
    page_keys(sf,&a,card.info?"CAPTURE":detail_from==PG_SAVED?"SAVED":detail_from==PG_MENU?"MENU":detail_from==PG_READ?"READ":"RECORD RAW",
              card.info?info:side,3,card.info?NULL:&send,false);
    tui_rect body=body_of(a);
    page_body=body;
    if(!card.info && air_panel(sf,body,true))return;
    if(!e) {
        ls_panel_notice(sf,body,"CAPTURE","It is no longer in the list","BACK returns");
        return;
    }
    char title[56],what[64],when[32];
    snprintf(title,sizeof(title),card.info?"CAPTURE INFO  /  #%lu":"CAPTURE #%lu",(unsigned long)e->id);
    if(!card.info && named_capture==e->id)snprintf(title,sizeof(title),"%s",capture_name);
    page_box(sf,body,title,card.info?TUI_CYAN:TUI_YELLOW);
    capture_what(slot,what,sizeof(what));
    snprintf(when,sizeof(when),"Boot %lu / %.2f s",(unsigned long)e->last_boot,e->last_ms/1000.);
    const int gap=ls_tui_is_square()?1:2;
    const tui_rect in=tui_rect_make(body.x+2,body.y+gap,body.w-4,body.h-1-gap);
    const bool wrap=!card.info && card_wrap(in);
    const press_set_t *set=presses_of(slot);
    int n=rec_watch_pulses(e->id,widths);
    if(!wrap && n>in.w)n=in.w;                  /* two columns of dots an edge */
    if(pulse_selected>=n)pulse_selected=0;
    const signal_card_t v={
        .mod=e->deviation_hz?"2-FSK":"OOK",.identity=what,.preset=e->deviation_hz?"2-FSK capture":"OOK pulse timings",
        .radio=ls_rsel_name(rec_source_radio((rec_source_t)e->source)),.time=when,.set=set,
        .hz=e->frequency,.baud=e->bitrate,.dev=e->deviation_hz,.sync=e->sync_word,.heard=e->count,
        .span=n>0 && wrap && n!=e->edges?subghz_span_us(widths,n):e->span_us,
        .pulse=widths,.edges=wrap && n>0?n:e->edges,.preview=n,
        .pick=wrap || inspector?pulse_selected:-1,.rssi=e->peak};
    if(card.info) {
        const int half=in.w>=100?in.w/2-6:in.w;
        const int under=card_facts(sf,tui_rect_make(in.x,in.y,half,half<in.w?in.h:in.h>=40?27:9),&v)+(in.h>=40?0:1);
        if(half<in.w)draw_presses(sf,tui_rect_make(in.x+half+3,in.y,in.w-half-3,in.h),set,e->id);
        else if(set->verdict!=PRESS_NOTHING)draw_presses(sf,tui_rect_make(in.x,under,in.w,in.y+in.h-under),set,e->id);
    } else draw_signal_card(sf,in,&v);
    hint_line(sf,a,feedback[0]?feedback:s.export_status,LS_ATTR_DIM);
}

static void draw_player(tui_surface *sf,tui_rect a)
{
    tx_step=ls_rec_player_power();
    const bool sending=tx_busy();
    const char *path=ls_rec_player_path();
    const char *name=strrchr(path,'/');
    const char *backslash=strrchr(path,'\\');
    if(backslash && (!name || backslash>name))name=backslash;
    name=name?name+1:path;
    const subghz_file_t *file;
    const int32_t *edges;
    int n,pick;
    const int dbm=ls_rec_player_view(&file,&edges,&n,&pick);
    const char *sender=ls_rec_player_on_cc()?"CC1101":ls_rsel_name(LS_RSEL_LORA);
    sgl_file_t known;
    const bool saved=lib_entry(path,&known,NULL);
    char power[16],title[180],when[24]="";
    if(saved && card.info){static EXT_RAM_BSS_ATTR saved_file_t d;d.mtime=(long)known.mtime;saved_date(&d,when,sizeof(when));}
    snprintf(power,sizeof(power),"%+d dBm",dbm);
    const ls_btn_t side[]={{"SAVED",NULL,'e',true,false},{"RENAME","N",'N',false,sending},{"INFO","I",'I',false,false}};
    const ls_btn_t info[]={{"DELETE","X",'X',false,sending},settings_key("TX")};
    const ls_btn_t send={"SEND",sending?"BUSY":power,'t',sending,!sending && tx_blocked()!=NULL};
    page_keys(sf,&a,card.info?"REPLAY":card_return>=0?"FILES":detail_from==PG_MENU?"MENU":detail_from==PG_SAVED?"SAVED":"RECORD RAW",
              card.info?info:side,card.info?2:3,card.info?NULL:&send,false);
    tui_rect body=body_of(a);
    page_body=body;
    if(!card.info && air_panel(sf,body,true))return;
    snprintf(title,sizeof(title),card.info?"FILE INFO":"REPLAY / %s",name);
    page_box(sf,body,title,TUI_CYAN);
    uint32_t baud=0,dev=0;
    subghz_file_fsk_params(file,&baud,&dev);
    const bool iq=subghz_file_is_iq(file);
    const int gap=ls_tui_is_square()?1:2;
    const tui_rect in=tui_rect_make(body.x+2,body.y+gap,body.w-4,body.h-1-gap);
    if(!card_wrap(in) && n>128) {
        n=128;
        if(pick>=n)ls_rec_player_select(pick=n-1);
    }
    char key_says[64]="";
    if(player_key.proto[0]){char bits[8],key[32];key_words(bits,sizeof(bits),key,sizeof(key));snprintf(key_says,sizeof(key_says),"%s %s  %s",player_key.proto,bits,key);}
    const signal_card_t v={
        .mod=iq?"I/Q":file->cc_ook || strstr(file->preset,"Ook")?"OOK":"2-FSK",.identity=iq?n?"PULSES":"":player_key.proto[0]?key_says:file->protocol,
        .preset=file->preset[0]?file->preset:"--",.radio=iq?player_iq_radio:"--",.time=when[0]?when:"--",.path=path,
        .hz=file->freq_hz,.baud=baud,.dev=dev,.sync=file->sync_word,.span=file->span_us,
        .samples=file->iq_samples,.pulse=edges,.edges=iq?n:file->edges_total,.preview=n,.pick=n && pick<n?pick:-1};
    const bool keyed=player_key.proto[0]!=0;
    if(card.info) {
        tui_rect f=in;
        if(keyed) {
            char bits[8],key[32],line[80];
            key_words(bits,sizeof(bits),key,sizeof(key));
            snprintf(line,sizeof(line),"%s  %s bit",player_key.proto,bits);
            put_lr(sf,f,f.y,line,key,signal_ink(player_key.cls==SGK_ROLLING?TUI_RED:TUI_YELLOW),TUI_ATTR(TUI_WHITE|TUI_BRIGHT,TUI_BLACK));
            f.y+=2;f.h-=2;
        }
        card_facts(sf,f,&v);
    } else if(keyed && !file->edges_total)draw_key_card(sf,in,file->freq_hz);
    else {
        draw_signal_card(sf,in,&v);
        char route[40];
        snprintf(route,sizeof(route),"TX RADIO  %s",sender);
        if(player_why[0])put_lr(sf,in,in.y+in.h-1,player_why,"",signal_ink(TUI_RED),LS_ATTR_DIM);
        else put_lr(sf,in,in.y+in.h-1,"",route,LS_ATTR_DIM,signal_ink(TUI_CYAN));
    }
    if(!card.info)star_key(sf,body,path);
    hint_line(sf,a,feedback,LS_ATTR_DIM);
}

/* ---------------------------------------------------------- RECORDER VIEW */

/* REC's level meter, rate chart and ARM, full size: for setting the trigger,
   which RECORD RAW's one-row meter can show but not explain. It is an
   expert's view, opened from SETTINGS, and BACK returns to RECORD RAW. */
static void draw_record(tui_surface *sf,tui_rect a)
{
    /* No banner: REC's level box needs the rows, and shows the state itself. */
    page_keys(sf,&a,"RECORD",NULL,0,NULL,false);
    controls_drawn=1;                  /* REC's own ARM, below */
    page_body=a;
    if(feedback[0] && a.h>12) {
        hint_line(sf,a,feedback,ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW|TUI_BRIGHT,TUI_BLACK)));
        a.h--;
    }
    const char *no=can_record()?NULL:disabled_reason('d');
    if(no) {
        char how[48];
        snprintf(how,sizeof(how),"SETTINGS > Radio picks one that can");
        ls_panel_notice(sf,a,"RECORD",no,how);
        return;
    }
    ls_rec_tools_draw(sf,a);
}

/* -------------------------------------------------------------- SETTINGS */

/* EVERYTHING ELSE. The pages carry one key and a frequency; this list is
   where the radio, the power, LEARN, the detection threshold, the chart and
   the rest live, each with its value beside it. A novice never opens it:
   every row has a default that works. What is this app's own is kept across
   a reboot in one word (settings_*_subghz_expert); the receiver's settings
   are kept by the runtime, as they were. */
static void expert_load(void)
{
    static bool loaded;
    if(loaded)return;
    loaded=true;
    const unsigned v=(unsigned)settings_get_subghz_expert();
    const int step=(int)(v&7u);
    if(step<TX_STEPS){tx_step=step;ls_rec_player_set_power(step);}
    inspector=!(v&8u);
    tx_resume=!(v&16u);
    learn_window=(int)((v>>5)&3u)%3;
    const int band=(int)((v>>7)&15u);
    if(band>0 && band<=SCAN_AT_N)analyzer_band=band-1;
    rec_watch_set_replay_clean((v>>11)&1u);
    air_mode=v&(1u<<12)?AIR_BOTH:v&(1u<<13)?AIR_OFF:AIR_SEND;
    lib_tiles=!(v&(1u<<14));
    lib_q.sort=(uint8_t)((v>>15)&7u)%SGS_COUNT;
}
static void expert_save(void)
{
    const unsigned v=((unsigned)tx_step&7u)|(inspector?0u:8u)|(tx_resume?0u:16u)|
                     (((unsigned)learn_window&3u)<<5)|(((unsigned)(analyzer_band+1)&15u)<<7)|
                     (rec_watch_replay_clean()?1u<<11:0u)|(air_mode==AIR_BOTH?1u<<12:air_mode==AIR_OFF?1u<<13:0u)|
                     (lib_tiles?0u:1u<<14)|((unsigned)lib_q.sort<<15);
    if((int)v!=settings_get_subghz_expert())settings_set_subghz_expert((int)v);
}
#define SETTING_ROWS 9
static const char SETTING_KEY[SETTING_ROWS]={'f','r','s','T','H','a','Y','K','i'};
static void settings_value(int row,char *out,size_t len)
{
    rec_fsk_mod_t m;
    switch(row) {
    case 0: snprintf(out,len,"%.4f MHz",rec_get_freq()/1e6); break;
    case 1: { ls_mixrf_status_t cc;ls_mixrf_snapshot(&cc);snprintf(out,len,"%s",source_face(&cc)); } break;
    case 2:
        if(rec_watch_source()==REC_SOURCE_SX1262){rec_watch_fsk_get(&m);snprintf(out,len,"%lu bd %.0fk dev",(unsigned long)m.bitrate,m.deviation_hz/1000.0);}
        else if(rec_watch_source()==REC_SOURCE_CC1101)snprintf(out,len,"fixed");
        else snprintf(out,len,"%dms %de",rec_get_gap_ms(),rec_get_min_edges());
        break;
    case 3: snprintf(out,len,"%.0f dB over floor",(double)rec_watch_scan_threshold()); break;
    case 4: snprintf(out,len,"%s",ON_HIT_NAME[(int)rec_watch_scan_on_hit_get()]); break;
    case 5: snprintf(out,len,"%s",s.alerts?"mesh DM on":"off"); break;
    case 6: ls_scan_look_load();snprintf(out,len,"%s",SCAN_GRAIN_NAME[ls_scan_grain]); break;
    case 7: ls_scan_look_load();snprintf(out,len,"%s",SCAN_LOOK_NAME[ls_scan_palette]); break;
    default: snprintf(out,len,"%s",notes?"shown":"hidden"); break;
    }
}
static void o_row(const ls_opt_t *o) { action(SETTING_KEY[o->arg]); }
static void o_row_show(const ls_opt_t *o,char *out,size_t n)
{
    if(o->arg==3)snprintf(out,n,"%.0f dB",(double)rec_watch_scan_threshold());
    else settings_value(o->arg,out,n);
}
static const char *o_row_why(const ls_opt_t *o) { return disabled_reason(SETTING_KEY[o->arg]); }
static double o_gate(const ls_opt_t *o) { (void)o;return rec_watch_scan_threshold(); }
static void o_gate_set(const ls_opt_t *o,double v) { (void)o;scan_threshold_set(v); }
static int o_row_get(const ls_opt_t *o)
{
    if(o->arg==4)return (int)rec_watch_scan_on_hit_get();
    if(o->arg==8)return notes;
    ls_scan_look_load();
    return o->arg==6?ls_scan_grain:ls_scan_palette;
}
static void o_row_set(const ls_opt_t *o,int v)
{
    if(o->arg==4)on_hit_done(v);
    else if(o->arg==6)style_done(v);
    else if(o->arg==7)colour_done(v);
    else action(SETTING_KEY[o->arg]);
}
#define SG_ROW(name,row) { .label=(name), .kind=LS_OPT_ACTION, .mark=LS_OPT_SETS, .arg=(row), .act=o_row, \
                           .show=o_row_show, .why_not=o_row_why }
#define SG_ONE(name,row,words) { .label=(name), .kind=LS_OPT_CYCLE, .arg=(row), .names=(words), \
                           .n=sizeof(words)/sizeof(*(words)), .get=o_row_get, .set=o_row_set, .why_not=o_row_why }
#define SG_ON(name,row) { .label=(name), .kind=LS_OPT_TOGGLE, .arg=(row), .get=o_row_get, .set=o_row_set, .why_not=o_row_why }
/* How READ and RECORD listen, for the radio in use (mod_now). The list is
   that radio's: subghz_options swaps the names in when it opens. */
static const char *const MOD_SDR_NAMES[]={"OOK (AM)","2-FSK (FM)"};
static const char *const MOD_LR_NAMES[]={"OOK (I/Q)","2-FSK RAW (I/Q)","2-FSK PACKET (sync)"};
static const char *const MOD_SX_NAMES[]={"2-FSK PACKET (sync)"};
static const char *const MOD_CC_NAMES[]={"OOK"};
static bool mod_lr(void){return rec_watch_source()==REC_SOURCE_SX1262 && lr_wf_available();}
/* The names are the radio in use's, and RADIO can change it while this list
   is open: the row takes them again each time it is read. */
static void mod_names_for(const char *const **names,int *n)
{
    if(rec_watch_source()==REC_SOURCE_RTL){*names=MOD_SDR_NAMES;*n=2;}
    else if(mod_lr()){*names=MOD_LR_NAMES;*n=3;}
    else if(rec_watch_source()==REC_SOURCE_SX1262){*names=MOD_SX_NAMES;*n=1;}
    else {*names=MOD_CC_NAMES;*n=1;}
}
#define OPT_ROWS_MAX 32
EXT_RAM_BSS_ATTR static ls_opt_t page_options[OPT_ROWS_MAX];
static int o_mod(const ls_opt_t *o)
{
    if(o>=page_options && o<page_options+OPT_ROWS_MAX) {
        ls_opt_t *w=&page_options[o-page_options];
        mod_names_for(&w->names,&w->n);
    }
    const int m=mod_now();
    if(rec_watch_source()==REC_SOURCE_RTL)return m==MOD_OOK?0:1;
    if(mod_lr())return m;
    return 0;
}
static void o_mod_set(const ls_opt_t *o,int v)
{
    (void)o;
    if(!watch_change_begin())return;
    bool applied=true;
    if(rec_watch_source()==REC_SOURCE_RTL) {
        rec_disarm_only();
        rec_set_mod(v==1?REC_MOD_FSK:REC_MOD_OOK);
    } else if(mod_lr()) {
        applied=rec_watch_set_lr_fsk(v!=MOD_OOK) && (v==MOD_OOK || rec_watch_set_lr_raw(v==MOD_FSK_RAW));
    } else applied=false;
    watch_change_end(applied);
    if(!applied)return;
    snprintf(feedback,sizeof(feedback),"Listening as %s",mod_name());
}
static const char *o_mod_why(const ls_opt_t *o)
{
    (void)o;
    if(rec_watch_source()==REC_SOURCE_CC1101)return "The CC1101 captures OOK";
    if(rec_watch_source()==REC_SOURCE_SX1262 && !mod_lr())
        return "SX1262: 2-FSK packets; rate + sync in Capture setup";
    if(rec_mine)return "Stop RECORD first";
    return NULL;
}
/* The lower TX ceiling and full hardware power are saved across reboot. */
static void tx_opt_refresh(void);
static const char *const TXLIM_NAMES[]={"PROTECTED","UNLOCKED"};
static int o_txlim(const ls_opt_t *o){(void)o;return LS_TX_UNLOCKED?1:0;}
static void o_txlim_set(const ls_opt_t *o,int v)
{
    (void)o;
    if(LS_TX_UNLOCKED_BUILD || tx_busy())return;
    settings_set_tx_unlocked(v!=0);
    if(tx_step>=TX_STEPS){tx_step=TX_STEPS-1;ls_rec_player_set_power(tx_step);expert_save();}
    tx_opt_refresh();
    snprintf(feedback,sizeof(feedback),v?"TX unlocked: up to %+d dBm":"TX protected: up to %+d dBm",
             subghz_tx_step_dbm(TX_STEPS-1,false));
}
static const char *o_txlim_why(const ls_opt_t *o)
{
    (void)o;
    if(LS_TX_UNLOCKED_BUILD)return "Lab build: always unlocked";
    return tx_busy()?"Wait for the send to finish":NULL;
}
static char tx_opt_text[SUBGHZ_TX_STEPS_MAX][24];
static const char *tx_opt_names[SUBGHZ_TX_STEPS_MAX];
static void tx_opt_refresh(void)
{
    const rec_watch_event_t *e=picked();
    const uint8_t src=e?e->source:(uint8_t)rec_watch_source();
    for(int i=0;i<TX_STEPS;i++) {
        snprintf(tx_opt_text[i],sizeof(tx_opt_text[i]),"%s %+d",TX_STEP_NAME(i),
                 subghz_tx_step_dbm(i,src==REC_SOURCE_CC1101));
        tx_opt_names[i]=tx_opt_text[i];
    }
}
/* TX limits can change the number of steps while this list is open. */
static int o_tx(const ls_opt_t *o)
{
    if(o>=page_options && o<page_options+OPT_ROWS_MAX) {
        ls_opt_t *w=&page_options[o-page_options];
        if(w->n!=TX_STEPS)tx_opt_refresh();
        w->n=TX_STEPS;w->label=LS_TX_UNLOCKED?"TX power (UNLOCKED)":"TX power";
    }
    return tx_step;
}
static void o_tx_set(const ls_opt_t *o,int v){(void)o;if(v>=0 && v<TX_STEPS && !tx_busy()){tx_step=v;ls_rec_player_set_power(v);expert_save();}}
static const char *o_tx_why(const ls_opt_t *o){(void)o;return tx_busy()?"Wait for the send to finish":NULL;}
static const char *const RESUME_NAMES[]={"STAY STOPPED","KEEP LISTENING"};
static int o_resume(const ls_opt_t *o){(void)o;return tx_resume?1:0;}
static void o_resume_set(const ls_opt_t *o,int v){(void)o;tx_resume=v!=0;expert_save();}
/* LR2021 SEND of a 2-FSK recording: as heard, or the decoded packets clean. */
static const char *const TX_VIEW_NAMES[]={"TRACE","RAINBOW","TX + READ"};
static int o_tx_view(const ls_opt_t *o){(void)o;return air_mode;}
static void o_tx_view_set(const ls_opt_t *o,int v){(void)o;air_mode=(uint8_t)(v<0?0:v>AIR_BOTH?AIR_BOTH:v);if(air_mode!=AIR_BOTH)air_rx_open=false;expert_save();}

static const char *const RCLEAN_NAMES[]={"AS RECORDED","CLEAN PACKET"};
/* The SX1262 has no I/Q input: a 2-FSK recording goes as a packet when it holds one. */
static int o_rclean(const ls_opt_t *o){(void)o;return ls_lora_chip()==LS_LORA_CHIP_SX126X || rec_watch_replay_clean()?1:0;}
static void o_rclean_set(const ls_opt_t *o,int v){(void)o;if(tx_busy())return;rec_watch_set_replay_clean(v!=0);expert_save();}
static const char *o_rclean_why(const ls_opt_t *o)
{
    (void)o;
    if(ls_lora_chip()==LS_LORA_CHIP_SX126X)return "Always on the SX1262";
    if(ls_lora_chip()!=LS_LORA_CHIP_LR20XX)return "LR2021 only";
    return tx_busy()?"Wait for the send to finish":NULL;
}
static int o_inspect(const ls_opt_t *o){(void)o;return inspector?1:0;}
static void o_inspect_set(const ls_opt_t *o,int v){(void)o;inspector=v!=0;expert_save();}
static const char *const WINDOW_NAMES[]={"30 s","15 s","60 s"};
static int o_window(const ls_opt_t *o){(void)o;return learn_window;}
static void o_window_set(const ls_opt_t *o,int v){(void)o;if(v>=0 && v<3 && !rec_watch_learn_busy()){learn_window=v;expert_save();}}
static const char *o_window_why(const ls_opt_t *o){(void)o;return rec_watch_learn_busy()?"LEARN is measuring":NULL;}
static void o_learn(const ls_opt_t *o){(void)o;action('l');}
static void o_learn_show(const ls_opt_t *o,char *out,size_t n)
{(void)o;snprintf(out,n,"%s",rec_watch_learn_busy()?"STOP":"");}
static const char *o_learn_why(const ls_opt_t *o)
{
    (void)o;
    if(rec_watch_learn_busy())return NULL;
    /* Short: the row has the label beside it. */
    return !can_learn()?"LoRa radio only":rec_watch_scan_busy()?"Stop the sweep first":
           rec_mine?"Stop RECORD first":NULL;
}
static void o_undo(const ls_opt_t *o){(void)o;action('z');}
static void o_undo_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;
    if(learn_undo_ok)snprintf(out,n,"back to %lu bd",(unsigned long)learn_undo_fsk.bitrate);
    else out[0]=0;
}
static const char *o_undo_why(const ls_opt_t *o){(void)o;return learn_undo_ok?NULL:"Nothing learned to undo";}
static void o_apply(const ls_opt_t *o){(void)o;action('A');}
static void o_apply_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;rec_learn_t r;
    if(rec_watch_learn_result(&r))snprintf(out,n,"%lu bd, %u%%",(unsigned long)r.bitrate,r.confidence);
    else out[0]=0;
}
static const char *o_apply_why(const ls_opt_t *o)
{
    (void)o;rec_learn_t r;
    return !rec_watch_learn_result(&r)?"Nothing learned yet":rec_watch_learn_busy()?"LEARN is measuring":NULL;
}
/* Straight to RECORD's view: action('v') is VIEW on the BAND page. */
static void o_burst(const ls_opt_t *o){(void)o;if(!tx_busy())burst_open(false);}
static void o_recview(const ls_opt_t *o){(void)o;go(PG_RECORD);}
static const char *o_recview_why(const ls_opt_t *o){(void)o;return can_record()?NULL:lr_wf_sx()?"Needs the SDR or the SX1262":"Needs the SDR or the LR2021";}
#if !LS_LR_EDITION_BUILD
static void o_catch(const ls_opt_t *o){(void)o;action('x');}
static void o_catch_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,"%s",ls_catch_running()?"STOP":"");}
static const char *o_catch_why(const ls_opt_t *o){(void)o;return LS_LR_EDITION?"Needs the USB port on":NULL;}
#endif
/* Save to FREQS: what READ is tuned to, as it receives it, into mine.csv.
   The LoRa chip's packet receiver is FSK, and so is the LR2021 once set to
   2-FSK; the rest slice OOK. */
static const char *read_mode(void)
{
    return mod_now()==MOD_OOK?"OOK":"FSK";
}
static void o_freqs(const ls_opt_t *o){(void)o;ls_freqs_offer(rec_get_freq(),read_mode(),NULL,"subghz",feedback,sizeof(feedback));}
static void o_freqs_show(const ls_opt_t *o,char *out,size_t n){(void)o;snprintf(out,n,"%.4f",rec_get_freq()/1e6);}
static const ls_opt_t OPT_SUBGHZ[]={
    /* The radio and how it sends. */
    SG_ROW("Radio",1),SG_ROW("Frequency",0),
    {.label="TX power",.kind=LS_OPT_CYCLE,.names=tx_opt_names,.n=SUBGHZ_TX_STEPS_MAX,.get=o_tx,
     .set=o_tx_set,.why_not=o_tx_why},
    {.label="TX limits",.kind=LS_OPT_CYCLE,.names=TXLIM_NAMES,.n=2,.get=o_txlim,
     .set=o_txlim_set,.why_not=o_txlim_why},
    {.label="After send",.kind=LS_OPT_CYCLE,.names=RESUME_NAMES,.n=2,.get=o_resume,
     .set=o_resume_set},
    {.label="Replay as",.kind=LS_OPT_CYCLE,.names=RCLEAN_NAMES,.n=2,.get=o_rclean,
     .set=o_rclean_set,.why_not=o_rclean_why},
    {.label="Send view",.kind=LS_OPT_CYCLE,.names=TX_VIEW_NAMES,.n=3,.get=o_tx_view,.set=o_tx_view_set,.step=1},
    /* READ: how it listens, and LEARN, which sets that from a transmitter. */
    {.label="Modulation",.kind=LS_OPT_CYCLE,.names=MOD_SDR_NAMES,.n=2,.get=o_mod,
     .set=o_mod_set,.why_not=o_mod_why},
    SG_ROW("Capture setup",2),
    {.label="LEARN a remote",.kind=LS_OPT_ACTION,.act=o_learn,.leaves=true,.show=o_learn_show,.why_not=o_learn_why},
    {.label="Learn for",.kind=LS_OPT_CYCLE,.names=WINDOW_NAMES,.n=3,.get=o_window,
     .set=o_window_set,.why_not=o_window_why},
    /* LEARN applies what it finds by itself, so taking it back - and putting
       it back again - has to be somewhere other than a toast that the next
       key press clears. */
    {.label="Undo LEARN",.kind=LS_OPT_ACTION,.act=o_undo,.show=o_undo_show,.why_not=o_undo_why},
    {.label="Apply last LEARN",.kind=LS_OPT_ACTION,.act=o_apply,.show=o_apply_show,.why_not=o_apply_why},
    {.label="Pulse inspector",.kind=LS_OPT_TOGGLE,.get=o_inspect,.set=o_inspect_set},
    SG_ON("List legend",8),
    /* The analyzer. */
    {.label="Detect threshold",.kind=LS_OPT_LEVEL,.arg=3,.num=o_gate,.set_num=o_gate_set,
     .lo=REC_SCAN_DETECT_MIN,.hi=REC_SCAN_DETECT_MAX,.step=1,.unit="dB over floor",
     .show=o_row_show,.why_not=o_row_why},
    SG_ONE("When found",4,ON_HIT_NAME),SG_ONE("Analyzer chart",6,SCAN_GRAIN_NAME),SG_ONE("Chart colour",7,SCAN_LOOK_NAME),
    SG_ROW("Mesh alerts",5),
    /* REC's full level view, for setting RECORD RAW's trigger. */
    {.label="2.4 GHz bursts",.kind=LS_OPT_ACTION,.act=o_burst,.leaves=true},
    {.label="Recorder view",.kind=LS_OPT_ACTION,.act=o_recview,.leaves=true,.why_not=o_recview_why},
    {.label="Save to FREQS",.kind=LS_OPT_ACTION,.act=o_freqs,.show=o_freqs_show},
#if !LS_LR_EDITION_BUILD
    {.label="CATCH bursts",.kind=LS_OPT_ACTION,.act=o_catch,.leaves=true,.show=o_catch_show,.why_not=o_catch_why},
#endif
    /* CATCH's own settings, under its name, filled in at run time: the
       table is const and the CATCH context is another file's. Last. */
    {.label="Catch setup",.kind=LS_OPT_MENU}};
#undef SG_ROW
#undef SG_ONE
#undef SG_ON
#define OPT_ROWS ((int)(sizeof(OPT_SUBGHZ)/sizeof(OPT_SUBGHZ[0])))
#define OPT_CATCH (OPT_ROWS-1)
/* Which pages show each row, in OPT_SUBGHZ's order. A page's SETTINGS key
   lists its own rows; the menu's SETTINGS card lists them all. */
enum { OP_READ=1, OP_RAW=2, OP_BAND=4, OP_SEND=8 };
static const uint8_t OPT_PAGES[]={
    OP_READ|OP_RAW|OP_BAND|OP_SEND,  /* Radio            */
    OP_READ|OP_RAW|OP_BAND,          /* Frequency        */
    OP_RAW|OP_SEND,                  /* TX power         */
    OP_RAW|OP_SEND,                  /* TX limits        */
    OP_SEND,                         /* After a send     */
    OP_SEND,                         /* Replay 2-FSK     */
    OP_READ|OP_RAW|OP_SEND,           /* TX view          */
    OP_READ|OP_RAW,                  /* Modulation       */
    OP_READ|OP_RAW,                  /* Capture setup    */
    OP_READ,OP_READ,OP_READ,OP_READ, /* LEARN rows       */
    OP_READ|OP_SEND,                 /* Pulse inspector  */
    OP_READ,                         /* List legend      */
    OP_BAND,OP_BAND,OP_BAND,OP_BAND, /* analyzer rows    */
    OP_READ|OP_BAND,                 /* Mesh alerts      */
    OP_RAW|OP_SEND,                  /* C6 envelope      */
    OP_RAW,                          /* Recorder view    */
    OP_READ|OP_BAND,                 /* Save to FREQS    */
#if !LS_LR_EDITION_BUILD
    OP_BAND,                         /* CATCH bursts     */
#endif
    OP_BAND};                        /* Catch            */
_Static_assert(sizeof(OPT_PAGES)==sizeof(OPT_SUBGHZ)/sizeof(OPT_SUBGHZ[0]),"OPT_PAGES follows OPT_SUBGHZ");
static uint8_t page_opt_mask(void)
{
    switch(page) {
    case PG_READ:   return OP_READ;
    case PG_RAW: case PG_RECORD: return OP_RAW;
    case PG_BAND:   return OP_BAND;
    case PG_SAVED: case PG_IMPORT: case PG_DETAIL: case PG_PLAYER: case PG_REMOTES: case PG_REMOTE: return OP_SEND;
    default:        return 0xFF;
    }
}
static const char *page_opt_name(void)
{
    switch(page) {
    case PG_READ:   return "READ";
    case PG_RAW: case PG_RECORD: return "RECORD RAW";
    case PG_BAND:   return "ANALYZER";
    case PG_SAVED: case PG_IMPORT: case PG_DETAIL: case PG_PLAYER: case PG_REMOTES: case PG_REMOTE: return "SEND";
    default:        return "SUB-GHZ";
    }
}
_Static_assert(OPT_ROWS<=OPT_ROWS_MAX,"page_options holds every row");
/* The square menu has a RADIO key. */
static bool radio_key(const ls_opt_t *o) { return o->act==o_row && o->arg==1 && page==PG_MENU && ls_tui_is_square(); }
static ls_opt_ctx_t option_ctx={.name="SUB-GHZ",.radio=LS_RSEL_NONE,.page_has=radio_key};
static const ls_opt_ctx_t *subghz_options(void)
{
    /* While CATCH's bursts are the body, the list is CATCH's, as it was when
       it had a tab. */
    if(page==PG_BAND && band_catch && ls_catch_options())return ls_catch_options();
    tx_opt_refresh();
    option_ctx.job=LS_RSEL_SUBGHZ_READ;option_ctx.tag=NULL;
    if(page==PG_BAND){option_ctx.job=LS_RSEL_SUBGHZ_SWEEP;option_ctx.tag="SWEEP";}
    option_ctx.name=page_opt_name();
    const uint8_t mask=page_opt_mask();
    option_ctx.opt=page_options;option_ctx.n=0;
    for(int i=0;i<OPT_ROWS;i++) {
        if(i==OPT_CATCH && !ls_catch_options())continue;
        if(!(OPT_PAGES[i]&mask))continue;
        ls_opt_t *o=&page_options[option_ctx.n];
        *o=OPT_SUBGHZ[i];
        if(i==OPT_CATCH)o->sub=ls_catch_options();
        /* What changes at run time: the power steps follow TX limits, and
           the modulation list is the radio in use's. */
        if(o->get==o_tx){o->n=TX_STEPS;o->label=LS_TX_UNLOCKED?"TX power (UNLOCKED)":"TX power";}
        if(o->get==o_mod)mod_names_for(&o->names,&o->n);
        option_ctx.n++;
    }
    return &option_ctx;
}
/* For the bench: where a row sits in the list SETTINGS opens on this page,
   -1 when the page does not list it. */
int ls_scr_subghz_option_row(const char *label)
{
    const ls_opt_ctx_t *c=subghz_options();
    for(int i=0;c && i<c->n;i++)
        if(c->opt[i].label && !strcmp(c->opt[i].label,label))return i;
    return -1;
}
/* ------------------------------------------------------------------ draw */

/* REC opens a loaded file in the player, the analyzer, or the recorder,
   from outside: 1 was CATCH's tab, which is the analyzer's now. */
static bool key(ls_tk_t k,char ch);
void ls_scr_subghz_show(int which)
{
    if(which==0){memset(&player_key,0,sizeof(player_key));player_why[0]=0;air_tx_open=false;subghz_card_open(&card,0);detail_from=PG_SAVED;ls_rec_player_set_power(tx_step);go(PG_PLAYER);}
    else if(which==1)go(PG_BAND);
    else if(which==6){go(PG_BAND);if(!rec_watch_scan_busy())(void)key(LS_TK_CHAR,'n');}        /* SWEEP's key: sweeping at once */
    else if(which==2)go(PG_RECORD);
    else if(which==4){go(PG_READ);read_listen();}   /* HOME's SUB-GHZ folder: READ    */
    else if(which==5)go(PG_RAW);        /* and RECORD RAW                 */
    else go(PG_SAVED);
}
/* From another app: a file FILES opened, or the recorder REC used to show.
   Entering resets to the menu, so the page waits for enter to apply it. */
static int open_pending=-1;
bool ls_scr_subghz_open(int which)
{
    const int i=ls_tui_screen_index_of(&ls_scr_subghz);
    if(i<0)return false;
    const int from=ls_tui_screen_current();
    if (which==0) card_return=from>=0 && !strcmp(ls_tui_screen_name(from),"FILES")?from:-1;
    if(from==i){ls_scr_subghz_show(which);return true;}
    open_pending=which;
    ls_tui_screen_show(i);
    return true;
}

/* For the bench, which holds the layout to its rules by asking what was
   drawn rather than by reading a picture: the page in front (0 is the
   menu), the controls on it that are not BACK, the chart the analyzer drew
   last (-1 none) and the name its title gave it. */
int ls_scr_subghz_page(void) { return (int)page; }
int ls_scr_subghz_controls(void) { return controls_drawn; }
int ls_scr_subghz_chart_drawn(void) { return page==PG_BAND?chart_drawn:-1; }
const char *ls_scr_subghz_chart_label(void) { return SCAN_GRAIN_NAME[chart_mode()]; }
bool ls_scr_subghz_holds_radio(void)
{
    return watch_mine || learn_mine || rec_mine || scan_mine || iq_live || s_iq_view || ls_catch_running();
}

static bool key(ls_tk_t k,char ch);
#if LS_TUI_HAS_COMPACT
/* A desk window: a menu bar over every page, the places and the page's own
   keys in it; each page keeps its one toolbar under the bar. */
static const char *const DESK_MENUS[]={"Page","Radio"};
static void desk_cmd(int n){if(n==0)go(PG_MENU);}
static void desk_fill(int which,ls_dui_menu_t *m)
{
    if(which==0) {
        ls_dui_menu_item(m,"All places",NULL,LS_DF_CMD+0,page==PG_MENU?LS_DUI_CHECK:0);
        ls_dui_menu_rule(m);
        static const char *const KEYS[MENU_N]={"1","2","3","4","5"};
        for(int i=0;i<5;i++)
            ls_dui_menu_item(m,MENU[i].name,KEYS[i],'1'+i,page==MENU[i].to?LS_DUI_CHECK:0);
        ls_dui_menu_item(m,MENU[6].name,"8",'8',page==PG_REMOTES || page==PG_REMOTE?LS_DUI_CHECK:0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Back","Esc",LS_DF_KEY(LS_TK_ESC),page==PG_MENU?LS_DUI_OFF:0);
    } else {
        ls_dui_menu_item(m,"Frequency...","F",'f',disabled_reason('f')?LS_DUI_OFF:0);
        ls_dui_menu_item(m,s.enabled?"Stop listening":"Start listening","W",'w',page==PG_READ?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Record / stop","D",'d',page==PG_RAW||page==PG_RECORD?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Start / stop the sweep","N",'n',page==PG_BAND?0:LS_DUI_OFF);
        ls_dui_menu_item(m,"Open the chosen one","Enter",LS_DF_KEY(LS_TK_ENTER),0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m,"Settings...","O",'o',0);
    }
}
static const ls_df_app_t DESK={DESK_MENUS,2,desk_fill,key,desk_cmd,TUI_GREEN};
#endif
static void draw_content(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    tui_rect body=ls_rf_aux_begin(area,page==PG_BAND && band_catch ? LS_GAIN_CATCH : (page==PG_READ || page==PG_RAW || page==PG_RECORD) && (source_radio()==LS_RSEL_SDR_RTL || source_radio()==LS_RSEL_SDR_HACKRF) ? LS_RSEL_SUBGHZ_READ : -1,&gain_owner);
    draw_content(sf,body);
    ls_rf_aux_draw(sf,area);
}

static void draw_content(tui_surface *sf,tui_rect a)
{
    if(watch_pending) {
        if(!watch_set(true)) {
            ls_radio_borrow_leave(LS_BORROW_READ);
            watch_change_end(false);
            snprintf(feedback,sizeof(feedback),"%s","Receiver would not start");
        } else if(!watch_pending)watch_before.active=false;
    }
    if(catch_pending) {
        const ls_borrow_result_t state=ls_radio_borrow(LS_RADIO_ENDPOINT_RTL_USB,LS_BORROW_CATCH,LS_BORROW_DIRECT);
        if(state!=LS_BORROW_PENDING) {
            catch_pending=false;
            if(state==LS_BORROW_READY){ls_catch_toggle();catch_borrowed=true;}
            else {catch_return();snprintf(feedback,sizeof(feedback),"%s","RTL-SDR unavailable");}
        }
    } else if(catch_borrowed && !ls_catch_running()) {
        catch_borrowed=false;
        catch_return();
    }
    if(burst.active){burst_draw(sf,a);return;}
    air_visible=false;
    if(a.w<24 || a.h<17) {ls_panel_notice(sf,a,NULL,"Enlarge the pane","");return;}
    if(ls_tui_compact()) ls_tui_status_set("",NULL);   /* a page that has words for it says them below */
    s_status_note[0]=0;   /* this frame says it again if it still holds */
#if LS_TUI_HAS_COMPACT
    const bool desk=ls_dui_desk() && a.w>=60;
    if(desk)a=ls_df_begin(sf,a,&DESK,false);
#endif
    if (page==PG_READ || page==PG_RAW || page==PG_RECORD) rec_watch_snapshot(&s);
    else rec_watch_snapshot_all(&s);
    if(retune_pending && !rec_watch_stopping()) {
        retune_pending=0;
        source_frequency[rec_watch_source()]=rec_get_freq();
        watch_mine=rec_watch_enabled();
        if(!watch_mine)snprintf(feedback,sizeof(feedback),LS_KEYS("Receiver stopped - W to retry", "Receiver stopped: WATCH tries again"));
    }
    saved_poll();
    lib_poll();
    file_load_poll();
    org_poll();
    if(page==PG_REMOTE)rem_pump();
    static uint32_t scan_generation,learn_generation;
    static bool was_sweeping;
    const bool sweeping=rec_watch_scan_busy();
    if(!sweeping)scan_mine=false;
    if(s.scan_generation!=scan_generation) {
        scan_generation=s.scan_generation;
        if(page==PG_BAND && !listen_pending)snprintf(feedback,sizeof(feedback),"%s",s.scan_result);
    }
    /* LEARN finished: apply what it found, or say it found nothing, and give
       the receiver back. Only for a learn this screen started. */
    if(s.learn_generation!=learn_generation) {
        learn_generation=s.learn_generation;
        if(learn_mine)learn_finish(s.learn_result);
    }
    /* FREQS's hand-off, once the receiver can take it. */
    if(listen_in && !listen_in_since)listen_in_since=esp_timer_get_time();
    if(listen_in && (s.ready || esp_timer_get_time()-listen_in_since>LISTEN_IN_US)) {
        const uint32_t hz=listen_in;listen_in=0;listen_in_since=0;
        bool mode_ok=true;
        if(listen_in_radio!=LS_RSEL_NONE && listen_in_radio!=source_radio()) {
            const rec_source_t wanted=rec_source_of_radio(listen_in_radio);
            const rec_source_t current=rec_watch_source();
            const uint32_t old_hz=rec_get_freq();
            mode_ok=wanted<REC_SOURCE_COUNT && !rec_mine && !rec_watch_iq_status(NULL,0) &&
                    (!rec_watch_enabled() || watch_set(false)) && rec_watch_select_source(wanted);
            if(mode_ok) {
                if(tune_radio==LS_RSEL_NONE){tune_old_source=current;tune_old_hz=old_hz;}
                tune_radio=listen_in_radio;
            }
        }
        if(mode_ok && listen_in_fsk>=0 && rec_watch_source()==REC_SOURCE_RTL) {
            const int mod=listen_in_fsk?REC_MOD_FSK:REC_MOD_OOK;
            if(rec_get_mod()!=mod) {
                mode_ok=!rec_watch_enabled() || watch_set(false);
                if(mode_ok)rec_set_mod(mod);
            }
        } else if(mode_ok && listen_in_fsk>=0 && rec_watch_source()==REC_SOURCE_SX1262 &&
           lr_wf_available() && rec_watch_lr_fsk()!=(listen_in_fsk==1)) {
            mode_ok=(!rec_watch_enabled() || watch_set(false)) && rec_watch_set_lr_fsk(listen_in_fsk==1);
        }
        /* A receiver that would not stop keeps the old mode: listening on it
           would not be the entry's. */
        if(!mode_ok){go(PG_READ);snprintf(feedback,sizeof(feedback),"Stop WATCH to listen in %s",listen_in_fsk==1?"FSK":"OOK");}
        else {listen_from="FREQS";listen_here(hz);listen_from="the analyzer";}
    }
    /* LISTEN HERE, finished: the sweep has let go, so READ can have the
       radio - unless the runtime already started it, which it does when
       READ's radio is the one that swept. */
    const bool on_before=s.enabled;
    if(read_when_ready) {
        if(page!=PG_READ)read_when_ready=false;
        else if(s.ready)read_listen();
    }
    if(listen_pending && !sweeping) {
        const uint32_t hz=listen_pending;
        listen_pending=0;
        if(tune_only_pending) {
            tune_only_pending=false;
            tune_here(hz);
        } else if(!rec_watch_enabled()) {
            if(rec_get_freq()!=hz)rec_set_freq(hz);
            if(!watch_set(true)) {
                const char *why=rec_watch_error();
                snprintf(feedback,sizeof(feedback),"Tuned to %.4f MHz; %s",hz/1e6,
                         why && *why?why:"receiver would not start");
            }
        } else watch_mine=true;
        ls_fresh_bump(&handoff);
    } else if(was_sweeping && !sweeping && !scan_stop_asked &&
              rec_watch_scan_on_hit_get()==REC_SCAN_ON_HIT_CATCH &&
              rec_watch_scan_last_hit() && rec_get_freq()==rec_watch_scan_last_hit()) {
        /* ON DETECTION LISTEN fired: the runtime stopped on the first hit and
           tuned to it. READ follows, as LISTEN HERE would. */
        const uint32_t hz=rec_watch_scan_last_hit();
        if(!rec_watch_enabled())watch_set(true);
        watch_mine=rec_watch_enabled();
        source_frequency[rec_watch_source()]=hz;
        if(page==PG_BAND)go_read();
        ls_fresh_bump(&handoff);
        snprintf(feedback,sizeof(feedback),"Caught %.4f MHz on the first hit - listening",hz/1e6);
    }
    /* A band, or a zoom, picked mid-sweep, now that the old sweep has let
       go - after the hand-off test above, which a new sweep's start would
       otherwise read as a sweep that stopped by itself. */
    if(scan_next>=0 && !sweeping && s.ready && (!rec_watch_stopping() || esp_timer_get_time()>=scan_wait_until))
        scan_start(scan_next);
    else if(zoom_next && !sweeping)zoom_start(zoom_next);
    was_sweeping=sweeping;
    /* What was handed over this frame is in the banner this frame, not the
       next: the snapshot above was taken before the receiver came back. */
    if(rec_watch_enabled()!=on_before)rec_watch_snapshot(&s);
    uint8_t fresh=ls_fresh(&arrivals,s.received,600);
    touch_nav=false;
    order_build();
    tx_pump();
    if (!strncmp(feedback,"Sending #",9) && strcmp(s.export_status,"Replay queued") &&
        (!strncmp(s.export_status,"Sent #",6) || !strncmp(s.export_status,"Replay",6)))
        snprintf(feedback,sizeof(feedback),"%s",s.export_status);
    rec_hub_status_t rx;rec_get_hub_status(&rx);
    ls_mixrf_status_t cc;ls_mixrf_snapshot(&cc);
    if(rec_watch_source()==REC_SOURCE_CC1101){rx.freq_hz=rec_get_freq();rx.receiver_streaming=cc.capturing && cc.receiving;}
    /* The SX1262 is not on the RTL's hub. The receiver only turns on once its
       session has started, so on this source enabled is listening. */
    if(rec_watch_source()==REC_SOURCE_SX1262){rx.freq_hz=rec_get_freq();rx.receiver_streaming=s.enabled;}
    record_poll(&rx);
    if (card.waiting && !rec_mine && s.received!=card.seen && newest_stamp()>card_since &&
        (page==PG_READ || page==PG_RAW || page==PG_RECORD)) {
        const uint32_t id=newest_capture();
        if (subghz_card_arrived(&card,s.received,id)) {
            if(page==PG_READ && air_mode==AIR_BOTH && rec_watch_air(false,NULL))air_rx_open=true;
            else show_capture(id,page);
        }
    }
    /* Both of this screen's bars start the frame empty, so a key from the
       page before cannot answer a tap on this one. */
    ls_btn_bar_slot(sf,tui_rect_make(0,0,0,0),NULL,0,-1,LS_BTN_SLOT_SCREEN);
    ls_btn_bar_slot(sf,tui_rect_make(0,0,0,0),NULL,0,-1,LS_BTN_SLOT_WATERFALL);
    ls_btn_bar_slot(sf,tui_rect_make(0,0,0,0),NULL,0,-1,LS_BTN_SLOT_QUICK);
    bar_n=0;low_key=0;bar_hidden=false;controls_drawn=0;memset(thumb_hit,0,sizeof(thumb_hit));memset(mid_hit,0,sizeof(mid_hit));
    pulse_hit=tui_rect_make(0,0,0,0);
    pulse_window.page=0;
    det_hit=tui_rect_make(0,0,0,0);det_pager=det_hit;det_row_n=0;det_total=0;
    strip_list=det_hit;strip_n=0;
    feedback_hit=det_hit;rec_chip_hit=det_hit;
    for(int i=0;i<=MENU_N;i++)menu_hit[i]=det_hit;
    /* The threshold strip keeps its place while the spectrum is up, so a
       drag can follow the finger; anywhere else it is not on the screen. */
    if(page!=PG_BAND || !sweeping || band_catch)gate_hit=tui_rect_make(0,0,0,0);
    if(page!=PG_BAND){chart_n=0;chart_drawn=-1;}
    switch(page) {
    case PG_MENU:
        if(ls_tui_is_square())snprintf(hint_text,sizeof(hint_text),"f frequency  l learn  n sweep%s",host_files?"  g files":"");
        else snprintf(hint_text,sizeof(hint_text),"1 read  2 record raw  3 saved  4 analyzer  5 settings  6 last  8 remotes%s",host_files?"  G files":"");
        break;
    case PG_READ:
        snprintf(hint_text,sizeof(hint_text),"W listen  D read raw  F frequency  ENTER open  ESC back");
        break;
    case PG_RAW:
        snprintf(hint_text,sizeof(hint_text),"D record/stop  W read  F frequency  ENTER open  ESC back");
        break;
    case PG_BAND:
        snprintf(hint_text,sizeof(hint_text),"N start/stop  W band  ENTER listen here  ESC menu  O settings");
        break;
    case PG_SAVED:
        snprintf(hint_text,sizeof(hint_text),"T send  ENTER open%s  ESC back",host_files?"  G files":"");
        break;
    case PG_IMPORT:
        snprintf(hint_text,sizeof(hint_text),"ENTER open  ESC back");
        break;
    case PG_REMOTES:
        snprintf(hint_text,sizeof(hint_text),"ENTER open  > more  N new  ESC menu");
        break;
    case PG_REMOTE:
        snprintf(hint_text,sizeof(hint_text),rem_edit?"ENTER change  N add key  L layout  E done":"ENTER send  E edit  ESC back");
        break;
    case PG_DETAIL:
        snprintf(hint_text,sizeof(hint_text),"T send  E save  N rename  I info  ESC back");
        break;
    case PG_PLAYER:
        snprintf(hint_text,sizeof(hint_text),"T send  < > pulse  N rename  I info  ESC back");
        break;
    default:
        snprintf(hint_text,sizeof(hint_text),"D arm/stop  ESC back");
        break;
    }
    bar_rx_now=rx;bar_rx=&bar_rx_now;bar_fresh=fresh;
    page_body=a;
    switch(page) {
    case PG_MENU:     draw_menu(sf,a); break;
    case PG_READ:     draw_read(sf,a,&rx,&cc,fresh); break;
    case PG_RAW:      draw_raw(sf,a); break;
    case PG_BAND:     draw_band(sf,a); break;
    case PG_SAVED:    draw_saved(sf,a); break;
    case PG_IMPORT:   draw_import(sf,a); break;
    case PG_DETAIL:   draw_detail(sf,a); break;
    case PG_PLAYER:   draw_player(sf,a); break;
    case PG_RECORD:   draw_record(sf,a); break;
    case PG_REMOTES:  draw_remotes(sf,a); break;
    case PG_REMOTE:   draw_remote(sf,a); break;
    }
    /* A page change sweeps a shaded column across the new body, so the
       change is seen whichever way it came - a tap, a key, LISTEN HERE -
       without a word of the new page being covered while it reads. */
    if(!air_visible && page!=PG_MENU && page_body.w>4 && page_body.h>2)
        ls_radio_glass_wipe_behind(&glass,sf,page_body,page_body.y+1,page_body.y+page_body.h-1,(int)page);
#if LS_TUI_HAS_COMPACT
    if(desk)ls_df_end(sf);
#endif
}

/* ------------------------------------------------------------ keys, taps */

static bool back_key(ls_tk_t k,char ch)
{
    return k==LS_TK_ESC || k==LS_TK_BACKSPACE || (k==LS_TK_CHAR && (ch=='b' || ch=='B'));
}
/* BACK: out of CATCH to the sweep, out of a capture to its list, out of a
   page to the menu. On the menu it is not this screen's to keep. */
static bool go_back(void)
{
    if(page==PG_MENU)return false;
    if((page==PG_DETAIL || page==PG_PLAYER) && card.info){card.info=false;button_focus=-1;return true;}
    if (page==PG_PLAYER && card_return>=0) {
        const int to=card_return;
        card_return=-1;
        ls_tui_screen_show(to);
        return true;
    }
#if !LS_LR_EDITION_BUILD
    if(page==PG_BAND && band_catch){ls_catch_stop();band_catch=false;feedback[0]=0;return true;}
#endif
    if(page==PG_SAVED && saved_up())return true;
    if(page==PG_IMPORT && imp_up())return true;
    if(page==PG_REMOTE && rem_up())return true;
    go(page_parent(page));
    return true;
}

/* ENTER on the analyzer: the picked detection, else the loudest column; on
   CATCH's bursts, the picked burst, else CATCH itself. Whatever it opens has
   LISTEN HERE first. */
static void band_enter(void)
{
#if !LS_LR_EDITION_BUILD
    if(band_catch) {
        const uint32_t hz=ls_catch_selected_hz();
        if(hz)band_menu_open(BAND_BURST,hz,NULL);
        else action('x');
        return;
    }
#endif
    static EXT_RAM_BSS_ATTR rec_scan_bin_t hit[REC_SCAN_BINS];
    const int n=hits_sorted(hit);
    if(n) {
        if(det_sel>=n)det_sel=n-1;
        if(det_sel<0)det_sel=0;
        detection_open(hit[det_sel].hz);
    } else if(chart_n)peak_open(peak_column());
    else action('n');
}

static void det_page(bool next)
{
    det_free=false;
    if(next)det_sel=det_first+det_row_n<det_total?det_first+det_row_n:det_total-1;
    else det_sel=det_first>0?det_first-1:0;
}

static bool key(ls_tk_t k,char ch)
{
    if(burst.active)return burst_action(back_key(k,ch)?'b':k==LS_TK_CHAR?(char)(ch|32):0);
    if(k==LS_TK_CHAR && ch=='7'){o_burst(NULL);return true;}
    if (ls_rf_aux_key(&gain_owner,k,ch)) return true;
#if LS_TUI_HAS_COMPACT
    if(ls_df_on(&DESK) && ls_df_key(k,ch))return true;
#endif
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    /* 1 to 5 are the menu's items, from anywhere. */
    if(k==LS_TK_CHAR && ch=='8'){menu_open(6);return true;}
    if(k==LS_TK_CHAR && ch>='1' && ch<='6') {
        menu_open(ch-'1');
        return true;
    }
    if(air_visible && air_at.glass.w>0) {
        if(k==LS_TK_LEFT || k==LS_TK_RIGHT){air_lane(air_at.first+(k==LS_TK_LEFT?-air_at.rows:air_at.rows));return true;}
        if(k==LS_TK_UP || k==LS_TK_DOWN){air_lane(air_at.first+(k==LS_TK_UP?-1:1));return true;}
        if(k==LS_TK_CHAR && ch=='z'){air_zoom_next();return true;}
    }
    if(air_visible && k!=LS_TK_NONE) {
        if(page==PG_READ)air_rx_open=false;
        else air_tx_open=false;
        air_visible=false;
        if(!back_key(k,ch) && !(k==LS_TK_CHAR && strchr("t+=-",ch) && page!=PG_READ))return true;
    }
    if(back_key(k,ch))return go_back();
    if(pulse_window.page && k==LS_TK_CHAR && (ch=='<' || ch=='>') && !card.info &&
       (page==PG_DETAIL || page==PG_PLAYER)) {
        pulse_turn(ch=='<'?-1:1);
        return true;
    }
    if(page==PG_MENU) {
        const bool wide_grid=menu_hit[1].y==menu_hit[0].y && menu_hit[1].w>0;
        int cols=1;
        if(wide_grid)for(cols=1;cols<MENU_N && menu_hit[cols].y==menu_hit[0].y;cols++);
        /* The first press shows the cursor where it is; the next moves it. */
        const bool nav=k==LS_TK_UP || k==LS_TK_DOWN || k==LS_TK_LEFT || k==LS_TK_RIGHT || k==LS_TK_TAB;
        if(nav && !menu_cursor){menu_cursor=true;return true;}
        if(k==LS_TK_UP){if(menu_sel>=cols)menu_sel-=cols;return true;}
        if(k==LS_TK_DOWN){if(menu_sel+cols<MENU_N)menu_sel+=cols;return true;}
        if(k==LS_TK_LEFT){if(menu_sel>0)menu_sel--;return true;}
        if(k==LS_TK_RIGHT || k==LS_TK_TAB){menu_sel=(menu_sel+1)%MENU_N;return true;}
        if(k==LS_TK_ENTER){if(menu_cursor)menu_open(menu_sel);else menu_cursor=true;return true;}
    }
    /* The player owns LEFT/RIGHT and +/- : they walk the pulses and set the
       power. ENTER and P send, through SEND so the receiver is paused. */
    if(page==PG_PLAYER && k!=LS_TK_TAB && !(k==LS_TK_ENTER && button_focus>=0)) {
        if(k==LS_TK_ENTER || (k==LS_TK_CHAR && ch=='p')){action('t');return true;}
        if(!(k==LS_TK_CHAR && ch=='o')) {
            const int r=ls_rec_player_key(k,ch);
            if(r==2){go(page_parent(page));return true;}
            if(r==1){tx_step=ls_rec_player_power();expert_save();return true;}
        }
    }
    if((page==PG_REMOTES || page==PG_REMOTE) && !(k==LS_TK_ENTER && button_focus>=0) && rem_keys(k)){button_focus=-1;return true;}
    /* A focused button first, so ENTER on BACK goes back. LEFT and RIGHT
       walk the keys, except in the player, where they walk the pulses. */
    if(page==PG_SAVED && (k==LS_TK_LEFT || k==LS_TK_RIGHT) && button_focus<0 && saved_key(k,0))return true;
    if(page!=PG_MENU && (k==LS_TK_TAB ||
       (page!=PG_PLAYER && (k==LS_TK_LEFT || k==LS_TK_RIGHT))))
        return !bar_hidden && ls_btn_navigate(k,&button_slot,&button_focus,low_key!=0);
    if(k==LS_TK_ENTER && button_focus>=0) {
        if(button_slot==LS_BTN_SLOT_WATERFALL && low_key){action(low_key);return true;}
        if(button_slot==0 && button_focus<bar_n){action(bar_keys[button_focus]);return true;}
    }
    /* Then the page's own keys, before the shortcuts every page shares. */
    if(page==PG_RECORD && k==LS_TK_ENTER){action('d');return true;}
    if(k==LS_TK_UP || k==LS_TK_DOWN)button_focus=-1;
    switch(page) {
    case PG_READ:
        if(k==LS_TK_UP){pick_move(-1);return true;}
        if(k==LS_TK_DOWN){pick_move(1);return true;}
        if(k==LS_TK_ENTER){if(s.count)action('c');else action('w');return true;}
        break;
    case PG_DETAIL:
        if(k==LS_TK_ENTER){action('t');return true;}
        break;
    case PG_RAW:
        if(k==LS_TK_UP){raw_free=false;if(raw_sel)raw_sel--;return true;}
        if(k==LS_TK_DOWN){raw_free=false;if(raw_sel+1<saved_files)raw_sel++;return true;}
        if(k==LS_TK_ENTER){if(saved_files)file_open(raw_sel);else action('d');return true;}
        break;
    case PG_SAVED:
        if(saved_key(k,ch))return true;
        break;
    case PG_IMPORT:
        if(imp_key(k))return true;
        break;
    case PG_BAND:
        if(det_pager.w>0 && k==LS_TK_CHAR && (ch=='<' || ch=='>')){det_page(ch=='>');return true;}
        if(band_catch && (k==LS_TK_UP || k==LS_TK_DOWN))return ls_catch_key(k,0);
        if(k==LS_TK_UP || k==LS_TK_DOWN) {
            static EXT_RAM_BSS_ATTR rec_scan_bin_t hit[REC_SCAN_BINS];
            const int n=rec_watch_scan_result(hit,REC_SCAN_BINS);
            if(n>0) {
                /* While it sweeps the FOUND line under the chart walks with
                   it, so the chart stays up; otherwise the list is shown. */
                if(!rec_watch_scan_busy())sweep_hits=true;
                det_free=false;
                if(k==LS_TK_UP && det_sel>0)det_sel--;
                if(k==LS_TK_DOWN && det_sel+1<n)det_sel++;
                if(det_sel>=n)det_sel=n-1;
            }
            return true;
        }
        if(k==LS_TK_ENTER){band_enter();return true;}
        break;
    default: break;
    }
    if(k!=LS_TK_CHAR || !ch)return false;
    /* The letter printed on a key of this page wins over the shared shortcut
       with the same letter - on the analyzer, W is BAND, not START. An exact
       letter first. */
    if(low_key==ch || (low_key>='A' && low_key<='Z' && low_key+'a'-'A'==ch)){action(low_key);return true;}
    for(int i=0;i<bar_n;i++)
        if(bar_keys[i]==ch){action(bar_keys[i]);return true;}
    for(int i=0;i<bar_n;i++) {
        char b=bar_keys[i];
        if(b>='A' && b<='Z')b+='a'-'A';
        if(b==ch){action(bar_keys[i]);return true;}
    }
    if(page==PG_READ) {
        if(ch==','){pick_move(-1);return true;}
        if(ch=='.'){pick_move(1);return true;}
    }
    if(page!=PG_BAND && (ch=='+' || ch=='=' || ch=='-')) {
        action(ch=='-'?'-':'+');
        expert_save();
        return true;
    }
    /* Every action keeps its letter on every page - a shortcut that stopped
       working because its key moved to SETTINGS would be a worse trade than
       the crowding it fixed. W listens, L learns, D records and N sweeps
       from anywhere, and take the screen to their page; Z undoes a LEARN; V
       is the recorder's full view; X is CATCH. R stays RADIO, as in every
       app - REC answers R itself before this screen sees it. */
    if(page==PG_BAND && ch=='['){action('L');return true;}
    if(page==PG_DETAIL && ch=='q'){action('Q');return true;}
    if(page==PG_PLAYER && ch=='x'){action('X');return true;}
    if(!strchr("fswncmopejadirlgtzvqu",ch) && !(ch=='x' && !LS_LR_EDITION))return false;
    action(ch);return true;
}

static bool touch(int x,int y)
{
    if(burst.active)return burst_touch(x,y);
    if (ls_rf_aux_touch(&gain_owner,x,y)) return true;
#if LS_TUI_HAS_COMPACT
    if(ls_df_on(&DESK) && ls_df_touch(x,y))return true;
#endif
    if(!air_visible)for(int i=0;i<4;i++)if(mid_hit[i].w>0 && tui_rect_contains(mid_hit[i],x,y)) {
        if(mid_char[i]=='!'){action(0);(void)ls_scr_subghz_choose_source(other_radio());}
        else action(mid_char[i]);
        return true;
    }
    if(page==PG_MENU) {
        menu_cursor=false;
        for(int i=0;i<=MENU_N;i++)
            if(menu_hit[i].w>0 && tui_rect_contains(menu_hit[i],x,y)){menu_open(i);return true;}
        return true;
    }
    if(air_visible && air_at.glass.w>0) {
        if(ls_drag_scroll_tap_is_lift(&air_at.drag))return true;
        if(ls_btn_hit_slot(x,y,LS_BTN_SLOT_QUICK)==1 || tui_rect_contains(air_at.glass,x,y)){air_zoom_next();return true;}
        if(tui_rect_contains(air_at.strip,x,y)) {
            air_lane((x-air_at.strip.x)*air_at.lanes/air_at.strip.w-air_at.rows/2);
            return true;
        }
    }
    const bool dismiss=air_visible;
    if(dismiss) {
        if(page==PG_READ)air_rx_open=false;
        else air_tx_open=false;
        air_visible=false;
    }
    {
        for(int k=0;k<4;k++)if(thumb_hit[k].w>0 && tui_rect_contains(thumb_hit[k],x,y)) {
            if(thumb_key[k]=='b')go_back();
            else action(thumb_key[k]);
            return true;
        }
        const int i=ls_btn_hit(x,y);
        if(i>=0 && i<bar_n) {
            if(bar_keys[i]=='b')go_back();
            else action(bar_keys[i]);
            return true;
        }
        if(low_key && ls_btn_hit_slot(x,y,LS_BTN_SLOT_WATERFALL)==0){action(low_key);return true;}
    }
    if(dismiss)return true;
    if(pulse_window.page) {
        const int step=ls_btn_hit_slot(x,y,LS_BTN_SLOT_QUICK);
        if(step>=0){pulse_turn(step?1:-1);return true;}
    }
    /* The banner's chips: the detections counter leads to the analyzer, the
       recorder's chip to its full view. */
    if(rec_chip_hit.w>0 && tui_rect_contains(rec_chip_hit,x,y)){go(PG_RECORD);return true;}
    if(page!=PG_BAND && det_hit.w>0 && tui_rect_contains(det_hit,x,y)){go(PG_BAND);return true;}
    if(page==PG_REMOTES || page==PG_REMOTE)return rem_touch(x,y);
    switch(page) {
    case PG_PLAYER:
        if(!card.info && star_hit.w>0 && tui_rect_contains(star_hit,x,y)) {
            sgl_file_t f;
            uint16_t id;
            if(lib_entry(ls_rec_player_path(),&f,&id)){sgl_favourite(id,!(f.flags&SGF_FAV));lib_kick();}
            return true;
        }
        if(pulse_hit.w>0 && tui_rect_contains(pulse_hit,x,y)) {
            const subghz_file_t *file;
            const int32_t *edges;
            int n,pick;
            ls_rec_player_view(&file,&edges,&n,&pick);
            ls_rec_player_select(pulse_pick(x,y,edges,n<128?n:128));
        }
        return true;
    case PG_RECORD:
        /* ARM goes through RECORD, so the banner knows. */
        if(can_record() && ls_rec_tools_button_hit(x,y)){action('d');return true;}
        if(can_record())return ls_rec_tools_touch(x,y);
        return true;
    case PG_RAW:
        if(raw_list.h>0 && tui_rect_contains(raw_list,x,y)) {
            if(ls_drag_scroll_tap_is_lift(&raw_drag))return true;   /* the end of a drag, not a choice */
            const int i=raw_first+(y-raw_list.y)/raw_row_h;
            if(i>=0 && i<saved_files){raw_sel=i;file_open(i);}
        }
        return true;
    case PG_SAVED:
        return saved_touch(x,y);
    case PG_IMPORT:
        return imp_touch(x,y);
    case PG_BAND:
#if !LS_LR_EDITION_BUILD
        if(band_catch) {
            /* First tap picks a burst, a tap on the picked one opens it. */
            const int before=ls_catch_selected_index();
            const bool on_list=ls_catch_list_contains(x,y);
            ls_catch_body_touch(x,y);
            if(on_list && before>=0 && before==ls_catch_selected_index())band_enter();
            return true;
        }
#endif
        if(det_pager.w>0 && det_total>det_row_n && tui_rect_contains(det_pager,x,y)) {
            det_page(x>=det_pager.x+det_pager.w/2);
            return true;
        }
        if(det_hit.w>0 && tui_rect_contains(det_hit,x,y)) {
            sweep_hits=!sweep_hits;feedback[0]=0;return true;
        }
        /* The FOUND line: a tap picks, a tap on the picked one opens it,
           anything else on the line is LIST. */
        if(strip_list.w>0 && tui_rect_contains(strip_list,x,y)) {
            for(int i=0;i<strip_n;i++)
                if(x>=strip_x0[i] && x<=strip_x1[i]) {
                    if(strip_idx[i]==det_sel)detection_open(strip_hz[i]);
                    else{det_sel=strip_idx[i];det_free=false;}
                    return true;
                }
            sweep_hits=true;det_free=false;feedback[0]=0;
            return true;
        }
        if(ls_open_key_hit(x,y)){band_enter();return true;}
        if(det_row_n && tui_rect_contains(det_rows,x,y)) {
            if(ls_slide_pick_tap_is_lift(&det_drag))return true;   /* the end of a drag, not a choice */
            const int i=(y-det_rows.y)/det_row_h;
            if(i>=0 && i<det_row_n){det_sel=det_first+i;det_free=false;detection_open(det_row_hz[i]);}
            return true;
        }
        /* A tap on the gate's track puts the gate at that height: a quick
           tap can be over before a frame sees the finger held, and the
           track is the control for exactly this. Drags follow in
           gate_follow_drag. */
        if(gate_hit.h>0 && tui_rect_contains(gate_hit,x,y)) {
            rec_watch_scan_set_threshold(gate_db_at_row(y));
            LS_SNPRINTF(t_scr_subghz_detect_above_0f_db, feedback, sizeof(feedback), "Detect above %.0f dB over the floor",
                     (double)rec_watch_scan_threshold());
            return true;
        }
        /* Anywhere else on the chart, the column under the finger. */
        if(chart_n && tui_rect_contains(chart_hit,x,y)){peak_open(chart_column(x));return true;}
        return true;
    case PG_DETAIL:
        if(pulse_hit.w>0 && tui_rect_contains(pulse_hit,x,y) && selected<s.count) {
            const int n=s.event[selected].edges;
            pulse_selected=pulse_pick(x,y,s.preview[selected],n<48?n:48);
        }
        return true;
    case PG_READ: {
        if(feedback_hit.w>0 && tui_rect_contains(feedback_hit,x,y)){action('z');return true;}
        if(!notes && x>=list.x && x<list.x+list.w && y>=list.y && y<list.y+list.h) {
            if(ls_drag_scroll_tap_is_lift(&read_drag))return true;   /* the end of a drag, not a choice */
            const int n=read_first+(y-list.y)/read_row_h;
            /* A tap opens the capture: SEND and SAVE are on its page. */
            if(n<ord_n){pick_at(n);action('c');}
        }
        return true;
    }
    default: return true;
    }
}
/* Sideways is the next and the one before: of the captures on a capture's
   card, of the files on a file's, else of the app's places. A recording
   that is armed stays put. */
static bool swipe(int dx,int dy,int col,int row)
{
    if (ls_rf_aux_swipe(&gain_owner,row)) return true;
    (void)dy;(void)col;(void)row;
    if(dx && air_visible && air_at.glass.w>0) {       /* through the signal, a screen at a time */
        air_lane(air_at.first+(dx<0?air_at.rows:-air_at.rows));
        return true;
    }
    if(!dx || rec_mine || tx_busy())return false;
    const int d=dx<0?1:-1;
    if(page==PG_DETAIL && !card.info) {
        for(int i=0;i<ord_n;i++)if(s.event[ord[i]].id==card.capture) {
            if(i+d>=0 && i+d<ord_n)show_capture(s.event[ord[i+d]].id,detail_from);
            return true;
        }
        return false;
    }
    if(page==PG_PLAYER && !card.info && card_return<0) {
        if(detail_from==PG_SAVED) {                     /* through the list it was opened from */
            uint16_t id;
            sgl_file_t f;
            char path[SGL_PATH];
            if(!lib_entry(ls_rec_player_path(),&f,&id))return false;
            for(int i=lib_v.folders;i<lib_v.n;i++)if(lib_v.id[i]==id) {
                if(i+d>=lib_v.folders && i+d<lib_v.n && lib_file_path(lib_v.id[i+d],path,sizeof(path))){saved_sel=saved_base()+i+d;file_show(path,PG_SAVED);}
                return true;
            }
            return false;
        }
        const int i=saved_find(ls_rec_player_path());
        if(i<0)return false;
        if(i+d>=0 && i+d<saved_files)file_show(saved_file[i+d].path,detail_from);
        return true;
    }
    static const uint8_t RING[]={PG_MENU,PG_READ,PG_RAW,PG_SAVED,PG_BAND,PG_REMOTES};
    for(int i=0;i<(int)sizeof(RING);i++)if(RING[i]==(uint8_t)page) {
        if(i+d>=0 && i+d<(int)sizeof(RING))go((sg_page_t)RING[i+d]);
        return true;
    }
    return false;
}
const ls_tui_screen_t ls_scr_subghz={.name="SUB-GHZ",.swipe=swipe,.hint=hint_text,.enter=enter,.leave=leave,.draw=draw,.key=key,.touch=touch};

/* Before the module leaves memory (ls_mod.c). */
bool ls_subghz_release(void);
bool ls_subghz_release(void)
{
    burst_leave();
    if (ls_rec_player_busy()) return false;     /* a replay reports back into it */
    if (atomic_load(&org_state) == -1) return false;    /* files being moved or deleted */
    if (sgi_busy() || atomic_load(&lib_run)) {  /* an import, or the task's last step */
        lib_leave();
        return false;
    }
    sgi_close();sgl_close();
    sgl_view_free(&lib_v);
    heap_caps_free(org_path);org_path=NULL;org_room=0;
    rec_watch_set_expander(NULL);
    ls_rsel_track(LS_RSEL_SUBGHZ_READ, NULL);
    return true;
}
