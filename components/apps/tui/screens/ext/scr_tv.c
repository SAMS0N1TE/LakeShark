/* LAKE TV: the FLRC television receiver, drawn as a 90s cable set.

   The picture sits in a rounded ASCII bezel with a cable box under it, its
   channel number in LED segments, and the on-screen number comes up green
   over the picture after a change, as an old set did. Plates below read the
   signal, the picture and the stream itself. Every mark that moves is driven
   by the receiver's own numbers: the antenna waves light only while packets
   arrive, the history is measured levels, and the stream tape shows each
   frame's fragments as they landed.

   The channels are whatever media the station has on its SD card, flipped
   with CH - and CH + like a cable box. TV, RADIO and TEXT are modes: TV
   shows the video channels, RADIO the sound-only ones with their real
   levels, TEXT the LAKETEXT pages drawn in the grid. GUIDE is the grid guide
   with the live picture above it, SCAN looks for stations on both bands, and
   OPTIONS holds every knob, saved over a reboot. FULL gives the whole glass
   to the picture, either way round; a tap or Z brings the set back.

   The receiver (tv_lab.h) owns the radio and the decoder; this screen reads
   its numbers, borrows its newest picture, and asks it to tune. Parts of the
   receiver that have not landed yet are checked by their macros, and the
   screen says what is missing instead of drawing it. */
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_deskui.h"
#include "../../ls_tui.h"
#include "../../ls_plate.h"
#include "../../ls_calls.h"
#include "../../ls_braille.h"
#include "../../ls_aim.h"
#include "../../ls_options.h"
#include "../../ls_slide.h"
#include "ls_board.h"
#include "ls_caps.h"
#include "settings.h"
#include "ls_tz.h"
#include "tv_lab.h"
#include "scr_tv_logic.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_attr.h"
#ifndef TV_LAB_UI_EXTRAS
#define TV_LAB_UI_EXTRAS 0
#endif
#include <dirent.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if LS_MODULE_BUILD
#include "../../ls_mod.h"
#endif
#endif

#define HIST 96                   /* RSSI samples, two per cell */
#define MAX_CH 16
#define MAX_HITS 32

enum { M_TV = TV_UI_TV, M_RADIO = TV_UI_RADIO, M_TEXT = TV_UI_TEXT, M_COUNT = TV_UI_MODES };
static const char *const MODE_NAME[M_COUNT] = { "TV", "RADIO", "TEXT" };
enum { V_WATCH, V_GUIDE, V_SCAN, V_AIM };

static int view, focus = -1, slot, band, mode;
static char feedback[64];
static uint32_t feedback_ms;
static int16_t hist[HIST];
static int hist_n;
static uint32_t hist_ms, lock_ms, osd_until, surf_ms;
static bool was_locked, surfing;
EXT_RAM_BSS_ATTR static tv_rate_t rate;      /* a square face: what arrived, under the picture */
static int guide_sel;
static char page_entry[4], dial[3];
static uint32_t dial_ms;
static uint16_t text_page;
static uint32_t page_ms;
static void open_guide(void);
static void start(void);

/* FULL SCREEN: asked for with FULL, kept until TV closes. It shows while
   watching; the guide, a scan and OPTIONS bring their own controls and it
   returns after them. full_mine: this screen took the status row, so this
   screen gives it back (a desk window has none to take). */
static bool full, full_mine;
static tv_weak_t weak;
static tui_rect set_hit;             /* a square face: the picture itself is the FULL key */
static uint32_t full_ms;

/* ------------------------------------------------------------ options */

/* Everything OPTIONS sets, saved as two packed words and a frequency
   (scr_tv_logic.h). The band lives in `band` while the screen runs. */
static tv_ui_opts_t o;

static void defaults(void) { tv_ui_opts_defaults(&o); }

static void load(void)
{
    uint32_t a = 0, b = 0, f = 0;
    const bool saved = settings_get_tv(&a, &b, &f);
    (void)tv_ui_opts_unpack(&o, saved, a, b, f);
    band = o.band;
}

static void apply(void)
{
#if TV_LAB_HAS_CONFIG
    const tv_lab_config_t c = {
        .search_on_loss = o.other_band, .lock_timeout_ms = (uint16_t)(400 + 200 * o.lockx),
        .use_parity = o.parity, .conceal = o.conceal, .jitter_ms = (uint16_t)(50 * o.jitter),
        .mute_on_loss = !o.keep_sound, .volume = o.volume, .half_res = o.half,
    };
    (void)tv_lab_config_set(&c);
#endif
#if TV_LAB_UI_EXTRAS
    tv_lab_mute(o.mute);
#endif
}

static void save(void)
{
    uint32_t a, b, f;
    o.band = (uint8_t)(band & 1);
    tv_ui_opts_pack(&o, &a, &b, &f);
    settings_set_tv(a, b, f);
}

static void changed(void) { apply(); save(); }

/* --------------------------------------------------------- receiver view */

#define A(fg) TUI_ATTR((fg), TUI_BLACK)
#define BRIGHT(h) A((uint8_t)((h) | TUI_BRIGHT))
#define DIM LS_ATTR_DIM
#define FAINT LS_ATTR_FAINT
#define TXT A(TUI_WHITE)
#define OSD TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)

/* What the screen shows, read once per draw from the receiver. */
typedef struct {
    bool running, locked, clock_ok, sound_on, sound_live;
    uint8_t hh, mm, ss;                     /* station time, UTC */
    int16_t rssi_dbm;                       /* INT16_MIN when unknown */
    int16_t air_dbm;                        /* the channel with no station on it, INT16_MIN when unknown */
    bool weak;                              /* packets come, all of them broken: a station too weak to show */
    uint16_t loss_pm, fps10, width, height;
    uint32_t freq_hz, bitrate, since_ms, pkts, missed, pkts_s, fec_fixed, tune_ms;
    uint32_t frames_full, frames_fixed, frames_lost;
    float sound_level;                      /* 0..1 */
    char programme[64];
    int nline;                              /* services in the lineup, 0 unknown */
    int cur;                                /* index into it, -1 none */
} view_t;

#ifdef TV_LAB_MAX_CHANNELS
EXT_RAM_BSS_ATTR static tv_lab_channel_t s_line[MAX_CH];
EXT_RAM_BSS_ATTR static tv_lab_found_t s_found[8];
#endif
/* The picture on the glass is the receiver's buffer, read when the panel is
   presented after draw, so the lease is held until the next draw. */
static tv_lab_frame_t s_frame;
#if TV_LAB_UI_EXTRAS
EXT_RAM_BSS_ATTR static tv_lab_tape_t s_tape;
#endif

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void say(const char *t) { snprintf(feedback, sizeof(feedback), "%s", t); feedback_ms = now_ms(); }

/* What the last start was refused with: the page says it for as long as nothing runs. */
static esp_err_t s_refused;
static uint32_t s_try_ms;
static uint8_t s_tries;
static bool radio_missing(void) { return s_refused == ESP_ERR_NOT_FOUND || s_refused == ESP_ERR_NOT_SUPPORTED; }
#if LS_TV_RX_USB
#include "w16_tv.h"
#endif
/* once each time it is plugged in, so a receiver that will not start is not tried every frame */
static bool radio_came(void)
{
#if LS_TV_RX_USB
    static bool was;
    const bool here = ls_w16_present(), came = here && !was;
    was = here;
    return came && radio_missing();
#else
    return false;   /* its radio is on the board */
#endif
}

static const char *no_radio(void) { return ls_tui_is_square() ? "The W16 radio is not plugged in" : "No LAKE TV radio is fitted"; }
static const char *why_off(void)
{
    if (radio_missing()) return no_radio();
    if (s_refused == ESP_ERR_NO_MEM) return "No memory free for the picture";
    if (s_refused == ESP_ERR_TIMEOUT || s_refused == ESP_ERR_INVALID_STATE) return "Another app has the radio";
    if (s_refused) return "The receiver did not start";
    return ls_tui_is_square() ? "the receiver is stopped" : "Off. CH + tunes in";
}
static void say_err(const char *what, esp_err_t e)
{
    if (e != ESP_OK) {
        char t[64];
        if (e == ESP_ERR_NOT_FOUND) snprintf(t, sizeof(t), "%s", no_radio());
        else snprintf(t, sizeof(t), "%s: %s", what, esp_err_to_name(e));
        say(t);
    }
}

static void drop_frame(void)
{
    if (s_frame.pixels) tv_lab_frame_release(&s_frame);
}

static int kind_at(int i)
{
#ifdef TV_LAB_MAX_CHANNELS
    if (i >= 0 && i < MAX_CH) return (int)s_line[i].kind;
#endif
    (void)i;
    return M_TV;
}

/* Lineup entries of one mode, in lineup order. */
static int of_mode(const view_t *v, int m, int *idx)
{
    return tv_ui_of_kind(s_line, v->nline, m, idx);
}

static void read_view(view_t *v)
{
    tv_lab_stats_t s = { 0 };
    tv_lab_stats(&s);
    memset(v, 0, sizeof(*v));
    v->cur = -1;
    v->running = s.running;
    v->locked = s.running && s.locked;
    v->clock_ok = s.clock_valid;
    v->hh = s.hour; v->mm = s.minute; v->ss = s.second;
    v->freq_hz = s.freq_hz;
    v->bitrate = s.rate_bps;
    const uint32_t now = now_ms();
    v->since_ms = s.last_packet_ms && now >= s.last_packet_ms ? now - s.last_packet_ms : UINT32_MAX;
    v->pkts = s.packets;
    v->missed = s.missed;
    v->pkts_s = (uint32_t)(s.packets_per_s + 0.5f);
    v->fec_fixed = s.fec_fixes;
    v->rssi_dbm = v->locked && s.rssi_dbm > -190.0f ? (int16_t)(s.rssi_dbm - 0.5f) : INT16_MIN;
    v->air_dbm = INT16_MIN;
#if TV_LAB_HAS_AIR
    tv_lab_air_t air;
    if (v->running && !v->locked && tv_lab_air(&air)) { v->air_dbm = air.mean_dbm; v->weak = air.broken >= 3; }
#endif
    v->loss_pm = (uint16_t)(s.loss_pct * 10.0f + 0.5f);
    v->fps10 = (uint16_t)(s.fps * 10.0f + 0.5f);
    v->sound_on = !s.muted;
    v->sound_live = s.sound;
    v->sound_level = s.audio_rms >= 8000u ? 1.0f : (float)s.audio_rms / 8000.0f;
    snprintf(v->programme, sizeof(v->programme), "%s", s.title);
    v->frames_full = s.full_frames;
    v->frames_lost = s.lost_frames;
#if TV_LAB_UI_EXTRAS
    v->frames_fixed = tv_lab_fixed_frames();
    if (v->frames_fixed > v->frames_full) v->frames_fixed = v->frames_full;
    v->frames_full -= v->frames_fixed;
    v->tune_ms = tv_lab_tune_ms();
    tv_lab_tape(&s_tape);
#endif
#ifdef TV_LAB_MAX_CHANNELS
    if (v->running) {
        v->nline = tv_lab_lineup(s_line, MAX_CH);
        if (v->nline < 0) v->nline = 0;
        const uint8_t n = tv_lab_channel_now();
        for (int i = 0; i < v->nline; i++) if (s_line[i].number == n) v->cur = i;
        if (v->cur >= 0) mode = kind_at(v->cur);       /* the receiver's choice is the truth */
    }
#endif
    /* newest picture first, then let the old one go; TV mode only */
    tv_lab_frame_t f = { 0 };
    if (v->running && mode == M_TV && tv_lab_frame_acquire(&f)) {
        drop_frame();
        s_frame = f;
    } else if (!v->running || mode != M_TV) drop_frame();
    v->width = s_frame.pixels ? s_frame.width : 576;
    v->height = s_frame.pixels ? s_frame.height : 320;
}

/* The station's clock in the board's zone; false without a station clock. */
static bool local_clock(const view_t *st, struct tm *out, char *abbr, size_t n)
{
    if (!st->clock_ok) return false;
    const time_t now = time(NULL);
    const time_t utc = now / 86400 * 86400 + st->hh * 3600 + st->mm * 60 + st->ss;
    if (!ls_tz_local(utc, out)) return false;
    ls_tz_abbr(out, abbr, n);
    return true;
}

/* ------------------------------------------------------------ drawing */

static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }
static void putf(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *fmt, ...)
    __attribute__((format(printf, 6, 7)));
static void putf(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *fmt, ...)
{
    char t[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    tui_put_str(sf, c, x, y, t, at);
}
static void right(tui_surface *sf, tui_rect c, int y, const char *s, uint8_t at)
{
    put(sf, c, c.x + c.w - (int)strlen(s), y, s, at);
}

/* Taps that are not buttons: guide rows, scan finds, text page edges. */
enum { H_CHANNEL, H_FOUND, H_PAGE_PREV, H_PAGE_NEXT, H_PAGE, H_START, H_SCAN, H_AIM };
EXT_RAM_BSS_ATTR static struct { tui_rect r; int kind, arg; } hits[MAX_HITS];
static int nhits;
static void hit(tui_rect r, int kind, int arg)
{
    if (nhits < MAX_HITS) { hits[nhits].r = r; hits[nhits].kind = kind; hits[nhits].arg = arg; nhits++; }
}

/* Seven-segment digits, three cells wide and three tall, as on a cable box's
   LED window and an old set's on-screen number. '-' is the middle bar alone. */
static const char *const SEG[11][3] = {
    { " _ ", "| |", "|_|" }, { "   ", "  |", "  |" }, { " _ ", " _|", "|_ " }, { " _ ", " _|", " _|" },
    { "   ", "|_|", "  |" }, { " _ ", "|_ ", " _|" }, { " _ ", "|_ ", "|_|" }, { " _ ", "  |", "  |" },
    { " _ ", "|_|", "|_|" }, { " _ ", "|_|", " _|" }, { "   ", " _ ", "   " },
};
/* Draws `s` (digits and '-') from x; on glass only the lit strokes are
   marked, so the picture shows between them. Answers the width. */
static int segments(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at, bool glass)
{
    int cx = x;
    for (; *s; s++, cx += 4) {
        const int d = *s >= '0' && *s <= '9' ? *s - '0' : 10;
        for (int r = 0; r < 3; r++)
            for (int k = 0; k < 3; k++) {
                const char ch = SEG[d][r][k];
                if (ch == ' ') continue;
                if (glass) ls_tui_put_glass(sf, c, cx + k, y + r, ch, at);
                else tui_put_char(sf, c, cx + k, y + r, ch, at);
            }
    }
    return cx - x - 1;
}

/* Signal quality as a hue: what a viewer would call strong, fair, weak. */
static uint8_t level_hue(int dbm) { return dbm >= -80 ? TUI_GREEN : dbm >= -95 ? TUI_YELLOW : TUI_RED; }
static const char *level_word(int dbm) { return dbm >= -60 ? "strong" : dbm >= -80 ? "good" : dbm >= -95 ? "fair" : "weak"; }
static uint8_t loss_hue(unsigned pm) { return pm < 10 ? TUI_GREEN : pm < 50 ? TUI_YELLOW : TUI_RED; }
static uint8_t mode_hue(int m) { return m == M_RADIO ? TUI_MAGENTA : m == M_TEXT ? TUI_YELLOW : TUI_CYAN; }

static uint32_t sample_ms(void) { static const uint32_t ms[3] = { 1250, 2500, 6250 }; return ms[o.span % 3]; }

static void tile_note(const view_t *st);
static void sample(const view_t *st)
{
    const uint32_t now = now_ms();
    if (st->locked && !was_locked) lock_ms = now;
    if (st->running) {
        uint32_t by[TV_RATE_LANES] = { st->pkts };
#if TV_LAB_HAS_SORTS
        uint32_t k[TV_SORTS];
        tv_lab_sorts(k);
        by[TV_RATE_MINE] = k[TV_SORT_PICTURE] + k[TV_SORT_SOUND];
        by[TV_RATE_OTHER] = k[TV_SORT_OTHER];
        by[TV_RATE_GUIDE] = k[TV_SORT_GUIDE];
        by[TV_RATE_REPAIR] = k[TV_SORT_REPAIR];
#endif
        (void)tv_rate_add(&rate, by, st->missed, st->fec_fixed, now);
    }
    was_locked = st->locked;
    if (hist_n && now - hist_ms < sample_ms()) return;
    hist_ms = now;
    if (st->locked && st->cur >= 0) tile_note(st);
    memmove(hist + 1, hist, sizeof(hist) - sizeof(hist[0]));
    hist[0] = st->running && st->locked && st->rssi_dbm != INT16_MIN ? st->rssi_dbm : INT16_MIN;
    if (hist_n < HIST) hist_n++;
}

/* The number a viewer sees: the station's for TV, 1..N for radio. */
static int shown_number(const view_t *st, int i)
{
    return tv_ui_shown_number(s_line, st->nline, i);
}
static const char *service_name(int i)
{
#ifdef TV_LAB_MAX_CHANNELS
    if (i >= 0) return s_line[i].name;
#endif
    (void)i;
    return "LAKE TV";
}

/* HOME's tile: the channel this set was last on, "" until there is one. */
static char s_tile[14];
const char *ls_tv_tile_name(void) { return s_tile; }
static void tile_note(const view_t *st) { snprintf(s_tile, sizeof(s_tile), "%d %.10s", shown_number(st, st->cur), service_name(st->cur)); }

/* What the LED window and the on-screen number read now. */
static void number_text(const view_t *st, char *out, size_t n)
{
    if (dial[0]) snprintf(out, n, "%s%s", dial, dial[1] ? "" : "-");
    else if (mode == M_TEXT) snprintf(out, n, "%s", page_entry[0] ? page_entry : "");
    else if (st->cur >= 0) snprintf(out, n, "%02d", shown_number(st, st->cur));
    else snprintf(out, n, "--");
    if (mode == M_TEXT && !page_entry[0]) snprintf(out, n, "%u", (unsigned)text_page);
}

/* Rabbit ears on the plate: the waves light only while packets land. */
/* The rows a finger slides over: the guide's, the lineup's or the stations
   found. Only one of them is on the screen at a time. */
static ls_slide_pick_t list_drag;
static int list_top, row_sel = -1;      /* the lineup's or the found one slid to */
static int open_kind = -1, open_arg;    /* what the key under that list does */
static void draw_ears(tui_surface *sf, tui_rect c, int x, int y, const view_t *st)
{
    const uint8_t mast = st->running ? BRIGHT(TUI_CYAN) : A(TUI_CYAN);
    const bool live = st->running && st->locked && st->since_ms < 400;
    put(sf, c, x, y,     "\\     /", mast);
    put(sf, c, x, y + 1, " \\   /", mast);
    put(sf, c, x, y + 2, "  \\ /", mast);
    put(sf, c, x, y + 3, ".--V--.", A(TUI_WHITE));
    put(sf, c, x, y + 4, "'-----'", A(TUI_WHITE));
    put(sf, c, x + 7, y, live ? ")))" : st->running ? ") )" : "   ", live ? BRIGHT(level_hue(st->rssi_dbm)) : DIM);
    tui_put_char(sf, c, x + 3, y + 4, '*', st->locked ? BRIGHT(TUI_GREEN) : st->running ? BRIGHT(TUI_RED) : FAINT);
}

static void draw_header(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    const char *chip = !st->running ? "OFF" : st->locked ? "ON AIR" : st->weak ? "WEAK" : "NO SIGNAL";
    const uint8_t chip_hue = !st->running ? TUI_WHITE : st->locked ? TUI_GREEN : TUI_RED;
    const tui_rect in = ls_plate(sf, a, r, TUI_CYAN, "LAKE TV", chip, chip_hue);
    if (in.w <= 0) return;
    draw_ears(sf, in, in.x, in.y, st);
    const int x = in.x + 12;
    struct tm lt;
    char abbr[12] = "", t[16];
    const bool clock = local_clock(st, &lt, abbr, sizeof(abbr));
    const bool h24 = ls_tz_24h();
    if (clock) snprintf(t, sizeof(t), "%d:%02d", h24 ? lt.tm_hour : (lt.tm_hour + 11) % 12 + 1, lt.tm_min);
    else snprintf(t, sizeof(t), "%u", (unsigned)((st->running ? st->freq_hz : (band ? 2445000000u : 915000000u)) / 1000000u));
    const int ex = ls_calls_big_text(sf, in, x, in.y, t, clock ? BRIGHT(TUI_CYAN) : A(TUI_CYAN));
    if (clock) putf(sf, in, ex + 1, in.y + 2, DIM, "%s %s", h24 ? "" : lt.tm_hour < 12 ? "AM" : "PM", abbr);
    else put(sf, in, ex + 1, in.y + 2, "MHz", DIM);
    if (st->programme[0]) putf(sf, in, x, in.y + 3, BRIGHT(TUI_WHITE), "%.*s", in.x + in.w - x, st->programme);
    else put(sf, in, x, in.y + 3, st->running ? (st->locked ? "On air" : "Waiting for the station") : "Off", DIM);
    if (mode == M_TEXT) putf(sf, in, x, in.y + 4, BRIGHT(mode_hue(mode)), "TEXT  P%u", (unsigned)text_page);
    else if (st->cur < 0) putf(sf, in, x, in.y + 4, A(mode_hue(mode)), "%s --", mode == M_RADIO ? "RADIO" : "CH");
    else putf(sf, in, x, in.y + 4, BRIGHT(mode_hue(mode)), "%s %d  %.12s", mode == M_RADIO ? "RADIO" : "CH",
              shown_number(st, st->cur), service_name(st->cur));
    char f[24];
    snprintf(f, sizeof(f), "%u MHz", (unsigned)((st->running ? st->freq_hz : (band ? 2445000000u : 915000000u)) / 1000000u));
    right(sf, in, in.y + 4, f, BRIGHT(TUI_WHITE));
}

/* Picture rows for `cols` columns of a w x h picture on 10 x 17 cells. */
static int picture_rows(int cols, int w, int h)
{
    if (w <= 0 || h <= 0) { w = 16; h = 9; }
    int rows = (cols * 10 * h + w * 17 / 2) / (w * 17);
    return rows < 4 ? 4 : rows;
}

/* What there is to say of LAKE TV without its radio: the channel seen last,
   kept in one line on the card, and what was recorded. */
#ifdef ESP_PLATFORM
#define TV_DIR "/sdcard/tv"
#else
#define TV_DIR "sdcard/tv"
#endif
static struct { long at; unsigned mhz; int number, recs, pics; char name[24]; bool read, seen; } known;
static void known_read(void)
{
    if (known.read) return;
    known.read = true;
    FILE *f = fopen(TV_DIR "/last.txt", "r");
    char line[64];
    if (f) {
        if (fgets(line, sizeof(line), f) && sscanf(line, "%ld %u %d %23[^\n]", &known.at, &known.mhz, &known.number, known.name) != 4) known.name[0] = 0;
        fclose(f);
    }
    known.recs = known.pics = 0;
    DIR *d = opendir(TV_DIR);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        if (!strncmp(e->d_name, "rec-", 4)) known.recs++;
        else if (!strncmp(e->d_name, "snap-", 5)) known.pics++;
    }
    closedir(d);
}
static void known_note(const view_t *st)
{
    const time_t t = time(NULL);
    if (!st->locked || st->cur < 0 || t < 1700000000) return;
    known.at = (long)t;
    known.mhz = (unsigned)(st->freq_hz / 1000000u);
    known.number = shown_number(st, st->cur);
    snprintf(known.name, sizeof(known.name), "%s", service_name(st->cur));
    known.seen = true;
}
static void known_keep(void)
{
    if (!known.seen) return;
    known.seen = false;
    FILE *f = fopen(TV_DIR "/last.txt", "w");
    if (!f) return;         /* no card, or nothing was ever recorded on it */
    fprintf(f, "%ld %u %d %s\n", known.at, known.mhz, known.number, known.name);
    fclose(f);
}
static void draw_known(tui_surface *sf, tui_rect r)
{
    static const char MON[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    known_read();
    int y = r.y;
    if (!known.name[0] && !(known.recs + known.pics)) put(sf, r, r.x, y, "No station seen yet, nothing recorded", DIM);
    struct tm at;
    if (known.name[0] && y + 1 < r.y + r.h) {
        put(sf, r, r.x, y, "SEEN LAST", DIM);
        putf(sf, r, r.x + 12, y++, BRIGHT(TUI_CYAN), "CH %d  %s", known.number, known.name);
        char when[24] = "", clock[12];
        const time_t t = (time_t)known.at;
        if (ls_tz_local(t, &at)) {
            ls_tz_clock_text(clock, sizeof(clock), at.tm_hour, at.tm_min, ls_tz_24h());
            snprintf(when, sizeof(when), ", %.3s %d, %s", MON + at.tm_mon % 12 * 3, at.tm_mday, clock);
        }
        putf(sf, r, r.x + 12, y++, TXT, "%u MHz%s", known.mhz, when);
        y++;
    }
    if (known.recs + known.pics && y < r.y + r.h) {
        put(sf, r, r.x, y, "ON THE CARD", DIM);
        putf(sf, r, r.x + 12, y, BRIGHT(TUI_WHITE), "%d recording%s, %d picture%s", known.recs, known.recs == 1 ? "" : "s", known.pics, known.pics == 1 ? "" : "s");
    }
}

/* No picture: blue raster lines on black, as a set with nothing on the
   input, and the channel number in green. Still; nothing here moves. */
static void blue_screen(tui_surface *sf, tui_rect a, tui_rect pic, const view_t *st, const char *word, const char *line)
{
    for (int y = pic.y; y < pic.y + pic.h; y += 2)
        for (int x = pic.x + 1; x < pic.x + pic.w - 1; x++) tui_put_char(sf, a, x, y, '-', A(TUI_BLUE));
    char num[8];
    number_text(st, num, sizeof(num));
    const int mid = pic.y + pic.h / 2 - (ls_tui_is_square() && !full && !st->locked ? 2 : 0);
    const int bw = (int)strlen(line) + 4 > 22 ? (int)strlen(line) + 4 : 22, bx = pic.x + (pic.w - bw) / 2;
    tui_fill(sf, tui_rect_make(bx, mid - 4, bw, 8), ' ', TXT);
    ls_rframe(sf, a, tui_rect_make(bx, mid - 4, bw, 8), '-', A(TUI_BLUE));
    const int nw = (int)strlen(num) * 4 - 1;
    if (st->running) segments(sf, a, bx + (bw - nw) / 2, mid - 3, num, OSD, false);
    put(sf, a, pic.x + (pic.w - (int)strlen(word)) / 2, mid + 1, word, !st->running ? BRIGHT(TUI_WHITE) : st->weak ? BRIGHT(TUI_YELLOW) : OSD);
    put(sf, a, bx + (bw - (int)strlen(line)) / 2, mid + 2, line, DIM);
    if (!ls_tui_is_square() || full || st->locked || (!st->running && radio_missing())) return;
    /* the one key that gets a picture back, on the glass itself */
    const char *k = st->running ? "FIND STATIONS" : "START";
    const tui_rect key = tui_rect_make(pic.x + (pic.w - 19) / 2, pic.y + pic.h - 3, 19, 3);
    tui_fill(sf, key, ' ', TXT);
    ls_rframe(sf, a, key, '-', BRIGHT(TUI_GREEN));
    put(sf, a, key.x + (key.w - (int)strlen(k)) / 2, key.y + 1, k, BRIGHT(TUI_WHITE));
    hit(key, st->running ? H_SCAN : H_START, 0);
}

/* The green on-screen number, top right, and MUTE top left, as glass. */
static void draw_osd(tui_surface *sf, tui_rect a, tui_rect pic, const view_t *st)
{
    const bool show = dial[0] || o.osd == 3 || (o.osd && now_ms() < osd_until);
    /* the radio page has its number and name above the set on the square glass */
    if (show && !(ls_tui_is_square() && !full && !dial[0] && mode == M_RADIO)) {
        char num[8];
        number_text(st, num, sizeof(num));
        const int w = (int)strlen(num) * 4 - 1;
        segments(sf, a, pic.x + pic.w - 2 - w, pic.y + 1, num, OSD, true);
        if (!dial[0]) {
            const char *nm = service_name(st->cur);
            const int x0 = pic.x + pic.w - 2 - (int)strlen(nm);
            for (int i = 0; nm[i]; i++) ls_tui_put_glass(sf, a, x0 + i, pic.y + 4, nm[i], OSD);
        }
    }
    /* bottom left, as a 90s set put it: the top left is where stations put their own logo */
    if (o.mute) {
        static const char m[] = "MUTE";
        for (int i = 0; m[i]; i++) ls_tui_put_glass(sf, a, pic.x + 2 + i, pic.y + pic.h - 2, m[i], OSD);
    }
    if (surfing) {
        static const char m[] = "SURF";
        for (int i = 0; m[i]; i++) ls_tui_put_glass(sf, a, pic.x + (o.mute ? 8 : 2) + i, pic.y + pic.h - 2, m[i], OSD);
    }
}

static void draw_picture_area(tui_surface *sf, tui_rect a, tui_rect pic, const view_t *st)
{
    if (st->locked && s_frame.pixels) {
        for (int y = pic.y; y < pic.y + pic.h; y++)
            for (int x = pic.x; x < pic.x + pic.w; x++)
                tui_put_char(sf, a, x, y, LS_TUI_IMAGE_CELL, TUI_ATTR(TUI_BLACK, TUI_BLACK));
        ls_tui_image(pic, s_frame.pixels, s_frame.width, s_frame.height, s_frame.serial);
        draw_osd(sf, a, pic, st);
        return;
    }
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    char t[48];
    if (st->running && !full) snprintf(t, sizeof(t), "%s", st->weak ? "only broken packets" : "listening");
    else if (st->running) snprintf(t, sizeof(t), st->weak ? "only broken packets on %u MHz" : "listening on %u MHz", (unsigned)(st->freq_hz / 1000000u));
    else snprintf(t, sizeof(t), "%s", why_off());
    blue_screen(sf, a, pic, st, st->running ? (st->locked ? "TUNING" : st->weak ? "TOO WEAK" : "NO SIGNAL") : "OFF", t);
}

/* RADIO: the station's real sound levels, 50 ms each, as a mirrored braille
   envelope across the screen, newest at the right. */
static void draw_radio_area(tui_surface *sf, tui_rect a, tui_rect pic, const view_t *st)
{
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    const int x = pic.x + 2;
    put(sf, a, x, pic.y + 1, ".-----------------.", A(TUI_MAGENTA));
    put(sf, a, x, pic.y + 2, "| (((  RADIO  ))) |", A(TUI_MAGENTA));
    put(sf, a, x, pic.y + 3, "|  :::::::::::  o |", A(TUI_MAGENTA));
    put(sf, a, x, pic.y + 4, "'-----------------'", A(TUI_MAGENTA));
    tui_put_char(sf, a, x + 16, pic.y + 3, 'o', st->sound_live ? BRIGHT(TUI_GREEN) : FAINT);
    const int tx = x + 22;
    putf(sf, a, tx, pic.y + 1, BRIGHT(TUI_WHITE), "%.*s", pic.x + pic.w - tx - 1, st->programme[0] ? st->programme : "No programme name");
    putf(sf, a, tx, pic.y + 2, st->sound_on ? A(TUI_MAGENTA) : DIM, "%s", !st->sound_on ? LS_KEYS("muted (U)", "muted") : st->sound_live ? "sound on" : "no sound yet");
#ifdef TV_LAB_MAX_CHANNELS
    if (st->cur >= 0 && s_line[st->cur].next[0])
        putf(sf, a, tx, pic.y + 3, DIM, "next  %.*s", pic.x + pic.w - tx - 7, s_line[st->cur].next);
#endif
    const int rows = pic.h - 8, w = pic.w - 4;
    if (rows < 2 || w < 4) return;
    const int y0 = pic.y + 6, mid2 = rows * 2;      /* half-height in dots */
#ifdef TV_LAB_MAX_CHANNELS
    uint8_t lv[2 * 64];
    const int n = 2 * w < (int)sizeof(lv) ? 2 * w : (int)sizeof(lv);
    tv_lab_levels(lv, n);
    for (int col = 0; col < n / 2; col++) {
        int h2[2];
        for (int k = 0; k < 2; k++) h2[k] = lv[col * 2 + k] * mid2 / 255;
        for (int r = 0; r < rows; r++) {
            int bits = 0;
            for (int k = 0; k < 2; k++)
                for (int d = 0; d < 4; d++) {
                    const int dot = r * 4 + d;                     /* 0 at the top */
                    const int off = dot < mid2 ? mid2 - 1 - dot : dot - mid2;
                    if (off < h2[k]) {
                        static const int bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
                        bits |= bit[k][d];
                    }
                }
            if (bits) ls_braille_put(sf, a, pic.x + 2 + col, y0 + r, (int16_t)(0x2800 | bits),
                                     col >= n / 2 - 2 ? BRIGHT(TUI_MAGENTA) : A(TUI_MAGENTA));
            else if (r == rows / 2) tui_put_char(sf, a, pic.x + 2 + col, y0 + r, '-', FAINT);
        }
    }
    /* MUTE sits at the bottom left of the screen; the time scale starts after it */
    const int lx = pic.x + 2 + (o.mute ? 6 : 0);
    putf(sf, a, lx, y0 + rows, FAINT, "%-*s%s", w - 3 - (lx - pic.x - 2), "5 s ago", "now");
#else
    ls_plate_meter(sf, a, pic.x + 2, y0 + rows / 2, w, st->sound_live ? st->sound_level : 0.0f, TUI_MAGENTA);
    put(sf, a, pic.x + 2, y0 + rows / 2 + 1, "level history needs a newer receiver", FAINT);
#endif
    draw_osd(sf, a, pic, st);
}

/* TEXT: the LAKETEXT page, drawn in the grid itself. */
static void draw_text_area(tui_surface *sf, tui_rect a, tui_rect pic, const view_t *st)
{
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
#ifdef TV_LAB_TEXT_COLS
    EXT_RAM_BSS_ATTR static tv_lab_text_t page;
    const bool have = tv_lab_text(text_page, &page);
    const bool sq = ls_tui_is_square() && !full;     /* its number and the clock are above the set */
    char head[64];
    if (page_entry[0]) snprintf(head, sizeof(head), "P%-3s", page_entry);
    else snprintf(head, sizeof(head), "P%u", (unsigned)text_page);
    if (!sq) {
        put(sf, a, pic.x + 1, pic.y, head, OSD);
        put(sf, a, pic.x + 7, pic.y, "LAKETEXT", BRIGHT(TUI_YELLOW));
    }
    struct tm lt;
    char abbr[12] = "";
    if (!sq && local_clock(st, &lt, abbr, sizeof(abbr))) {
        char c[24];
        snprintf(c, sizeof(c), "%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
        right(sf, tui_rect_make(pic.x, pic.y, pic.w - 1, 1), pic.y, c, BRIGHT(TUI_WHITE));
    }
    int x0 = pic.x + (pic.w - TV_LAB_TEXT_COLS) / 2;
    if (sq && have) {
        int lo = TV_LAB_TEXT_COLS, hi = 0;
        for (int r = 0; r < TV_LAB_TEXT_ROWS; r++)
            for (int c = 0; c < TV_LAB_TEXT_COLS; c++)
                if (page.ch[r][c] > ' ' && page.ch[r][c] <= '~') { if (c < lo) lo = c; if (c > hi) hi = c; }
        if (lo <= hi) x0 = pic.x + (hi - lo + 1 < pic.w ? 1 : 0) - lo;
    } else if (sq) x0 = pic.x + 1;
    const int y0 = pic.y + !sq;
    if (have) {
        for (int r = 0; r < TV_LAB_TEXT_ROWS && y0 + r < pic.y + pic.h; r++)
            for (int c = 0; c < TV_LAB_TEXT_COLS; c++) {
                if (x0 + c < pic.x || x0 + c >= pic.x + pic.w) continue;
                const char ch = page.ch[r][c];
                if (ch <= ' ' || ch > '~') continue;
                const uint8_t h = page.hue[r][c] & 15;
                tui_put_char(sf, a, x0 + c, y0 + r, ch, h ? A(h) : DIM);
            }
    } else {
        uint16_t heard[40];
        const int n = tv_lab_text_index(heard, 40);
        putf(sf, a, x0, y0 + 2, BRIGHT(TUI_YELLOW), "Page %u not heard yet", (unsigned)text_page);
        put(sf, a, x0, y0 + 3, "Pages come round about every 30 seconds.", DIM);
        if (n > 0) {
            put(sf, a, x0, y0 + 5, "Heard so far:", TXT);
            int x = x0, y = y0 + 6;
            for (int i = 0; i < n; i++) {
                if (x + 4 > x0 + TV_LAB_TEXT_COLS) { x = x0; y++; }
                putf(sf, a, x, y, A(TUI_YELLOW), "%u", (unsigned)heard[i]);
                hit(tui_rect_make(x, y, 3, 1), H_PAGE, heard[i]);
                x += 4;
            }
        }
    }
    /* the left and right thirds of the page turn it, like a remote's arrows */
    hit(tui_rect_make(pic.x, pic.y + 1, pic.w / 3, pic.h - 1), H_PAGE_PREV, 0);
    hit(tui_rect_make(pic.x + pic.w - pic.w / 3, pic.y + 1, pic.w / 3, pic.h - 1), H_PAGE_NEXT, 0);
#else
    blue_screen(sf, a, pic, st, "TEXT", "LAKETEXT needs a newer receiver");
#endif
}

/* The cable box under the set: LED channel number, what is on, the modes
   with their lamps, and the power and record lamps on its top edge. */
static void draw_box(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    ls_rframe(sf, a, r, '-', A(TUI_WHITE));
    put(sf, a, r.x + 2, r.y, r.w >= 40 ? " LAKESHARK CABLE " : " CABLE ", BRIGHT(TUI_WHITE));
    bool rec = false;
#if TV_LAB_HAS_RECORD
    rec = tv_lab_recording();
#endif
    const int lx = r.x + r.w - 19;
    put(sf, a, lx - 1, r.y, " (", A(TUI_WHITE));
    tui_put_char(sf, a, lx + 1, r.y, '*', st->locked ? BRIGHT(TUI_GREEN) : st->running ? BRIGHT(TUI_RED) : FAINT);
    put(sf, a, lx + 2, r.y, ") PWR  (", A(TUI_WHITE));
    tui_put_char(sf, a, lx + 10, r.y, rec ? '*' : ' ', BRIGHT(TUI_RED));
    put(sf, a, lx + 11, r.y, ") REC ", A(TUI_WHITE));
    char num[8];
    number_text(st, num, sizeof(num));
    const int nw = segments(sf, a, r.x + 2, r.y + 1, num, st->locked ? BRIGHT(TUI_RED) : A(TUI_RED), false);
    const int tx = r.x + 2 + nw + 3, tw = r.x + r.w - 11 - tx;
    putf(sf, a, tx, r.y + 1, BRIGHT(TUI_WHITE), "%.*s", tw, mode == M_TEXT ? "LAKETEXT" : st->cur >= 0 ? service_name(st->cur) : "LAKE TV");
    if (!st->locked) put(sf, a, tx, r.y + 2, st->running ? "searching" : "off", DIM);
    else if (mode == M_TEXT) {
        int heard = 0;
#ifdef TV_LAB_TEXT_COLS
        uint16_t p[100];
        heard = tv_lab_text_index(p, 100);
#endif
        putf(sf, a, tx, r.y + 2, TXT, "P%u  %d pages heard", (unsigned)text_page, heard < 0 ? 0 : heard);
    } else putf(sf, a, tx, r.y + 2, TXT, "%.*s", tw, st->programme[0] ? st->programme : "-");
    char info[48];
    if (!st->locked) snprintf(info, sizeof(info), "%u MHz", (unsigned)((st->running ? st->freq_hz : (band ? 2445000000u : 915000000u)) / 1000000u));
    else if (mode == M_TV && tw < 18) snprintf(info, sizeof(info), "%ux%u %u fps", (unsigned)st->width, (unsigned)st->height,
                                          (st->fps10 + 5u) / 10u);
    else if (mode == M_TV) snprintf(info, sizeof(info), "%ux%u  %u.%u fps", (unsigned)st->width, (unsigned)st->height,
                               st->fps10 / 10u, st->fps10 % 10u);
    else snprintf(info, sizeof(info), "%u.%02u Mbit/s", (unsigned)(st->bitrate / 1000000u), (unsigned)(st->bitrate / 10000u % 100u));
    putf(sf, a, tx, r.y + 3, DIM, "%.*s", tw, info);
    for (int m = 0; m < M_COUNT; m++) {
        tui_put_char(sf, a, r.x + r.w - 9, r.y + 1 + m, m == mode ? '*' : 'o', m == mode ? BRIGHT(mode_hue(m)) : FAINT);
        put(sf, a, r.x + r.w - 7, r.y + 1 + m, MODE_NAME[m], m == mode ? BRIGHT(mode_hue(m)) : DIM);
    }
}

static void full_apply(bool on)
{
    if (on && !ls_tui_screen_is_full()) { ls_tui_screen_set_full(true); ls_tui_screen_keep_edges(); full_mine = true; }
    else if (!on && full_mine) { ls_tui_screen_set_full(false); full_mine = false; }
}

static void full_set(bool on)
{
    full = on;
    full_ms = now_ms();
    focus = -1;
    full_apply(on && view == V_WATCH);
}

/* Nothing but what is on: the picture as large as the glass takes it, sound
   levels over all of it, or the text page in the middle. The way out shows
   for the first seconds only. On a square glass a weak signal is said once,
   for five seconds, when it begins or when the picture is made full. */
static void draw_full(tui_surface *sf, tui_rect a, const view_t *st)
{
    tui_rect pic = a, hole;
    /* words and levels keep clear of the camera; a picture's bars already do */
    if (ls_tui_cutout(&hole)) {
        if (hole.y <= a.y) { pic.y = hole.y + hole.h; pic.h -= pic.y - a.y; }
        else if (hole.x > a.x + a.w / 2) pic.w = hole.x - a.x;
        else { pic.x = hole.x + hole.w; pic.w -= pic.x - a.x; }
    }
    if (st->running && st->locked && mode == M_RADIO) draw_radio_area(sf, a, pic, st);
    else if (st->running && st->locked && mode == M_TEXT) {
        if (pic.h > 24) { pic.y += (pic.h - 24) / 2; pic.h = 24; }
        draw_text_area(sf, a, pic, st);
    } else {
        pic = a;
        pic.h = picture_rows(a.w, st->width, st->height);
        if (pic.h > a.h) {
            pic.h = a.h;
            pic.w = (a.h * 17 * st->width + st->height * 5) / (st->height * 10);
            if (pic.w > a.w) pic.w = a.w;
        }
        pic.x += (a.w - pic.w) / 2;
        pic.y += (a.h - pic.h) / 2;
        draw_picture_area(sf, a, pic, st);
        if (st->locked && s_frame.pixels) ls_tui_image_fit();
    }
    const char *t = feedback[0] ? feedback : now_ms() - full_ms < 3000 && !ls_tui_is_square() ? LS_KEYS("Tap or Z: controls", "Tap: controls") : "";
    char tag[32];
    if (!t[0] && ls_tui_is_square() && weak.on && (now_ms() - weak.since_ms < 5000 || now_ms() - full_ms < 5000)) {
        snprintf(tag, sizeof(tag), " WEAK SIGNAL  %u%% lost ", st->loss_pm / 10u);
        t = tag;
    }
    int n = (int)strlen(t);
    if (n > pic.w - 2) n = pic.w - 2;
    /* one row under MUTE and SURF, which keep their corner */
    for (int i = 0; i < n; i++)
        ls_tui_put_glass(sf, a, pic.x + (pic.w - n) / 2 + i, pic.y + pic.h - 1, t[i], OSD);
}

static void draw_set(tui_surface *sf, tui_rect a, tui_rect bez, const view_t *st)
{
    ls_rframe(sf, a, bez, '=', BRIGHT(mode_hue(mode)));
    const tui_rect pic = tui_rect_make(bez.x + 1, bez.y + 1, bez.w - 2, bez.h - 2);
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) ls_dui_art_ground(sf, pic);          /* the glass is black in a grey window too */
#endif
    if (st->running && st->locked && mode == M_RADIO) draw_radio_area(sf, a, pic, st);
    else if (st->running && st->locked && mode == M_TEXT) draw_text_area(sf, a, pic, st);
    else draw_picture_area(sf, a, pic, st);
}

/* A square face: two rows above the set, so the picture gets the rest.
   Channel, name, strength and frequency; then what is on and how far in. */
static void draw_strip(tui_surface *sf, tui_rect a, const view_t *st)
{
    char t[48];
    const unsigned mhz = (unsigned)((st->running ? st->freq_hz : (band ? 2445000000u : 915000000u)) / 1000000u);
    if (mode == M_TEXT) snprintf(t, sizeof(t), "P%-3.3s", page_entry[0] ? page_entry : "");
    else if (dial[0]) snprintf(t, sizeof(t), "CH %s-", dial);
    else if (st->cur >= 0) snprintf(t, sizeof(t), "%s %d", mode == M_RADIO ? "RADIO" : "CH", shown_number(st, st->cur));
    else snprintf(t, sizeof(t), "%s", mode == M_RADIO ? "RADIO" : "TV");
    if (mode == M_TEXT && !page_entry[0]) snprintf(t, sizeof(t), "P%u", (unsigned)text_page);
    put(sf, a, a.x + 1, a.y, t, BRIGHT(mode_hue(mode)));
    int x = a.x + 2 + (int)strlen(t);
    snprintf(t, sizeof(t), "%u MHz", mhz);
    const int fx = a.x + a.w - 1 - (int)strlen(t);
    put(sf, a, fx, a.y, t, A(TUI_CYAN));
    /* five steps of strength, 10 dB each from -100: an old set's meter in lines */
    static const char step[] = ".:|||";
    const bool known = st->locked && st->rssi_dbm != INT16_MIN;
    const int lit = !known ? 0 : st->rssi_dbm >= -60 ? 5 : st->rssi_dbm <= -100 ? 1 : (st->rssi_dbm + 110) / 10;
    for (int i = 0; i < 5 && known; i++)          /* a receiver that sends no level has no meter */
        tui_put_char(sf, a, fx - 7 + i, a.y, step[i], i < lit ? BRIGHT(level_hue(st->rssi_dbm)) : FAINT);
    const char *nm = mode == M_TEXT ? "LAKETEXT" : st->locked ? service_name(st->cur) : !st->running ? "off" : st->weak ? "too weak" : "no signal";
    putf(sf, a, x, a.y, st->locked ? BRIGHT(TUI_WHITE) : st->running ? BRIGHT(TUI_RED) : DIM, "%.*s", fx - (known ? 8 : 1) - x, nm);
    t[0] = 0;
    int room = a.w - 2;
#ifdef TV_LAB_MAX_CHANNELS
    if (mode == M_TEXT) {
        uint16_t p[100];
        const int n = st->locked ? tv_lab_text_index(p, 100) : 0;
        if (n > 0) snprintf(t, sizeof(t), "%d pages heard", n);
    } else if (st->locked && st->cur >= 0 && s_line[st->cur].now_length_s) {
        const tv_lab_channel_t *c = &s_line[st->cur];
        const unsigned at = c->now_elapsed_s, of = c->now_length_s;
        snprintf(t, sizeof(t), "%u:%02u / %u:%02u", at / 60u, at % 60u, of / 60u, of % 60u);
    }
#endif
    if (t[0]) { right(sf, tui_rect_make(a.x, a.y, a.w - 1, 2), a.y + 1, t, A(mode_hue(mode))); room -= (int)strlen(t) + 1; }
    if (st->locked) putf(sf, a, a.x + 1, a.y + 1, mode == M_TEXT ? DIM : TXT, "%.*s", room, mode == M_TEXT ? "" : st->programme);
    else if (st->running && st->pkts && st->since_ms != UINT32_MAX) putf(sf, a, a.x + 1, a.y + 1, DIM, "last heard %" PRIu32 " s ago", st->since_ms / 1000u);
}

/* The link's numbers, set into the lower edge of the bezel. */
static void draw_link(tui_surface *sf, tui_rect a, int x, int y, const view_t *st)
{
    if (!st->running) return;
    const bool on = st->locked;
    char t[4][20];
    snprintf(t[0], sizeof(t[0]), " %u kbps ", tv_rate_all(&rate));
    if (mode == M_TV) snprintf(t[1], sizeof(t[1]), " %u.%u fps ", st->fps10 / 10u, st->fps10 % 10u);
    else snprintf(t[1], sizeof(t[1]), " %u pkt/s ", (unsigned)st->pkts_s);
    snprintf(t[2], sizeof(t[2]), " %u.%u%% lost ", st->loss_pm / 10u, st->loss_pm % 10u);
    if (st->rssi_dbm != INT16_MIN) snprintf(t[3], sizeof(t[3]), " %d dBm ", st->rssi_dbm);
    else if (mode == M_TV) snprintf(t[3], sizeof(t[3]), " %u pkt/s ", (unsigned)st->pkts_s);
    else t[3][0] = 0;
    const uint8_t at[4] = { BRIGHT(TUI_CYAN), BRIGHT(TUI_WHITE), BRIGHT(loss_hue(st->loss_pm)),
                            st->rssi_dbm != INT16_MIN ? BRIGHT(level_hue(st->rssi_dbm)) : BRIGHT(TUI_MAGENTA) };
    for (int i = 0; i < 4; i++) { put(sf, a, x, y, t[i], on ? at[i] : DIM); x += (int)strlen(t[i]); }
}

/* One line of the link, newest at the right, on a scale of its own. */
static void draw_lane(tui_surface *sf, tui_rect a, tui_rect r, int lane, uint8_t hue)
{
    static const uint8_t bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
    const int dots = r.h * 4;
    const uint16_t *v = rate.kbps[lane];
    unsigned lo, hi;
    tv_rate_span(&rate, lane, 2 * r.w, &lo, &hi);
    for (int col = 0; col < r.w; col++) {
        int a0[2] = { -1, -1 }, a1[2] = { -1, -1 };
        for (int k = 0; k < 2; k++) {
            const int i = (r.w - 1 - col) * 2 + (1 - k), p = i + 1;
            if (i >= rate.n || i >= TV_RATE_N) continue;
            const int h = v[i] <= lo ? 0 : (int)((v[i] - lo) * (unsigned)(dots - 1) / (hi - lo));
            const int was = p >= rate.n || p >= TV_RATE_N ? h : v[p] <= lo ? 0 : (int)((v[p] - lo) * (unsigned)(dots - 1) / (hi - lo));
            a0[k] = h < was ? h : was;
            a1[k] = h > was ? h : was;
            if (a0[k] < h) a0[k]++;                /* the earlier column has that dot */
        }
        for (int row = 0; row < r.h; row++) {
            int bits = 0;
            for (int k = 0; k < 2; k++)
                for (int d = 0; d < 4; d++) {
                    const int level = (r.h - 1 - row) * 4 + (3 - d);
                    if (a0[k] >= 0 && level >= a0[k] && level <= a1[k]) bits |= bit[k][d];
                }
            if (bits) ls_braille_put(sf, a, r.x + col, r.y + row, (int16_t)(0x2800 | bits), hue);
        }
    }
}

/* What the air carried in the last seconds, a line for each: this channel,
   the others that share the carrier, the guide and pages, and the repair
   packets. On top the packets that went missing hang down in red, and in
   yellow those the repair brought back. */
static void draw_rate(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    static const uint8_t bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
    static const uint8_t hue[TV_RATE_LANES] = { TUI_CYAN, TUI_MAGENTA, TUI_GREEN, TUI_YELLOW };
    static const char *const name[TV_RATE_LANES] = { "", "others", "guide", "repair" };
    enum { LABEL = 13 };
    if (r.h < 5) return;
    const tui_rect g = tui_rect_make(r.x + LABEL, r.y, r.w - LABEL, r.h);
    const unsigned lost = tv_rate_sum(rate.lost, 2 * g.w), mended = tv_rate_sum(rate.mended, 2 * g.w);
    int from = 0;
    if (weak.on) {                       /* the reason first, then as much of the marks as fits */
        putf(sf, a, r.x + 1, r.y, BRIGHT(TUI_YELLOW), "WEAK SIGNAL");
        putf(sf, a, r.x + 13, r.y, BRIGHT(TUI_RED), "%u lost", lost > 9999 ? 9999 : lost);
        from = 11;
    } else putf(sf, a, r.x + 1, r.y, lost ? BRIGHT(TUI_RED) : DIM, "lost   %4u", lost > 9999 ? 9999 : lost);
    (void)mended;
    for (int col = from; col < g.w; col++) {
        int bits = 0;
        bool red = false;
        for (int k = 0; k < 2; k++) {
            const int i = (g.w - 1 - col) * 2 + (1 - k);
            if (i >= rate.n || i >= TV_RATE_N) continue;
            const int m = tv_rate_mark(rate.lost[i] ? rate.lost[i] : rate.mended[i]);
            if (rate.lost[i]) red = true;
            for (int d = 0; d < m; d++) bits |= bit[k][d];
        }
        if (bits) ls_braille_put(sf, a, g.x + col, r.y, (int16_t)(0x2800 | bits), BRIGHT(red ? TUI_RED : TUI_YELLOW));
    }
    /* this channel gets every row the other three do not need */
    const int other = r.h >= 8 ? 2 : 1, mine = r.h - 1 - other - 2;
    const int h[TV_RATE_LANES] = { mine, other, 1, 1 };
    int y = r.y + 1;
    for (int l = 0; l < TV_RATE_LANES; l++) {
        const int at = y + (h[l] - 1) / 2;
        put(sf, a, r.x + 1, at, l ? name[l] : mode == M_RADIO ? "sound" : "picture", A(hue[l]));
        putf(sf, a, r.x + 8, at, BRIGHT(hue[l]), "%4u", tv_rate_now(&rate, l));
        draw_lane(sf, a, tui_rect_make(g.x, y, g.w, h[l]), l, BRIGHT(hue[l]));
        y += h[l];
    }
}

/* No station: the channel's own level, a look every few seconds, each as the
   span from its quietest reading to its loudest. A station too weak to lock
   lifts it, and so do the packets that came in broken. */
static void draw_air(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    enum { N = 96 };
    static int16_t lo[N], hi[N];
    static int n;
    static uint32_t seen;
    static tv_lab_air_t air;
#if TV_LAB_HAS_AIR
    if (!tv_lab_air(&air)) memset(&air, 0, sizeof(air));
#endif
    if (air.serial < seen || !air.serial) { n = 0; seen = 0; }
    if (air.serial > seen) {
        memmove(lo + 1, lo, sizeof(lo) - sizeof(lo[0]));
        memmove(hi + 1, hi, sizeof(hi) - sizeof(hi[0]));
        lo[0] = air.lo_dbm; hi[0] = air.hi_dbm;
        if (n < N) n++;
        seen = air.serial;
    }
    char f[16];
    snprintf(f, sizeof(f), "%u MHz", (unsigned)(st->freq_hz / 1000000u));
    put(sf, a, r.x + 1, r.y, f, A(TUI_CYAN));
    if (!n) { put(sf, a, r.x + 10, r.y, "measuring", DIM); return; }
    putf(sf, a, r.x + 10, r.y, BRIGHT(TUI_WHITE), "%d dBm", air.mean_dbm);
    putf(sf, a, r.x + 20, r.y, A(TUI_MAGENTA), "peak %d", air.hi_dbm);
    if (air.broken) putf(sf, a, r.x + 31, r.y, BRIGHT(TUI_YELLOW), "%u broken", (unsigned)(air.broken > 9999 ? 9999 : air.broken));
    static const uint8_t bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
    const tui_rect g = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1);
    int bot = 0, top = -200;
    for (int i = 0; i < n && i < 2 * g.w; i++) { if (lo[i] < bot) bot = lo[i]; if (hi[i] > top) top = hi[i]; }
    bot -= 3; top += 3;
    if (top - bot < 24) top = bot + 24;
    const int dots = g.h * 4;
    for (int col = 0; col < g.w; col++) {
        for (int row = 0; row < g.h; row++) {
            int bits = 0;
            for (int k = 0; k < 2; k++) {
                const int i = (g.w - 1 - col) * 2 + (1 - k);
                if (i >= n) continue;
                const int y0 = (lo[i] - bot) * (dots - 1) / (top - bot), y1 = (hi[i] - bot) * (dots - 1) / (top - bot);
                for (int d = 0; d < 4; d++) {
                    const int level = (g.h - 1 - row) * 4 + (3 - d);
                    if (level >= y0 && level <= y1) bits |= bit[k][d];
                }
            }
            if (bits) ls_braille_put(sf, a, g.x + col, g.y + row, (int16_t)(0x2800 | bits),
                                     BRIGHT(row < g.h / 3 ? TUI_YELLOW : row < 2 * g.h / 3 ? TUI_GREEN : TUI_CYAN));
        }
    }
}

/* A square face, watching: the strip, the set, and the link drawn live. */
static void draw_square(tui_surface *sf, tui_rect a, const view_t *st)
{
    draw_strip(sf, a, st);
    int ph = picture_rows(a.w - 2, st->width, st->height);
#ifdef TV_LAB_TEXT_COLS
    if (mode == M_TEXT && st->locked) ph = TV_LAB_TEXT_ROWS;
#endif
    if (ph > a.h - 4) ph = a.h - 4;
    const tui_rect bez = tui_rect_make(a.x, a.y + 2, a.w, ph + 2);
#ifdef TV_LAB_TEXT_COLS
    if (mode == M_TEXT && st->locked) {
        /* a page is as wide as the glass: rules above and below, no sides */
        for (int x = a.x; x < a.x + a.w; x++) {
            tui_put_char(sf, a, x, bez.y, '=', A(TUI_YELLOW));
            tui_put_char(sf, a, x, bez.y + bez.h - 1, '=', A(TUI_YELLOW));
        }
        draw_text_area(sf, a, tui_rect_make(a.x, bez.y + 1, a.w, ph), st);
    } else
#endif
    draw_set(sf, a, bez, st);
    const int edge = bez.y + bez.h - 1, gy = edge + 1, gh = a.y + a.h - gy;
    if (mode != M_TEXT && st->locked) set_hit = bez;
    draw_link(sf, a, bez.x + 1, edge, st);
    if (st->locked) draw_rate(sf, a, tui_rect_make(a.x, gy, a.w, gh), st);
    else if (st->running && gh >= 3) {
        draw_air(sf, a, tui_rect_make(a.x, gy, a.w, gh), st);
    } else if (!st->running && s_refused) { draw_known(sf, tui_rect_make(a.x + 1, gy + 1, a.w - 2, gh - 1)); return; }
    if (feedback[0] && now_ms() - feedback_ms < 4000) {
        char t[48];
        snprintf(t, sizeof(t), "  %.*s  ", a.w - 6 < 43 ? a.w - 6 : 43, feedback);
        put(sf, a, a.x + (a.w - (int)strlen(t)) / 2, gh >= 3 ? gy + gh / 2 : edge, t, BRIGHT(TUI_YELLOW));
    }
}

static int bar_keys(ls_btn_t *k, const view_t *st);
/* A square face has no rows for the box or the bar: their keys are on the
   bottom sheet, FULL with them, whether or not the set is showing. */
static void draw_sheet_keys(tui_surface *sf, tui_rect a, const view_t *st)
{
    ls_btn_t keys[6];
    const int nk = bar_keys(keys, st);
    const ls_btn_t k = { full ? "SHOW BAR" : "FULL SCREEN", NULL, 'z', full, false, false };
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 0), keys, nk, -1);
    ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y, a.w, 0), &k, 1, -1, LS_BTN_SLOT_WATERFALL);
}

#define FULL_SLOT LS_BTN_SLOT_WATERFALL

/* Measured levels as braille, newest at the right; gaps stay empty. */
static void draw_history(tui_surface *sf, tui_rect c, int x, int y, int w, int rows)
{
    const int dots = rows * 4;
    for (int col = 0; col < w; col++) {
        int h2[2];
        for (int k = 0; k < 2; k++) {
            const int i = (w - 1 - col) * 2 + (1 - k);
            const int v = i < hist_n ? hist[i] : INT16_MIN;
            h2[k] = v == INT16_MIN ? -1 : (v + 115) * dots / 85;
            if (h2[k] > dots) h2[k] = dots;
        }
        const int top = h2[0] > h2[1] ? h2[0] : h2[1];
        for (int r = 0; r < rows; r++) {
            int bits = 0;
            for (int k = 0; k < 2; k++)
                for (int d = 0; d < 4; d++) {
                    const int level = (rows - 1 - r) * 4 + (3 - d); /* 0 at the bottom */
                    if (h2[k] >= 0 && level < h2[k] && level >= h2[k] - 2) {
                        static const int bit[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };
                        bits |= bit[k][d];
                    }
                }
            if (bits) ls_braille_put(sf, c, x + col, y + r, (int16_t)(0x2800 | bits),
                                     BRIGHT(level_hue(top * 85 / dots - 115)));
            else if (r == rows - 1) tui_put_char(sf, c, x + col, y + r, h2[0] < 0 && h2[1] < 0 ? ' ' : '_', FAINT);
        }
    }
}

static void draw_signal(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    const bool known = st->running && st->locked && st->rssi_dbm != INT16_MIN;
    char chip[16];
    const int dbm = known ? st->rssi_dbm : st->air_dbm;
    if (dbm != INT16_MIN) snprintf(chip, sizeof(chip), "%d dBm", dbm);
    else snprintf(chip, sizeof(chip), "-- dBm");
    const tui_rect in = ls_plate(sf, a, r, TUI_GREEN, "SIGNAL", chip, known ? level_hue(st->rssi_dbm) : TUI_WHITE);
    if (in.w <= 0) return;
    if (st->running) hit(r, H_AIM, 0);
    const float f = dbm != INT16_MIN && dbm > -110 ? (float)(dbm + 110) / 70.0f : 0.0f;
    ls_plate_meter(sf, in, in.x, in.y, in.w, f, known ? level_hue(st->rssi_dbm) : TUI_BLUE);
    if (known) {
        putf(sf, in, in.x, in.y + 1, BRIGHT(level_hue(st->rssi_dbm)), "%s", level_word(st->rssi_dbm));
        right(sf, in, in.y + 1, "-110 ... -40", FAINT);
    } else put(sf, in, in.x, in.y + 1, !st->running ? "off" : st->weak ? "too weak" : dbm != INT16_MIN ? "no station" : "searching", DIM);
    const int hrows = in.h - 4 > 1 ? in.h - 4 : 1;
    draw_history(sf, in, in.x, in.y + 2, in.w, hrows);
    char t[40];
    if (st->locked) {
        const uint32_t s = (now_ms() - lock_ms) / 1000u;
        snprintf(t, sizeof(t), "locked %" PRIu32 ":%02" PRIu32, s / 60u, s % 60u);
    } else if (st->running && st->pkts && st->since_ms != UINT32_MAX) snprintf(t, sizeof(t), "lost %" PRIu32 " s ago", st->since_ms / 1000u);
    else snprintf(t, sizeof(t), "%s", st->running ? st->weak ? "no whole packet yet" : "no packets yet" : "");
    put(sf, in, in.x, in.y + in.h - 1, t, st->locked ? A(TUI_GREEN) : DIM);
    if (st->tune_ms) {
        snprintf(t, sizeof(t), "tune %" PRIu32 ".%" PRIu32 " s", st->tune_ms / 1000u, st->tune_ms / 100u % 10u);
        right(sf, in, in.y + in.h - 1, t, DIM);
    }
}

static void draw_picture(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    char chip[16];
    if (mode == M_TV) snprintf(chip, sizeof(chip), "%u.%u FPS", st->fps10 / 10u, st->fps10 % 10u);
    else snprintf(chip, sizeof(chip), "%s", st->locked ? "LIVE" : "--");
    const tui_rect in = ls_plate(sf, a, r, mode_hue(mode), mode == M_RADIO ? "SOUND" : mode == M_TEXT ? "PAGES" : "PICTURE", chip,
                                 st->locked && (mode != M_TV || st->fps10) ? mode_hue(mode) : TUI_WHITE);
    if (in.w <= 0) return;
    /* Short and wide (landscape): link numbers on the left, sound and frame
       counts on the right. Tall (portrait): one column, top to bottom. */
    const bool split = in.h < 8 && in.w >= 44;
    const int half = in.w / 2;
    const tui_rect L = split ? tui_rect_make(in.x, in.y, half - 2, in.h) : in;
    const tui_rect R = split ? tui_rect_make(in.x + half + 1, in.y, in.w - half - 1, in.h) : in;
    if (split) for (int yy = in.y; yy < in.y + in.h; yy++) tui_put_char(sf, in, in.x + half - 1, yy, ':', FAINT);
    char v[24];
    put(sf, L, L.x, L.y, "packets", TXT);
    snprintf(v, sizeof(v), "%" PRIu32 "/s", st->pkts_s);
    right(sf, L, L.y, v, BRIGHT(TUI_WHITE));
    put(sf, L, L.x, L.y + 1, "loss", TXT);
    snprintf(v, sizeof(v), "%u.%u %%", st->loss_pm / 10u, st->loss_pm % 10u);
    right(sf, L, L.y + 1, v, BRIGHT(loss_hue(st->loss_pm)));
    put(sf, L, L.x, L.y + 2, "rebuilt", TXT);
    snprintf(v, sizeof(v), "%" PRIu32, st->fec_fixed);
    right(sf, L, L.y + 2, v, o.parity ? BRIGHT(TUI_YELLOW) : DIM);
    const int sy = split ? R.y : R.y + 4;
    if ((split || in.h >= 8) && mode != M_TEXT) {
        put(sf, R, R.x, sy, "sound", TXT);
        const int mw = R.w - 10;
        if (st->sound_on && st->sound_live) ls_plate_meter(sf, R, R.x + 6, sy, mw, st->sound_level, TUI_MAGENTA);
        else put(sf, R, R.x + 6, sy, st->sound_on ? "no audio yet" : "", DIM);
        right(sf, R, sy, st->sound_on ? "ON" : "MUTE", st->sound_on ? BRIGHT(TUI_MAGENTA) : BRIGHT(TUI_GREEN));
    }
    if (!split && in.h < 7) return;
    if (split && in.h < 4) return;
    const int y = split ? R.y + 1 : in.y + in.h - 3;
#ifdef TV_LAB_TEXT_COLS
    if (mode == M_TEXT) {
        uint16_t heard[100];
        const int n = tv_lab_text_index(heard, 100);
        put(sf, R, R.x, y, "pages heard", TXT);
        snprintf(v, sizeof(v), "%d", n < 0 ? 0 : n);
        right(sf, R, y, v, BRIGHT(TUI_YELLOW));
        put(sf, R, R.x, y + 1, "showing", TXT);
        snprintf(v, sizeof(v), "P%u", (unsigned)text_page);
        right(sf, R, y + 1, v, BRIGHT(TUI_WHITE));
        return;
    }
#endif
    if (mode != M_TV) return;
    struct { char mark; uint8_t hue; const char *what; uint32_t n; } rows[3] = {
        { ':', TUI_GREEN, "whole", st->frames_full },
        { '+', TUI_YELLOW, "repaired", st->frames_fixed },
        { 'x', TUI_RED, "lost", st->frames_lost },
    };
    for (int k = 0; k < 3; k++) {
        tui_put_char(sf, R, R.x, y + k, rows[k].mark, BRIGHT(rows[k].hue));
        put(sf, R, R.x + 2, y + k, rows[k].what, TXT);
        snprintf(v, sizeof(v), "%" PRIu32, rows[k].n);
        right(sf, R, y + k, v, rows[k].n ? BRIGHT(rows[k].hue) : DIM);
    }
}

/* Each row one frame as it arrived, newest on top: every fragment in place. */
static void draw_quiet(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    int nf = 0;
#ifdef TV_LAB_MAX_CHANNELS
    nf = tv_lab_scan_found(s_found, 8);
    if (nf < 0) nf = 0;
#endif
    char chip[24] = "";
    if (nf) snprintf(chip, sizeof(chip), "%d FOUND BEFORE", nf);
    tui_rect in = ls_plate(sf, a, r, TUI_YELLOW, st->weak ? "TOO WEAK" : "NO STATION", chip, TUI_GREEN);
    if (in.w <= 0) return;
    int y = in.y;
#ifdef TV_LAB_MAX_CHANNELS
    /* what the last search heard, a tap tunes to it */
    if (nf) {
        ls_open_key(sf, &in, "TUNE", TUI_MAGENTA);
        const int fit = in.h / 2 < nf ? in.h / 2 : nf;
        int top = 0;
        if (row_sel < 0 || row_sel >= nf) row_sel = 0;
        if (fit) (void)ls_slide_view(&list_drag, tui_rect_make(in.x, y, in.w, fit * 2), 2, &top, fit, fit, &row_sel);
        open_kind = H_FOUND; open_arg = row_sel;
    }
    for (int k = 0; k < nf && y + 1 < in.y + in.h; k++, y += 2) {
        if (k == row_sel) tui_put_char(sf, in, in.x + in.w - 1, y, '<', BRIGHT(TUI_YELLOW));
        putf(sf, in, in.x, y, BRIGHT(TUI_MAGENTA), "%.12s", s_found[k].station);
        putf(sf, in, in.x + 13, y, BRIGHT(TUI_WHITE), "%7.1f MHz", s_found[k].freq_hz / 1e6);
        putf(sf, in, in.x + 26, y, BRIGHT(level_hue((int)s_found[k].rssi_dbm)), "%4d dBm", (int)s_found[k].rssi_dbm);
        hit(tui_rect_make(in.x, y, in.w, 2), H_FOUND, k);
    }
#endif
    const int left = in.y + in.h - y;
    if (st->air_dbm != INT16_MIN && left >= 4) draw_air(sf, a, tui_rect_make(in.x, y, in.w, left), st);
    else if (!nf) put(sf, in, in.x, y, "No packet from a station yet", DIM);
}

static void draw_tape(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    if (st->running && !st->locked) { draw_quiet(sf, a, r, st); return; }
    char chip[24];
    if (!st->running && s_refused) {
        const tui_rect in = ls_plate(sf, a, r, TUI_YELLOW, "SEEN BEFORE", "", TUI_YELLOW);
        if (in.w > 0) draw_known(sf, in);
        return;
    }
    snprintf(chip, sizeof(chip), "%" PRIu32 " FRAMES", st->frames_full + st->frames_fixed + st->frames_lost);
    const tui_rect in = ls_plate(sf, a, r, TUI_YELLOW, "STREAM", chip, TUI_YELLOW);
    if (in.w <= 0) return;
#if TV_LAB_UI_EXTRAS
    const tv_lab_tape_t *tp = &s_tape;
    const int rows = !st->running ? 0 : in.h < tp->rows ? in.h : tp->rows;
#else
    const int rows = 0;
#endif
    if (!rows) {
        put(sf, in, in.x, in.y, "Nothing received", DIM);
        return;
    }
#if TV_LAB_UI_EXTRAS
    for (int row = 0; row < rows; row++) {
        const int n = tp->frags[row];
        if (!n) continue;
        for (int c = 0; c < in.w; c++) {
            const int f = c * n / in.w;
            const uint8_t k = tp->mark[row][f < TV_LAB_TAPE_FRAGS ? f : TV_LAB_TAPE_FRAGS - 1];
            const char ch = k == TV_FRAG_GOT ? ':' : k == TV_FRAG_FIXED ? '+' : k == TV_FRAG_LOST ? 'x' : ' ';
            const uint8_t at = k == TV_FRAG_GOT ? (row ? A(TUI_GREEN) : BRIGHT(TUI_GREEN))
                             : k == TV_FRAG_FIXED ? BRIGHT(TUI_YELLOW) : BRIGHT(TUI_RED);
            tui_put_char(sf, in, in.x + c, in.y + row, ch, at);
        }
    }
#endif
}

/* ------------------------------------------------------------ guide */

static void clock_text(char *out, size_t n, int minute_of_day)
{
    const int m = ((minute_of_day % 1440) + 1440) % 1440;
    ls_tz_clock_text(out, n, m / 60, m % 60, ls_tz_24h());
}

/* The grid guide, as a 90s cable box drew it: an hour from the last half
   hour, one row per channel, a cell per programme with its title cut to fit.
   '<' marks a programme that began before the grid, '>' one that runs past
   it, and the yellow dotted line is now. The selected row's titles are given
   in full beside the picture above. */
static void draw_grid(tui_surface *sf, tui_rect c, int y, int h, const view_t *st)
{
#ifdef TV_LAB_MAX_CHANNELS
    int idx[MAX_CH];
    const int n = of_mode(st, mode, idx);
    struct tm lt;
    char abbr[12] = "";
    const bool clock = local_clock(st, &lt, abbr, sizeof(abbr));
    const int now_s = clock ? (lt.tm_hour * 60 + lt.tm_min) * 60 + lt.tm_sec : 0;
    const int nw = tv_ui_guide_name_w(c.w);                /* channel name width */
    const int gw = tv_ui_guide_grid_w(c.w), gx = c.x + (c.w - gw);
    /* An hour, as cable had it, unless the station's files are short. */
    const int span = tv_ui_guide_span(s_line, idx, n, gw);
    const int step = span / 2;
    const int t0 = clock ? now_s / step * step : 0;         /* second of day the grid starts */
    const int gend = gx + gw;
    const uint8_t hue = mode_hue(mode);
#define GX(s) (gx + (int)(((long)(s) - t0) * gw / span))
    put(sf, c, c.x + 1, y, clock ? abbr : "", DIM);
    for (int k = 0; k < 2; k++) {
        char t[12];
        if (clock) clock_text(t, sizeof(t), (t0 + step * k) / 60);
        else if (k) snprintf(t, sizeof(t), "+%d min", step / 60);
        else snprintf(t, sizeof(t), "now");
        tui_put_char(sf, c, gx + k * gw / 2, y, '|', A(TUI_CYAN));
        put(sf, c, gx + k * gw / 2 + 1, y, t, BRIGHT(TUI_CYAN));
    }
    const int nowx = clock ? GX(now_s) : gx;
    for (int x = c.x; x < c.x + c.w; x++)
        tui_put_char(sf, c, x, y + 1, x == nowx ? '+' : '=', x == nowx ? BRIGHT(TUI_YELLOW) : A(TUI_CYAN));
    const int fit = (h - 2) / 2;
    (void)ls_slide_view(&list_drag, tui_rect_make(c.x, y + 2, c.w, fit * 2), 2, &list_top, n, fit, &guide_sel);
    const int first = list_top;
    int row = y + 2;
    for (int k = first; k < n && row + 1 < y + h; k++, row += 2) {
        const tv_lab_channel_t *ch = &s_line[idx[k]];
        const bool sel = k == guide_sel, cur = idx[k] == st->cur;
        tui_put_char(sf, c, c.x, row, sel ? '>' : ' ', BRIGHT(TUI_YELLOW));
        putf(sf, c, c.x + 1, row, sel ? BRIGHT(hue) : A(hue), "%2d", shown_number(st, idx[k]));
        putf(sf, c, c.x + 4, row, cur ? BRIGHT(TUI_GREEN) : sel ? BRIGHT(TUI_WHITE) : TXT, "%.*s", nw, ch->name);
        tui_put_char(sf, c, gx - 1, row, '|', A(TUI_CYAN));
        /* this programme from its start, the next from its end */
        const int start = clock ? now_s - (int)ch->now_elapsed_s : -(int)ch->now_elapsed_s;
        const int end = start + (int)ch->now_length_s;
        /* a file with no length loops for good: it began before the grid */
        const int x1 = ch->now_length_s ? GX(start) : gx - 1, x2 = ch->now_length_s ? GX(end) : gend + 1;
        const int a1 = x1 < gx ? gx : x1, a2 = x2 > gend ? gend : x2;
        const uint8_t title = sel ? BRIGHT(TUI_WHITE) : TXT;
        if (ch->now_length_s && a2 - a1 < 7) {
            /* Files too short for a cell of their own (short clips on a
               loop): one cell from now on, this title then the next. */
            const int sx = clock && nowx > gx ? nowx : gx;
            for (int x = gx; x < sx; x++) tui_put_char(sf, c, x, row, '.', FAINT);
            tui_put_char(sf, c, sx, row, sx == gx ? '<' : '|', sx == gx ? A(hue) : A(TUI_CYAN));
            const int room = gend - 2 - sx;
            const int tl = (int)strlen(ch->now[0] ? ch->now : "-");
            putf(sf, c, sx + 1, row, title, "%.*s", room, ch->now[0] ? ch->now : "-");
            if (ch->next[0] && tl + 4 < room) {
                put(sf, c, sx + 2 + tl, row, ">", A(hue));
                putf(sf, c, sx + 4 + tl, row, DIM, "%.*s", room - tl - 3, ch->next);
            }
            tui_put_char(sf, c, gend - 1, row, '>', A(hue));
            for (int x = c.x; x < c.x + c.w; x++)
                tui_put_char(sf, c, x, row + 1, x == nowx && clock ? ':' : '.', x == nowx && clock ? BRIGHT(TUI_YELLOW) : FAINT);
            hit(tui_rect_make(c.x, row, c.w, 2), H_CHANNEL, idx[k]);
            continue;
        }
        int tx = a1;
        if (x1 < gx) { tui_put_char(sf, c, gx, row, '<', A(hue)); tx = gx + 1; }
        else if (x1 < gend) {
            /* what came before this programme is not sent: dots */
            for (int x = gx; x < x1; x++) tui_put_char(sf, c, x, row, '.', FAINT);
            if (x1 > gx) tui_put_char(sf, c, x1, row, '|', A(TUI_CYAN));
            tx = x1 + 1;
        }
        putf(sf, c, tx, row, title, "%.*s", a2 - tx - 1 > 0 ? a2 - tx - 1 : 0, ch->now[0] ? ch->now : "-");
        if (x2 <= gend) {
            tui_put_char(sf, c, x2 - (x2 == gend), row, '|', A(TUI_CYAN));
            if (x2 < gend - 2) putf(sf, c, x2 + 1, row, DIM, "%.*s", gend - x2 - 2, ch->next[0] ? ch->next : "...");
        }
        if (x2 > gend || (ch->now_length_s && x2 < gend - 2)) tui_put_char(sf, c, gend - 1, row, '>', A(hue));
        for (int x = c.x; x < c.x + c.w; x++)
            tui_put_char(sf, c, x, row + 1, x == nowx && clock ? ':' : '.', x == nowx && clock ? BRIGHT(TUI_YELLOW) : FAINT);
        hit(tui_rect_make(c.x, row, c.w, 2), H_CHANNEL, idx[k]);
    }
#undef GX
    if (!n) put(sf, c, c.x, y + 3, "Nothing in this mode from this station.", DIM);
#else
    (void)sf; (void)c; (void)y; (void)h; (void)st;
#endif
}

/* GUIDE: the live channel small at the top, as the cable guide had it, the
   selected programme in full beside it, and the grid below. */
static void draw_guide(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    char chip[24];
    int count = 0, sel = -1;
#ifdef TV_LAB_MAX_CHANNELS
    int idx[MAX_CH];
    count = of_mode(st, mode, idx);
    if (count) sel = idx[guide_sel < count ? guide_sel : 0];
#endif
    snprintf(chip, sizeof(chip), "%s  %d", MODE_NAME[mode], count);
    const tui_rect in = ls_plate(sf, a, r, mode_hue(mode), "GUIDE", chip, mode_hue(mode));
    if (in.w <= 0) return;
    /* the preview: the picture (TV) or the mode name on the raster */
    const int pw = 22, ph = picture_rows(pw, st->width, st->height);
    const tui_rect box = tui_rect_make(in.x, in.y, pw + 2, ph + 2);
    ls_rframe(sf, a, box, '=', A(mode_hue(mode)));
    const tui_rect pic = tui_rect_make(box.x + 1, box.y + 1, pw, ph);
    if (mode == M_TV && st->locked && s_frame.pixels) {
        for (int y = pic.y; y < pic.y + pic.h; y++)
            for (int x = pic.x; x < pic.x + pic.w; x++)
                tui_put_char(sf, a, x, y, LS_TUI_IMAGE_CELL, TUI_ATTR(TUI_BLACK, TUI_BLACK));
        ls_tui_image(pic, s_frame.pixels, s_frame.width, s_frame.height, s_frame.serial);
    } else {
        ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
        for (int y = pic.y; y < pic.y + pic.h; y += 2)
            for (int x = pic.x; x < pic.x + pic.w; x++) tui_put_char(sf, a, x, y, '-', A(TUI_BLUE));
        put(sf, a, pic.x + (pic.w - (int)strlen(MODE_NAME[mode])) / 2, pic.y + pic.h / 2, MODE_NAME[mode], OSD);
    }
    const int tx = box.x + box.w + 2;
    const tui_rect side = tui_rect_make(tx, in.y, in.x + in.w - tx, box.h);
#ifdef TV_LAB_MAX_CHANNELS
    if (sel >= 0) {
        const tv_lab_channel_t *ch = &s_line[sel];
        char t[40];
        snprintf(t, sizeof(t), "%d", shown_number(st, sel));
        segments(sf, side, tx, in.y, t, BRIGHT(mode_hue(mode)), false);
        putf(sf, side, tx + (int)strlen(t) * 4 + 1, in.y + 2, sel == st->cur ? BRIGHT(TUI_GREEN) : BRIGHT(TUI_WHITE), "%.12s", ch->name);
        putf(sf, side, tx, in.y + 3, BRIGHT(TUI_WHITE), "%.*s", side.w, ch->now[0] ? ch->now : "-");
        struct tm lt;
        char abbr[12] = "";
        if (ch->now_length_s) {
            const uint32_t left = ch->now_length_s > ch->now_elapsed_s ? ch->now_length_s - ch->now_elapsed_s : 0;
            if (local_clock(st, &lt, abbr, sizeof(abbr))) {
                const int now_m = lt.tm_hour * 60 + lt.tm_min;
                char a1[12], a2[12];
                clock_text(a1, sizeof(a1), now_m - (int)(ch->now_elapsed_s / 60u));
                clock_text(a2, sizeof(a2), now_m + (int)((left + 59) / 60u));
                snprintf(t, sizeof(t), "%s - %s", a1, a2);
                put(sf, side, tx, in.y + 4, t, A(TUI_CYAN));
            }
            if (left < 60) snprintf(t, sizeof(t), "%" PRIu32 " s left", left);
            else snprintf(t, sizeof(t), "%" PRIu32 " min left", (left + 59) / 60u);
            put(sf, side, tx, in.y + 5, t, DIM);
            if (ch->next[0]) putf(sf, side, tx, in.y + 6, DIM, "then %.*s", side.w - 5, ch->next);
        } else put(sf, side, tx, in.y + 4, ch->kind == TV_KIND_TEXT ? "pages all the time" : "on all the time", DIM);
        if (sel == st->cur) put(sf, side, tx, in.y + box.h - 1, "watching now", A(TUI_GREEN));
    }
#else
    (void)side;
#endif
    draw_grid(sf, in, in.y + box.h + 1, in.h - box.h - 1, st);
}

/* Station scan: both bands as rulers, one mark per step heard. */
#ifdef TV_LAB_MAX_CHANNELS
#endif
static void draw_scan(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    (void)st;
#ifdef TV_LAB_MAX_CHANNELS
    uint32_t f = 0;
    int done = 0, total = 0;
    const bool busy = tv_lab_scan_busy(&f, &done, &total);
    int nf = tv_lab_scan_found(s_found, 8);
    if (nf < 0) nf = 0;
    char chip[24];
    if (busy) snprintf(chip, sizeof(chip), "STEP %d / %d", done, total);
    else snprintf(chip, sizeof(chip), "%d FOUND", nf);
    const tui_rect in = ls_plate(sf, a, r, TUI_GREEN, "SCAN", chip, busy ? TUI_YELLOW : TUI_GREEN);
    if (in.w <= 0) return;
    /* 904..926 MHz one mark per MHz; 2402..2482 one per 2 MHz. The 915
       band is scanned first. */
    struct { const char *name; uint32_t lo, hi, step; } bands[2] = {
        { "915", 904000000u, 926000000u, 1000000u }, { "2.4G", 2402000000u, 2482000000u, 2000000u },
    };
    int y = in.y + 1;
    for (int b = 0; b < 2; b++, y += 3) {
        const int n = (int)((bands[b].hi - bands[b].lo) / bands[b].step) + 1;
        put(sf, in, in.x, y, bands[b].name, BRIGHT(TUI_WHITE));
        const int x0 = in.x + 6;
        for (int i = 0; i < n && x0 + i < in.x + in.w; i++) {
            const uint32_t fq = bands[b].lo + (uint32_t)i * bands[b].step;
            bool here = false;
            for (int k = 0; k < nf; k++)
                if (s_found[k].freq_hz >= fq && s_found[k].freq_hz < fq + bands[b].step) here = true;
            const bool now = busy && f >= fq && f < fq + bands[b].step;
            const bool past = busy ? (b == 0 ? (f > 1000000000u || f > fq) : (f > 1000000000u && f > fq)) : done > 0;
            tui_put_char(sf, in, x0 + i, y, now ? '|' : here ? '*' : past ? ':' : '.',
                         now ? BRIGHT(TUI_YELLOW) : here ? BRIGHT(TUI_GREEN) : past ? A(TUI_GREEN) : FAINT);
        }
        putf(sf, in, x0, y + 1, FAINT, "%" PRIu32, bands[b].lo / 1000000u);
        char hi[12];
        snprintf(hi, sizeof(hi), "%" PRIu32, bands[b].hi / 1000000u);
        const int end = x0 + (n < in.x + in.w - x0 ? n : in.x + in.w - x0);
        put(sf, in, end - (int)strlen(hi), y + 1, hi, FAINT);
    }
    if (busy) putf(sf, in, in.x, y, A(TUI_YELLOW), "listening on %.1f MHz", f / 1e6);
    else put(sf, in, in.x, y, done ? "Both bands searched" : "Not searched yet", DIM);
    y += 2;
    if (nf) { put(sf, in, in.x, y, "STATION        MHz      SIGNAL   CHANNELS", FAINT); y++; }
    {
        const int fit = in.y + in.h - y < nf ? in.y + in.h - y : nf;
        int top = 0;
        if (fit > 0) (void)ls_slide_view(&list_drag, tui_rect_make(in.x, y, in.w, fit), 1, &top, fit, fit, &row_sel);
    }
    for (int k = 0; k < nf && y < in.y + in.h; k++, y++) {
        if (k == row_sel) tui_put_char(sf, in, in.x + in.w - 1, y, '<', BRIGHT(TUI_YELLOW));
        putf(sf, in, in.x, y, BRIGHT(TUI_MAGENTA), "%.12s", s_found[k].station);
        putf(sf, in, in.x + 13, y, BRIGHT(TUI_WHITE), "%7.1f", s_found[k].freq_hz / 1e6);
        putf(sf, in, in.x + 24, y, BRIGHT(level_hue((int)s_found[k].rssi_dbm)), "%4d dBm", (int)s_found[k].rssi_dbm);
        char t[12];
        snprintf(t, sizeof(t), "%u", s_found[k].channels);
        put(sf, in, in.x + 35, y, t, TXT);
        hit(tui_rect_make(in.x, y, in.w, 1), H_FOUND, k);
    }
#else
    const tui_rect in = ls_plate(sf, a, r, TUI_GREEN, "SCAN", "NOT YET", TUI_WHITE);
    if (in.w > 0) put(sf, in, in.x, in.y, "This receiver build cannot scan yet.", DIM);
#endif
}

/* AIM (ls_aim.h): the levels this receiver measures while the board is
   turned: a packet's with a station on the air, the channel's own without. */
static void draw_aim(tui_surface *sf, tui_rect r, const view_t *st)
{
    tv_lab_stats_t s = { 0 };
    tv_lab_stats(&s);
    const int64_t t = esp_timer_get_time();
    char q[48];
    if (st->locked && st->since_ms < 1500 && s.rssi_dbm > -190.0f) {
        /* ten a second are enough for a turn, however many packets came */
        ls_aim_level(s.rssi_dbm, t - (int64_t)st->since_ms * 1000, 0x40000000u | (uint32_t)(t / 100000));
        snprintf(q, sizeof(q), "Station heard, %u.%u %% of its packets lost", st->loss_pm / 10u, st->loss_pm % 10u);
    } else {
#if TV_LAB_HAS_AIR
        tv_lab_air_t air;
        if (st->running && tv_lab_air(&air)) ls_aim_level(air.mean_dbm, t, air.serial);
#endif
        snprintf(q, sizeof(q), st->running ? "%u MHz, no station heard" : "%u MHz", (unsigned)(st->freq_hz / 1000000u));
    }
    ls_aim_draw(sf, r, q, st->running ? "No level yet: nothing came in on this channel" : s_refused ? why_off() : "The receiver is off");
}
static void aim(void)
{
    if (!ls_tv_running()) start();
    ls_aim_clear();
    view = V_AIM;
    focus = -1;
}

/* The lineup of this mode in one row each, for the space below the set. */
static void draw_list(tui_surface *sf, tui_rect a, tui_rect r, const view_t *st)
{
    int n = 0;
#ifdef TV_LAB_MAX_CHANNELS
    int idx[MAX_CH];
    n = of_mode(st, mode, idx);
#endif
    char chip[24];
    snprintf(chip, sizeof(chip), "%s  %d", MODE_NAME[mode], n);
    tui_rect in = ls_plate(sf, a, r, mode_hue(mode), "ON NOW", chip, mode_hue(mode));
    if (in.w <= 0) return;
#ifdef TV_LAB_MAX_CHANNELS
    if (n) ls_open_key(sf, &in, "WATCH", mode_hue(mode));
    int on = 0;
    for (int k = 0; k < n; k++) if (idx[k] == st->cur) on = k;
    int at = row_sel >= 0 && row_sel < n ? row_sel : on;
    if (ls_slide_view(&list_drag, in, 1, &list_top, n, in.h, &at)) row_sel = at;
    if (n) { open_kind = H_CHANNEL; open_arg = idx[at]; }
    const int fit = in.h;
    in.y -= list_top; in.h += list_top;     /* row k of them all is at in.y + k */
    for (int k = list_top; k < n && k < list_top + fit; k++) {
        const tv_lab_channel_t *ch = &s_line[idx[k]];
        const bool cur = idx[k] == st->cur;
        if (k == at && at != on) tui_put_char(sf, in, in.x + 2, in.y + k, '>', BRIGHT(TUI_YELLOW));
        putf(sf, in, in.x, in.y + k, cur ? BRIGHT(mode_hue(mode)) : A(mode_hue(mode)), "%2d", shown_number(st, idx[k]));
        putf(sf, in, in.x + 3, in.y + k, cur ? BRIGHT(TUI_GREEN) : TXT, "%-10.10s", ch->name);
        putf(sf, in, in.x + 14, in.y + k, cur ? TXT : DIM, "%.*s", in.w - 23, ch->now);
        if (ch->now_length_s) {
            const int w = 8, at = (int)((uint64_t)ch->now_elapsed_s * (w - 1) / ch->now_length_s);
            for (int i = 0; i < w; i++)
                tui_put_char(sf, in, in.x + in.w - w + i, in.y + k, i < at ? '=' : i == at ? '|' : '.',
                             i < at ? A(mode_hue(mode)) : i == at ? BRIGHT(mode_hue(mode)) : FAINT);
        }
        hit(tui_rect_make(in.x, in.y + k, in.w, 1), H_CHANNEL, idx[k]);
    }
#endif
    if (!n) put(sf, in, in.x, in.y, st->running ? "Waiting for the station's channel list" : "Off", DIM);
}

/* ------------------------------------------------------------ actions */

static tv_lab_band_t band_of(int i) { return i ? TV_LAB_2445 : TV_LAB_915; }

static void start(void)
{
    s_refused = tv_lab_start(band_of(band), o.freq);
    s_try_ms = now_ms();
}

static void retune(void)
{
    hist_n = 0;
    tv_lab_stats_t s = { 0 };
    tv_lab_stats(&s);
    if (s.running) say_err("Could not retune", tv_lab_retune(band_of(band), o.freq));
}

/* Tune lineup entry i: the cable box's channel change. */
static void pick(int i)
{
#ifdef TV_LAB_MAX_CHANNELS
    if (i < 0 || i >= MAX_CH) return;
    if (!ls_tv_running()) start();
    const esp_err_t e = tv_lab_channel(s_line[i].number);
    say_err("Could not change channel", e);
    if (e == ESP_OK) {
        mode = kind_at(i);
        o.mode = (uint8_t)mode;
        if (mode == M_TV) o.last_ch = s_line[i].number & 127;
        save();
        static const uint32_t ms[4] = { 0, 3000, 6000, 0 };
        osd_until = now_ms() + ms[o.osd & 3];
        if (mode == M_TEXT) { text_page = o.start_page; page_ms = now_ms(); }
        page_entry[0] = 0;
    }
#else
    (void)i;
    say("One channel only on this receiver");
#endif
}

static bool skipped(int i)
{
#ifdef TV_LAB_MAX_CHANNELS
    const int n = s_line[i].number;
    return kind_at(i) == M_TV && n >= 2 && n <= 9 && (o.hidden >> (n - 2) & 1);
#else
    (void)i;
    return false;
#endif
}

/* CH - and CH +: the next channel of this mode, skipping hidden ones. */
static void step_channel(int dir)
{
    view_t st;
    read_view(&st);
    int idx[MAX_CH];
    const int n = of_mode(&st, mode, idx);
    if (n <= 1) { say(n ? "Only one channel in this mode" : "No channel list yet"); return; }
    int k = 0;
    for (int j = 0; j < n; j++) if (idx[j] == st.cur) k = j;
    for (int tries = 0; tries < n; tries++) {
        k = (k + dir + n) % n;
        if (!skipped(idx[k])) { pick(idx[k]); return; }
    }
    say("Every other channel is skipped (OPTIONS > CHANNELS)");
}

/* MODE: TV, RADIO, TEXT in turn, skipping a mode the station has nothing in;
   it comes back to the channel last watched in that mode. */
static void next_mode(void)
{
    view_t st;
    read_view(&st);
    if (!st.nline) { mode = (mode + 1) % M_COUNT; o.mode = (uint8_t)mode; save(); return; }
    for (int step = 1; step <= M_COUNT; step++) {
        const int m = (mode + step) % M_COUNT;
        int idx[MAX_CH];
        const int n = of_mode(&st, m, idx);
        if (!n) continue;
        int want = idx[0];
#ifdef TV_LAB_MAX_CHANNELS
        if (m == M_TV) for (int k = 0; k < n; k++) if (s_line[idx[k]].number == o.last_ch) want = idx[k];
#endif
        pick(want);
        return;
    }
}

/* Two digits make a channel, as on a cable remote; one digit is taken after
   a moment. */
static void dial_commit(void)
{
    if (!dial[0]) return;
    const int want = atoi(dial);
    dial[0] = 0;
    view_t st;
    read_view(&st);
    int idx[MAX_CH];
    const int n = of_mode(&st, mode, idx);
    for (int k = 0; k < n; k++)
        if (shown_number(&st, idx[k]) == want) { pick(idx[k]); return; }
    char t[48];
    snprintf(t, sizeof(t), "No %s %d on this station", mode == M_RADIO ? "radio" : "channel", want);
    say(t);
}

static void turn_page(int dir)
{
#ifdef TV_LAB_TEXT_COLS
    uint16_t heard[100];
    const int n = tv_lab_text_index(heard, 100);
    page_entry[0] = 0;
    page_ms = now_ms();
    if (n <= 0) { text_page = (uint16_t)(text_page + dir < 100 ? 199 : text_page + dir > 199 ? 100 : text_page + dir); return; }
    int i = 0;
    while (i < n && heard[i] < text_page) i++;
    if (dir > 0) i = i < n && heard[i] == text_page ? i + 1 : i;
    else i = i - 1;
    text_page = heard[(i % n + n) % n];
#else
    (void)dir;
#endif
}

static void snap(void)
{
#if TV_LAB_HAS_SNAP
    char path[96] = "";
    const esp_err_t e = tv_lab_snap(path, sizeof(path));
    if (e == ESP_OK) { char t[64]; snprintf(t, sizeof(t), "Saved %.50s", path); say(t); }
    else say_err("Could not save the picture", e);
#else
    say("SNAP needs a newer receiver");
#endif
}

static void record(void)
{
#if TV_LAB_HAS_RECORD
    const bool on = !tv_lab_recording();
    const esp_err_t e = tv_lab_record(on);
    if (e == ESP_OK) say(on ? "Recording this channel to the SD card" : "Recording stopped and saved");
    else say_err(on ? "Could not record" : "Could not stop", e);
#else
    say("RECORD needs a newer receiver");
#endif
}

static void scan(void)
{
#ifdef TV_LAB_MAX_CHANNELS
    if (!ls_tv_running()) start();
    say_err("Could not scan", tv_lab_scan_start());
#endif
    view = V_SCAN;
    focus = -1;
}

static void toggle_surf(void)
{
    surfing = !surfing;
    surf_ms = now_ms();
    say(surfing ? "SURF: flipping through the channels. Any key stops." : "SURF stopped");
}

/* ------------------------------------------------------------ OPTIONS */

static const char *const N_LOWER[] = { "STREAM TAPE", "CHANNEL LIST", "BOTH" };
static const char *const N_OSD[] = { "OFF", "3 s", "6 s", "ALWAYS" };
static const char *const N_SPAN[] = { "1 MIN", "2 MIN", "5 MIN" };
static const char *const N_START[] = { "LAST CH", "LOWEST CH", "THE GUIDE" };
static const char *const N_CONCEAL[] = { "HOLD FRAME", "HOLD TILES", "SHOW LOSS" };
static const char *const N_TIMER[] = { "OFF", "10 S", "20 S", "30 S" };
static const char *const N_SURF[] = { "5 S", "10 S", "30 S" };
static const char *const N_BAND[] = { "915 MHz", "2445 MHz" };
static const char *const N_DECODE[] = { "576x320", "HALF" };
static const char *const N_LOSS[] = { "SILENCE", "KEEP LAST" };

enum { K_LOWER, K_OSD, K_SPAN, K_START, K_CONCEAL, K_TIMER, K_SURF, K_BAND, K_DECODE, K_LOSS,
       K_OTHER, K_PARITY, K_MUTE, K_MODE };

static uint8_t *cyc(int arg)
{
    switch (arg) {
    case K_LOWER: return &o.lower;
    case K_OSD: return &o.osd;
    case K_SPAN: return &o.span;
    case K_START: return &o.start_on;
    case K_CONCEAL: return &o.conceal;
    case K_TIMER: return &o.page_timer;
    case K_SURF: return &o.surf;
    default: return NULL;
    }
}
static int o_get(const ls_opt_t *op)
{
    const uint8_t *p = cyc(op->arg);
    if (p) return *p;
    switch (op->arg) {
    case K_BAND: return band;
    case K_DECODE: return o.half;
    case K_LOSS: return o.keep_sound;
    case K_OTHER: return o.other_band;
    case K_PARITY: return o.parity;
    case K_MUTE: return o.mute;
    case K_MODE: return mode;
    default: return 0;
    }
}
static void o_set(const ls_opt_t *op, int v)
{
    uint8_t *p = cyc(op->arg);
    if (p) *p = (uint8_t)v;
    switch (op->arg) {
    case K_BAND: band = v & 1; o.freq = 0; retune(); break;
    case K_DECODE: o.half = v; break;
    case K_LOSS: o.keep_sound = v; break;
    case K_OTHER: o.other_band = v; break;
    case K_PARITY: o.parity = v; break;
    case K_MUTE: o.mute = v; break;
    case K_MODE: next_mode(); break;
    default: break;
    }
    if (op->arg == K_SPAN) hist_n = 0;
    changed();
}

enum { L_VOLUME, L_JITTER, L_LOCK, N_PAGE, N_FREQ };
static double o_num(const ls_opt_t *op)
{
    switch (op->arg) {
    case L_VOLUME: return o.volume;
    case L_JITTER: return 50.0 * o.jitter;
    case L_LOCK: return 400.0 + 200.0 * o.lockx;
    case N_PAGE: return o.start_page;
    case N_FREQ: return o.freq / 1e6;
    default: return 0;
    }
}
static void o_set_num(const ls_opt_t *op, double v)
{
    switch (op->arg) {
    case L_VOLUME: o.volume = (uint8_t)(v < 0 ? 0 : v > 100 ? 100 : v + 0.5); break;
    case L_JITTER: o.jitter = (uint8_t)((v < 0 ? 0 : v > 500 ? 500 : v) / 50.0 + 0.5); break;
    case L_LOCK: o.lockx = (uint8_t)(((v < 400 ? 400 : v > 5000 ? 5000 : v) - 400) / 200.0 + 0.5); break;
    case N_PAGE: o.start_page = (uint16_t)(v < 100 ? 100 : v > 199 ? 199 : v); break;
    case N_FREQ: {
        if (v == 0) { o.freq = 0; retune(); break; }
        const bool lo = v >= 904 && v <= 926, hi = v >= 2402 && v <= 2481.5;
        if (!lo && !hi) { say("Use 904..926 or 2402..2481.5 MHz, or 0 for the band centre"); return; }
        o.freq = (uint32_t)(v * 1e6 + 0.5);
        band = hi;
        retune();
        break;
    }
    default: break;
    }
    changed();
}
static void o_freq_show(const ls_opt_t *op, char *out, size_t n)
{
    (void)op;
    if (o.freq) snprintf(out, n, "%.3f MHz", o.freq / 1e6);
    else snprintf(out, n, "CENTRE");
}

/* Channels 2..9 in or out of CH -/+. */
static int o_hidden_get(const ls_opt_t *op) { return !(o.hidden >> op->arg & 1); }
static void o_hidden_set(const ls_opt_t *op, int v)
{
    if (v) o.hidden &= (uint8_t)~(1u << op->arg);
    else o.hidden |= (uint8_t)(1u << op->arg);
    save();
}
static const char *o_hidden_why(const ls_opt_t *op)
{
#ifdef TV_LAB_MAX_CHANNELS
    view_t st;
    read_view(&st);
    for (int i = 0; i < st.nline; i++) if (kind_at(i) == M_TV && s_line[i].number == op->arg + 2) return NULL;
    return st.nline ? "Not on this station's SD card" : "No channel list yet";
#else
    (void)op;
    return "One channel only on this receiver";
#endif
}
static void o_hidden_show(const ls_opt_t *op, char *out, size_t n)
{
    snprintf(out, n, "%s", o.hidden >> op->arg & 1 ? "SKIPPED" : "IN CH -/+");
}
static const char *const N_SHOWN[] = { "SKIPPED", "IN CH -/+" };

static void o_act(const ls_opt_t *op)
{
    switch (op->arg) {
    case 0: scan(); break;
    case 1: snap(); break;
    case 2: record(); break;
    case 3: defaults(); band = 0; hist_n = 0; changed(); retune(); say("LAKE TV settings back to how they came"); break;
    case 4: open_guide(); break;
    case 5: view = V_WATCH; toggle_surf(); break;
    case 6: aim(); break;
    default: break;
    }
}
static void o_act_show(const ls_opt_t *op, char *out, size_t n)
{
    switch (op->arg) {
#if TV_LAB_HAS_RECORD
    case 2: snprintf(out, n, "%s", tv_lab_recording() ? "RECORDING" : "OFF"); break;
#endif
    case 5: snprintf(out, n, "%s", surfing ? "ON" : "OFF"); break;
    default: out[0] = 0; break;
    }
}
static int o_on(const ls_opt_t *op)
{
#if TV_LAB_HAS_RECORD
    if (op->arg == 2) return tv_lab_recording();
#endif
    return op->arg == 5 && surfing;
}
static const char *o_snap_why(const ls_opt_t *op)
{
    (void)op;
#if TV_LAB_HAS_SNAP
    return s_frame.pixels ? NULL : "No picture to save";
#else
    return "Needs a newer receiver";
#endif
}

#define CYC(lbl, k, words) { .label = lbl, .kind = LS_OPT_CYCLE, .arg = k, .names = words, \
    .n = (int)(sizeof(words) / sizeof(words[0])), .get = o_get, .set = o_set, .step = 1 }
#define TOG(lbl, k) { .label = lbl, .kind = LS_OPT_TOGGLE, .arg = k, .get = o_get, .set = o_set }
#define LVL(lbl, k, l, h, s, u) { .label = lbl, .kind = LS_OPT_LEVEL, .arg = k, .num = o_num, .set_num = o_set_num, \
    .lo = l, .hi = h, .step = s, .unit = u }
#define SHOWN(num) { .label = "Channel " #num, .kind = LS_OPT_CYCLE, .arg = (num) - 2, .names = N_SHOWN, .n = 2, \
    .get = o_hidden_get, .set = o_hidden_set, .why_not = o_hidden_why, .show = o_hidden_show }

static const ls_opt_t OPT_SHOWN[] = { SHOWN(2), SHOWN(3), SHOWN(4), SHOWN(5), SHOWN(6), SHOWN(7), SHOWN(8), SHOWN(9) };
static const ls_opt_ctx_t CTX_SHOWN = { .name = "CH -/+", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_SHOWN) };

static const ls_opt_t OPT_CHANNELS[] = {
    { .label = "Guide", .kind = LS_OPT_ACTION, .page_key = 'g', .arg = 4, .act = o_act, .show = o_act_show, .leaves = true },
    { .label = "Mode", .kind = LS_OPT_CYCLE, .page_key = 'm', .arg = K_MODE, .names = MODE_NAME,
      .n = (int)(sizeof(MODE_NAME) / sizeof(MODE_NAME[0])), .get = o_get, .set = o_set },
    { .label = "Surf", .kind = LS_OPT_ACTION, .mark = LS_OPT_SWITCHES, .get = o_on, .arg = 5, .act = o_act, .show = o_act_show, .leaves = true },
    CYC("Surf every", K_SURF, N_SURF),
    CYC("Start on", K_START, N_START),
    { .label = "Channels in CH -/+", .kind = LS_OPT_MENU, .sub = &CTX_SHOWN },
};
static const ls_opt_ctx_t CTX_CHANNELS = { .name = "CHANNELS", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_CHANNELS) };

static const ls_opt_t OPT_TUNING[] = {
    { .label = "Scan for stations", .kind = LS_OPT_ACTION, .arg = 0, .act = o_act, .show = o_act_show, .leaves = true },
    { .label = "Aim the antenna", .kind = LS_OPT_ACTION, .arg = 6, .act = o_act, .show = o_act_show, .leaves = true },
    CYC("Band", K_BAND, N_BAND),
    { .label = "Frequency", .kind = LS_OPT_NUMBER, .arg = N_FREQ, .num = o_num, .set_num = o_set_num,
      .lo = 0, .hi = 0, .unit = "MHz: 904..926 or 2402..2481.5", .show = o_freq_show },
    TOG("Other band", K_OTHER),
    LVL("Lost after", L_LOCK, 400, 5000, 200, "ms"),
};
static const ls_opt_ctx_t CTX_TUNING = { .name = "TUNING", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TUNING) };

static const ls_opt_t OPT_PICTURE[] = {
    CYC("CH number", K_OSD, N_OSD),
    CYC("Lower half", K_LOWER, N_LOWER),
    CYC("History", K_SPAN, N_SPAN),
    TOG("Repair", K_PARITY),
    CYC("Lost parts", K_CONCEAL, N_CONCEAL),
    LVL("Buffer", L_JITTER, 0, 500, 50, "ms"),
    CYC("Decode", K_DECODE, N_DECODE),
};
static const ls_opt_ctx_t CTX_PICTURE = { .name = "PICTURE", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_PICTURE) };

static const ls_opt_t OPT_SOUND[] = {
    TOG("Mute", K_MUTE),
    LVL("Volume", L_VOLUME, 0, 100, 5, "%"),
    CYC("On loss", K_LOSS, N_LOSS),
};
static const ls_opt_ctx_t CTX_SOUND = { .name = "SOUND", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_SOUND) };

static const ls_opt_t OPT_TEXT[] = {
    { .label = "Text page", .kind = LS_OPT_NUMBER, .arg = N_PAGE, .num = o_num, .set_num = o_set_num,
      .lo = 100, .hi = 199, .unit = "page 100..199" },
    CYC("Turn page", K_TIMER, N_TIMER),
};
static const ls_opt_ctx_t CTX_TEXT = { .name = "TEXT", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TEXT) };

static const ls_opt_t OPT_SAVE[] = {
    { .label = "Snapshot", .kind = LS_OPT_ACTION, .arg = 1, .act = o_act, .show = o_act_show, .why_not = o_snap_why },
    { .label = "Record", .kind = LS_OPT_ACTION, .mark = LS_OPT_SWITCHES, .get = o_on, .arg = 2, .act = o_act, .show = o_act_show },
};
static const ls_opt_ctx_t CTX_SAVE = { .name = "SAVE", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_SAVE) };

static const ls_opt_t OPT_TV[] = {
    { .label = "Channels", .kind = LS_OPT_MENU, .sub = &CTX_CHANNELS },
    { .label = "Tuning", .kind = LS_OPT_MENU, .sub = &CTX_TUNING },
    { .label = "Picture", .kind = LS_OPT_MENU, .sub = &CTX_PICTURE },
    { .label = "Sound", .kind = LS_OPT_MENU, .sub = &CTX_SOUND },
    { .label = "Text pages", .kind = LS_OPT_MENU, .sub = &CTX_TEXT },
    { .label = "Snap and record", .kind = LS_OPT_MENU, .sub = &CTX_SAVE },
    { .label = "Reset LAKE TV settings", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .arg = 3, .act = o_act, .show = o_act_show },
};
static const ls_opt_ctx_t CTX_TV = { .name = "LAKE TV", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT_TV),
                                     .refresh_ms = 500 };

/* ------------------------------------------------------------ screen */

static atomic_bool closing;
static bool reopen;

static void enter(void)
{
    reopen = atomic_load(&closing);
    if (reopen) return;
    focus = -1;
    slot = 0;
    feedback[0] = 0;
    hist_n = 0;
    memset(&rate, 0, sizeof(rate));
    was_locked = false;
    surfing = false;
    full = full_mine = false;           /* the router clears its side on a screen switch */
    page_entry[0] = dial[0] = 0;
    load();
    mode = o.mode;
    text_page = o.start_page;
    view = o.start_on == 2 ? V_GUIDE : V_WATCH;
    apply();
    s_tries = 0;
    s_refused = ESP_OK;
    if (!ls_tv_running()) start();
    ls_aim_open();
#ifdef TV_LAB_MAX_CHANNELS
    if (o.start_on == 0 && o.last_ch && mode == M_TV) (void)tv_lab_channel(o.last_ch);
    else if (o.start_on == 1) (void)tv_lab_channel(0);
#endif
}

static void close_receiver(void)
{
    known_keep();
    known.read = false;
    if (tv_lab_stop() == ESP_OK) (void)tv_lab_release();
    atomic_store(&closing,false);
}

#ifdef ESP_PLATFORM
static void close_task(void *unused)
{
    (void)unused;
    close_receiver();
#if LS_MODULE_BUILD
    ls_mod_task_exit("tv",false);
#else
    vTaskDelete(NULL);
#endif
}
#endif

static void leave(void)
{
    if (reopen) { reopen = false; return; }
    full_apply(false);
    ls_aim_close();
    ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    drop_frame();
    atomic_store(&closing,true);
#ifdef ESP_PLATFORM
#if LS_MODULE_BUILD
    if (!ls_mod_hold("tv")) { close_receiver(); return; }
#endif
    if (xTaskCreate(close_task,"tv_close",4096,NULL,2,NULL) != pdPASS) {
        close_receiver();
#if LS_MODULE_BUILD
        ls_mod_drop("tv");
#endif
    }
#else
    close_receiver();
#endif
}

static int bar_keys(ls_btn_t *k, const view_t *st)
{
    if (view == V_WATCH && st->running && !st->locked) {      /* no channels to step through: what gets one */
        k[0] = (ls_btn_t){ "SCAN", "STATIONS", 'n', true, false, false };
        k[1] = (ls_btn_t){ "AIM", "WHICH WAY", 'a', false, false, false };
        k[2] = (ls_btn_t){ "MODE", MODE_NAME[mode], 'm', false, false, false };
        k[3] = ls_opt_button(&CTX_TV);
        if (ls_tui_is_square()) return 4;
        k[4] = (ls_btn_t){ "FULL", "SCREEN", 'z', false, false, false };
        return 5;
    }
    if (view == V_AIM) {
        k[0] = (ls_btn_t){ "WATCH", NULL, 'w', false, false, false };
        k[1] = (ls_btn_t){ "START OVER", NULL, 'c', false, false, false };
        k[2] = (ls_btn_t){ "SCAN", "STATIONS", 'n', false, false, false };
        k[3] = ls_opt_button(&CTX_TV);
        return 4;
    }
    if (view == V_WATCH) {
        const bool text = mode == M_TEXT;
        k[0] = (ls_btn_t){ text ? "PAGE -" : "CH -", NULL, '-', false, false, false };
        k[1] = (ls_btn_t){ text ? "PAGE +" : "CH +", NULL, '+', false, false, false };
        k[2] = (ls_btn_t){ "MODE", MODE_NAME[mode], 'm', false, false, false };
        k[3] = (ls_btn_t){ "GUIDE", NULL, 'g', false, false, false };
        k[4] = ls_opt_button(&CTX_TV);
        if (ls_tui_is_square()) return 5;
        k[5] = (ls_btn_t){ "FULL", "SCREEN", 'z', false, false, false };
        return 6;
    }
#ifdef TV_LAB_MAX_CHANNELS
    const bool busy = view == V_SCAN && tv_lab_scan_busy(NULL, NULL, NULL);
#else
    const bool busy = true;
#endif
    k[0] = (ls_btn_t){ "WATCH", NULL, 'w', false, false, false };
    k[1] = (ls_btn_t){ "MODE", MODE_NAME[mode], 'm', false, view == V_SCAN, false };
    k[2] = (ls_btn_t){ view == V_SCAN ? "SCAN AGAIN" : "SCAN", NULL, 'n', false, busy, false };
    k[3] = ls_opt_button(&CTX_TV);
    return 4;
}

static void draw(tui_surface *sf, tui_rect a)
{
    if (reopen) {
        if (atomic_load(&closing)) {
            ls_panel_box(sf,a,"LAKE TV",TUI_CYAN);
            ls_safe_line(sf,a,a.y+2,"Receiver closing",LS_ATTR_DIM);
            return;
        }
        enter();
    }
    view_t st;
    if (radio_came()) start();          /* plugged in while the page said it is missing */
    read_view(&st);
    /* No room when it opened: other apps may have closed since. A try takes a second or two of this task, so a few, far apart. */
    if (!st.running && s_refused == ESP_ERR_NO_MEM && s_tries < 5 && now_ms() - s_try_ms > 10000) { s_tries++; start(); }
    known_note(&st);
    sample(&st);
    nhits = 0;
    open_kind = -1;
    static int was_view = -1, was_cur = -1;
    if (was_view != view || was_cur != st.cur) { was_view = view; was_cur = st.cur; row_sel = -1; }
    const uint32_t now = now_ms();
    tv_weak_step(&weak, st.running && st.locked, st.loss_pm, now);
    if (st.running && st.freq_hz) band = st.freq_hz > 1000000000u;
    if (dial[0] && now - dial_ms > 1500) dial_commit();
    if (surfing && view == V_WATCH) {
        static const uint32_t every[3] = { 5000, 10000, 30000 };
        if (now - surf_ms >= every[o.surf % 3]) { surf_ms = now; step_channel(1); }
    }
#ifdef TV_LAB_TEXT_COLS
    /* the page timer turns text pages on its own, only in TEXT */
    static const uint32_t timer_ms[4] = { 0, 10000, 20000, 30000 };
    if (mode == M_TEXT && o.page_timer && !page_entry[0] && now - page_ms >= timer_ms[o.page_timer & 3]) turn_page(1);
#endif
    if (feedback[0] && now - feedback_ms > 6000) feedback[0] = 0;
    {
        int idx[MAX_CH];
        const int n = of_mode(&st, mode, idx);
        if (guide_sel >= n) guide_sel = 0;
    }
    full_apply(full && view == V_WATCH);
    ls_btn_clear_hits();
    set_hit.h = 0;
    if (full && view == V_WATCH) {
        draw_full(sf, a, &st);
        if (ls_tui_is_square()) draw_sheet_keys(sf, a, &st);
        return;
    }
    const bool portrait = a.w < 90;
    const int bar_focus = slot == 0 ? focus : -1;
    ls_btn_t keys[6];
    const int nk = bar_keys(keys, &st);
    /* sideways with the keyboard on, its keys do what the bar does */
    const bool typed = !portrait && !ls_tui_is_square() && ls_tui_keyboard_mode();
    const int kh = typed ? 0 : ls_btn_raised_height(a, nk);
    const int foot = ls_tui_is_square() ? 0 : 1, bottom = a.y + a.h - foot - kh;
    if (ls_tui_is_square() && view == V_WATCH) {
        draw_square(sf, a, &st);
        draw_sheet_keys(sf, a, &st);
        return;
    }
    if (portrait) {
        int y = a.y;
        if (view == V_GUIDE) {
            draw_guide(sf, a, tui_rect_make(a.x, y, a.w, bottom - y), &st);
        } else if (view == V_SCAN) {
            draw_header(sf, a, tui_rect_make(a.x, y, a.w, 7), &st);
            ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
            draw_scan(sf, a, tui_rect_make(a.x, y + 7, a.w, bottom - y - 7), &st);
        } else if (view == V_AIM) {
            const int hh = ls_tui_is_square() ? 0 : 7;
            if (hh) draw_header(sf, a, tui_rect_make(a.x, y, a.w, hh), &st);
            ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
            draw_aim(sf, tui_rect_make(a.x, y + hh, a.w, bottom - y - hh), &st);
        } else {
            draw_header(sf, a, tui_rect_make(a.x, y, a.w, 7), &st);
            y += 7;
            int ph = picture_rows(a.w - 2, st.width, st.height);
            if (mode == M_TEXT && st.locked) ph = 23;          /* a whole page and its title row */
            draw_set(sf, a, tui_rect_make(a.x, y, a.w, ph + 2), &st);
            y += ph + 2;
            draw_box(sf, a, tui_rect_make(a.x + 1, y, a.w - 2, 5), &st);
            y += 5;
            const int lw = a.w / 2, left = bottom - y;
            const int ph2 = left >= 22 ? 10 : 9;
            if (left >= ph2) {
                draw_signal(sf, a, tui_rect_make(a.x, y, lw, ph2), &st);
                draw_picture(sf, a, tui_rect_make(a.x + lw, y, a.w - lw, ph2), &st);
                y += ph2;
            }
            const int rest = bottom - y;
            if (rest >= 4) {
                const int lower = st.nline && mode != M_TEXT ? o.lower : 0;
                if (lower == 2 && rest >= 10) {
                    int idx[MAX_CH];
                    const int n = of_mode(&st, mode, idx);
                    const int want = n + (ls_tui_compact() ? 2 : 6), lh = want <= rest - 5 ? want : rest - 5;
                    draw_list(sf, a, tui_rect_make(a.x, y, a.w, lh), &st);
                    draw_tape(sf, a, tui_rect_make(a.x, y + lh, a.w, rest - lh), &st);
                } else if (lower >= 1) draw_list(sf, a, tui_rect_make(a.x, y, a.w, rest), &st);
                else draw_tape(sf, a, tui_rect_make(a.x, y, a.w, rest), &st);
            }
        }
        ls_btn_bar_raised(sf, tui_rect_make(a.x, bottom, a.w, kh), keys, nk, bar_focus);
    } else {
        /* the set on the left as large as the height allows, plates right */
        const int ph = a.h - 7 - foot - kh;
        int pw = (ph * 17 * st.width + st.height * 5) / (st.height * 10);
        if (pw > a.w - 46) pw = a.w - 46;
        if (view == V_WATCH) {
            draw_set(sf, a, tui_rect_make(a.x, a.y, pw + 2, ph + 2), &st);
            draw_box(sf, a, tui_rect_make(a.x + 1, a.y + ph + 2, pw, 5), &st);
        } else {
            ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
            const tui_rect big = tui_rect_make(a.x, a.y, pw + 2, bottom - a.y);
            if (view == V_GUIDE) draw_guide(sf, a, big, &st);
            else if (view == V_AIM) draw_aim(sf, big, &st);
            else draw_scan(sf, a, big, &st);
        }
        const int rx = a.x + pw + 3, rw = a.x + a.w - rx;
        int y = a.y;
        draw_header(sf, a, tui_rect_make(rx, y, rw, 7), &st);
        y += 7;
        const int h2 = (bottom - y) / 2;
        draw_signal(sf, a, tui_rect_make(rx, y, rw, h2), &st);
        if (st.running && !st.locked) draw_quiet(sf, a, tui_rect_make(rx, y + h2, rw, bottom - y - h2), &st);
        else if (!st.running && s_refused) draw_tape(sf, a, tui_rect_make(rx, y + h2, rw, bottom - y - h2), &st);
        else draw_picture(sf, a, tui_rect_make(rx, y + h2, rw, bottom - y - h2), &st);
        if (!typed) ls_btn_bar_raised(sf, tui_rect_make(a.x, bottom, a.w, kh), keys, nk, bar_focus);
    }
    if (ls_tui_is_square()) {                /* no rows to spare: a message sits on the lowest frame line */
        if (!feedback[0]) return;
        char t[72];
        snprintf(t, sizeof(t), " %.*s ", a.w - 6 < 68 ? a.w - 6 : 68, feedback);
        put(sf, a, a.x + (a.w - (int)strlen(t)) / 2, bottom - 1, t, BRIGHT(TUI_YELLOW));
        return;
    }
    /* how it is coming in, once there is anything to say */
    char live[64] = "";
    if (st.running && st.pkts) snprintf(live, sizeof(live), "%u.%u fps   %u.%u%% lost   %" PRIu32 " packets", st.fps10 / 10u, st.fps10 % 10u, st.loss_pm / 10u, st.loss_pm % 10u, st.pkts);
    ls_safe_line(sf, a, a.y + a.h - 1, feedback[0] ? feedback : live,
                 feedback[0] ? BRIGHT(TUI_YELLOW) : loss_hue(st.loss_pm));
}

/* The guide opens on the channel being watched, as a cable box's did. */
static void open_guide(void)
{
    view_t st;
    read_view(&st);
    int idx[MAX_CH];
    const int n = of_mode(&st, mode, idx);
    guide_sel = 0;
    for (int k = 0; k < n; k++) if (idx[k] == st.cur) guide_sel = k;
    view = V_GUIDE;
    focus = -1;
    list_top = guide_sel - 3;           /* a few before it */
}

static void chose(int kind, int arg);
static bool key(ls_tk_t k, char c);
static void key_action(char c)
{
    if (c == '-' || c == ',') { if (mode == M_TEXT) turn_page(-1); else step_channel(-1); }
    else if (c == '+' || c == '=' || c == '.') { if (mode == M_TEXT) turn_page(1); else step_channel(1); }
    else if (c == 'm') next_mode();
    else if (c == 'g') { if (view == V_GUIDE) { view = V_WATCH; focus = -1; } else open_guide(); }
    else if (c == 'w' && view == V_GUIDE) (void)key(LS_TK_ENTER, 0);
    else if (c == 'w' && view == V_SCAN && row_sel >= 0) chose(H_FOUND, row_sel);
    else if (c == 'w') { view = V_WATCH; focus = -1; }
    else if (c == 'n') scan();
    else if (c == 'a') aim();
    else if (c == 'c') { if (view == V_AIM) ls_aim_clear(); }
    else if (c == 's') snap();
    else if (c == 'r') record();
    else if (c == 'f') toggle_surf();
    else if (c == 'z') full_set(!(full && view == V_WATCH));
    else if (c == 'u') { o.mute = !o.mute; changed(); }
}

static void press(int i)
{
    view_t st;
    read_view(&st);
    ls_btn_t keys[6];
    const int n = bar_keys(keys, &st);
    if (i < 0 || i >= n) return;
    if (keys[i].key == LS_OPT_KEY) ls_opt_open(&CTX_TV);
    else key_action(keys[i].key);
}

static bool key(ls_tk_t k, char c)
{
    if (reopen) return false;
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (k == LS_TK_CHAR && ls_opt_key(&CTX_TV, c)) { full_apply(false); return true; }
    /* any key ends SURF, as a real remote's would */
    if (surfing && !(k == LS_TK_CHAR && c == 'f')) { surfing = false; say("SURF stopped"); }
    if (full && view == V_WATCH && (k == LS_TK_ESC || k == LS_TK_ENTER || k == LS_TK_TAB)) { full_set(false); return true; }
    view_t st;
    read_view(&st);
    int idx[MAX_CH];
    const int n = of_mode(&st, mode, idx);
    if (view == V_GUIDE && (k == LS_TK_UP || k == LS_TK_DOWN)) {
        if (n) guide_sel = (guide_sel + (k == LS_TK_DOWN ? 1 : -1) + n) % n;
        return true;
    }
    if (view == V_GUIDE && k == LS_TK_ENTER && focus < 0) {
        if (n) { pick(idx[guide_sel]); view = V_WATCH; }
        return true;
    }
    if (k == LS_TK_ESC && view != V_WATCH) { view = V_WATCH; focus = -1; return true; }
    if (view == V_WATCH && (k == LS_TK_UP || k == LS_TK_DOWN)) { key_action(k == LS_TK_UP ? '+' : '-'); return true; }
    if (mode == M_TEXT && view == V_WATCH && (k == LS_TK_LEFT || k == LS_TK_RIGHT)) { turn_page(k == LS_TK_RIGHT ? 1 : -1); return true; }
    if (k == LS_TK_TAB) { ls_btn_navigate(k, &slot, &focus, view == V_WATCH); return true; }
    if (k == LS_TK_ENTER) {
        if (focus >= 0 && ls_btn_enabled(slot, focus)) {
            if (slot == FULL_SLOT) full_set(true);
            else press(focus);
        }
        return true;
    }
    if (k == LS_TK_BACKSPACE && page_entry[0]) { page_entry[strlen(page_entry) - 1] = 0; return true; }
    if (k == LS_TK_BACKSPACE && dial[0]) { dial[0] = 0; return true; }
    if (k != LS_TK_CHAR || !c) return false;
    if (c >= '0' && c <= '9') {
        if (mode == M_TEXT) {
            /* three digits make a page */
            const size_t len = strlen(page_entry);
            if (len < 3) { page_entry[len] = c; page_entry[len + 1] = 0; }
            if (strlen(page_entry) == 3) {
                const int p = atoi(page_entry);
                page_entry[0] = 0;
                if (p >= 100 && p <= 199) { text_page = (uint16_t)p; page_ms = now_ms(); }
                else say("Pages are 100 to 199");
            }
            return true;
        }
        const size_t len = strlen(dial);
        dial[len] = c;
        dial[len + 1] = 0;
        dial_ms = now_ms();
        if (len + 1 >= 2) dial_commit();
        return true;
    }
    if (mode == M_TEXT && (c == '<' || c == '>')) { turn_page(c == '>' ? 1 : -1); return true; }
    if (strchr("-,+=.mgwnsrfuzac", c)) { key_action(c); return true; }
    return false;
}

static void chose(int kind, int arg)
{
    switch (kind) {
    case H_CHANNEL: pick(arg); view = V_WATCH; break;
    case H_FOUND:
#ifdef TV_LAB_MAX_CHANNELS
        o.freq = s_found[arg].freq_hz;
        band = o.freq > 1000000000u;
        changed();
        retune();
        view = V_WATCH;
#endif
        break;
    case H_START: start(); break;
    case H_SCAN: scan(); break;
    case H_AIM: aim(); break;
    case H_PAGE_PREV: turn_page(-1); break;
    case H_PAGE_NEXT: turn_page(1); break;
    case H_PAGE: text_page = (uint16_t)arg; page_ms = now_ms(); break;
    default: break;
    }
}
static bool touch(int x, int y)
{
    if (reopen) return false;
    if (surfing) { surfing = false; say("SURF stopped"); }
    if (full && view == V_WATCH && y < LS_DECK_ROW) { full_set(false); return true; }
    if (ls_btn_hit_slot(x, y, FULL_SLOT) >= 0) { full_set(!full); return true; }
    const int i = ls_btn_hit(x, y);
    if (i >= 0) {
        if (ls_btn_enabled(0, i)) press(i);
        return true;
    }
    if (ls_open_key_hit(x, y)) { chose(open_kind, open_arg); return true; }
    if (ls_slide_pick_tap_is_lift(&list_drag)) return true;
    for (int h = 0; h < nhits; h++) {
        const tui_rect r = hits[h].r;
        if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) continue;
        chose(hits[h].kind, hits[h].arg);
        return true;
    }
    if (set_hit.h > 0 && tui_rect_contains(set_hit, x, y)) full_set(true);
    return true;
}

/* A finger drawn across the picture goes to the next one, as a page is
   turned: to the left is on, to the right is back. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx || view != V_WATCH) return false;
    if (surfing) { surfing = false; say("SURF stopped"); }
    key_action(dx < 0 ? '+' : '-');
    return true;
}

const ls_tui_screen_t ls_scr_tv = { .name = "LAKE TV", .swipe = swipe,
    /* HELP lists these; no row of the screen does */
    .hint_in_help = true,
    .hint = "-/+: channel | 0-9: go to | M: mode | G: guide | N: scan | A: aim the antenna | Z: full screen | F: surf | U: mute | S: snap | R: record",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch };
