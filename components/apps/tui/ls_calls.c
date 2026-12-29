#include "ls_calls.h"
#include "core/ls_tz.h"
#include "ls_talk.h"
#include "call_archive.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_audio_view.h"
#include "ls_glyph.h"
#include "ls_braille.h"
#include "ls_tui.h"
#include "ls_media_widgets.h"
#include "ls_level.h"
#include "ls_motion.h"
#include "ls_music_backend.h"
#include "ls_picker.h"
#include "ls_deskui.h"
#include "ls_tui_screen.h"
#include "ls_slide.h"
#include "ls_square_list.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "ls_textpack.h"
#ifdef _WIN32
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#endif

static bool opened, replay, sq_page;
static int selected, top, visible;
static const char *return_receiver;
static tui_rect list_area, progress_area, strip_area;
/* The receiver's live face, when it has one (see ls_calls.h). */
static const ls_calls_live_t *live, *live_hook;
static const char *live_receiver;
static int filter, order, focus = -1, playing_index = -1;
static uint32_t filter_tg;
/* The recording ls_calls_replay is waiting for, 0 for none. */
static uint32_t want_hz;
static int64_t want_until;
enum {
  PREV,
  PLAY,
  NEXT,
  QUIETER,
  MUTE,
  LOUDER,
  STOP,
  DELETE,
  OPTIONS,
  BACK,
  FILES,
  KEEP,
  SORT,
  PAGEUP,
  PAGEDOWN,
  ALL,
  P25,
  FM,
  TODAY,
  TG,
  LIVE0,
  LIVE1,
  ACTIONS
};
#ifdef ESP_PLATFORM
#include "esp_attr.h"
static EXT_RAM_BSS_ATTR tui_rect hits[ACTIONS];
static EXT_RAM_BSS_ATTR bool enabled[ACTIONS];
static EXT_RAM_BSS_ATTR char playing_path[CALL_PATH_MAX];
#else
static tui_rect hits[ACTIONS];
static bool enabled[ACTIONS];
static char playing_path[CALL_PATH_MAX];
#endif
static const char *const sorts[] = {"NEWEST", "OLDEST", "SOURCE", "LENGTH",
                                    "SIZE"};
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
static int restore_volume;
#ifdef ESP_PLATFORM
EXT_RAM_BSS_ATTR
#endif
static ls_level_t speaker;
#endif
/* Paths are pinned to the rendered rows; an SD refresh cannot redirect a
   tap or a pending delete confirmation to a different call. */
#ifdef ESP_PLATFORM
#include "esp_attr.h"
static EXT_RAM_BSS_ATTR call_entry_t chosen, candidate;
static EXT_RAM_BSS_ATTR call_meta_t playing_meta;
static EXT_RAM_BSS_ATTR call_entry_t rows[CALL_RECENT_MAX];
#else
static call_entry_t chosen, candidate;
static call_meta_t playing_meta;
static call_entry_t rows[CALL_RECENT_MAX];
#endif
static int row_count;
static char note[80];
/* The newest recording on the card, whatever the filter shows. */
static int64_t archive_newest;
/* Where each visible card landed, for a tap to find it again. */
#define CARD_SLOTS 24
#ifdef ESP_PLATFORM
static EXT_RAM_BSS_ATTR tui_rect card_hit[CARD_SLOTS];
static EXT_RAM_BSS_ATTR int card_index[CARD_SLOTS];
#else
static tui_rect card_hit[CARD_SLOTS];
static int card_index[CARD_SLOTS];
#endif
static int card_shown;
/* A recording newer than any seen arrives from the top: the cards below
   make way over a few frames, and the new one says NEW for a while. Only a
   real arrival moves this list. */
static ls_fresh_t arrival;
static int64_t newest_seen;


static int opt_get(const ls_opt_t *o) { return call_archive_option(o->arg); }
static void opt_set(const ls_opt_t *o, int v) {
  call_archive_set_option(o->arg, v);
}
static double opt_num(const ls_opt_t *o) { return call_archive_option(o->arg); }
static void opt_set_num(const ls_opt_t *o, double v) {
  call_archive_set_option(o->arg, (int)v);
}
static const char *opt_text(const ls_opt_t *o) {
  (void)o;
  return call_archive_talkgroups();
}
static void opt_set_text(const ls_opt_t *o, const char *s) {
  (void)o;
  if (!call_archive_set_talkgroups(s))
    LS_SNPUTS(t_ls_calls_use_up_to_32, note, sizeof(note), "Use up to 32 talkgroups, 1..65535, separated by commas");
}
static void browse(const ls_opt_t *o) {
  (void)o;
  if (opened)
    return;
  const char *radio = ls_tui_radio_claimed();
  ls_calls_open(radio && !strcmp(radio, "FM") ? "FM" : "P25");
}
static double utc_offset(const ls_opt_t *o) {
  (void)o;
  return call_archive_option(CALL_OPT_UTC_QUARTERS) / 4.0;
}
static void set_utc_offset(const ls_opt_t *o, double hours) {
  (void)o;
  call_archive_set_option(CALL_OPT_UTC_QUARTERS, (int)(hours * 4));
}
static void show_utc_offset(const ls_opt_t *o, char *out, size_t n) {
  if (call_archive_option(CALL_OPT_UTC_QUARTERS))
    snprintf(out, n, "%+.2f h", utc_offset(o));
  else
    snprintf(out, n, "%s", ls_tz_current_label());
}
static const ls_opt_t OPT_CALLS[] = {
    {.label = "Recent calls",
     .kind = LS_OPT_ACTION,
     .act = browse,
     .leaves = true},
    {.label = "Record P25",
     .kind = LS_OPT_TOGGLE,
     .arg = CALL_OPT_P25,
     .get = opt_get,
     .set = opt_set},
    {.label = "Record FM",
     .kind = LS_OPT_TOGGLE,
     .arg = CALL_OPT_FM,
     .get = opt_get,
     .set = opt_set},
    {.label = "Record DMR",
     .kind = LS_OPT_TOGGLE,
     .arg = CALL_OPT_DMR,
     .get = opt_get,
     .set = opt_set},
    {.label = "Minimum call (ms)",
     .kind = LS_OPT_LEVEL,
     .arg = CALL_OPT_MIN_MS,
     .num = opt_num,
     .set_num = opt_set_num,
     .lo = 0,
     .hi = 10000,
     .step = 100,
     .unit = "milliseconds"},
    {.label = "Keep newest days",
     .kind = LS_OPT_LEVEL,
     .arg = CALL_OPT_DAYS,
     .num = opt_num,
     .set_num = opt_set_num,
     .lo = 0,
     .hi = 365,
     .step = 1,
     .unit = "UTC days; 0 keeps all"},
    {.label = "Only listed talkgroups",
     .kind = LS_OPT_TOGGLE,
     .arg = CALL_OPT_FILTER,
     .get = opt_get,
     .set = opt_set},
    {.label = "Talkgroup list",
     .kind = LS_OPT_TEXT,
     .text = opt_text,
     .set_text = opt_set_text,
     .max = 191},
    {.label = "Local UTC offset",
     .kind = LS_OPT_LEVEL,
     .num = utc_offset,
     .set_num = set_utc_offset,
     .show = show_utc_offset,
     .lo = -12,
     .hi = 14,
     .step = .25,
     .unit = "Hours east of UTC; 0 is the zone in SETTINGS"},
};
const ls_opt_ctx_t ls_calls_options = {.name = "CALLS",
                                       .job = -1,
                                       .radio = LS_RSEL_NONE,
                                       LS_OPT_ROWS(OPT_CALLS),
                                       .back_to_screen = true};

/* Local dates belong to the operator; archive folders retain their UTC policy.
 */
static bool local_tm(time_t t, struct tm *out) {
  /* The zone in SETTINGS, daylight time included. An offset saved here goes
     before it, for a zone SETTINGS does not have. */
  const int quarters = call_archive_option(CALL_OPT_UTC_QUARTERS);
  return quarters ? call_utc_tm(t + (time_t)quarters * 900, out) : ls_tz_local(t, out);
}
static bool same_day(int64_t stamp, time_t now) {
  struct tm a, b;
  return stamp > 0 && local_tm((time_t)stamp, &a) && local_tm(now, &b) &&
         a.tm_year == b.tm_year && a.tm_yday == b.tm_yday;
}
static int compare(const void *a, const void *b) {
  const call_entry_t *x = a, *y = b;
  int c = 0;
  switch (order) {
  case 1:
    c = x->meta.time < y->meta.time ? -1 : x->meta.time > y->meta.time;
    break;
  case 2:
    c = x->meta.talkgroup < y->meta.talkgroup
            ? -1
            : x->meta.talkgroup > y->meta.talkgroup;
    break;
  case 3:
    c = x->duration_ms > y->duration_ms ? -1 : x->duration_ms < y->duration_ms;
    break;
  case 4:
    c = x->bytes > y->bytes ? -1 : x->bytes < y->bytes;
    break;
  default:
    c = x->meta.time > y->meta.time ? -1 : x->meta.time < y->meta.time;
    break;
  }
  return c ? c : strcmp(x->path, y->path);
}
static void load_rows(void) {
  char previous[CALL_PATH_MAX] = "";
  if (selected >= 0 && selected < row_count)
    snprintf(previous, sizeof(previous), "%s", rows[selected].path);
  row_count = 0;
  archive_newest = 0;
  time_t now = time(NULL);
  for (int i = 0; i < call_archive_count() && i < CALL_RECENT_MAX; i++) {
    if (!call_archive_entry(i, &candidate))
      break;
    if (candidate.meta.time > archive_newest)
      archive_newest = candidate.meta.time;
    bool p25 = candidate.meta.rate == 8000 || candidate.meta.talkgroup != 0 ||
               candidate.meta.source != 0;
    if ((filter == 1 && !p25) || (filter == 2 && p25) ||
        (filter == 3 && !same_day(candidate.meta.time, now)) ||
        (filter == 4 && candidate.meta.talkgroup != filter_tg))
      continue;
    ls_media_insert(rows, &row_count, CALL_RECENT_MAX, sizeof(rows[0]),
                    &candidate, compare);
  }
  if (selected >= row_count)
    selected = row_count ? row_count - 1 : 0;
  playing_index = -1;
  for (int i = 0; i < row_count; i++) {
    if (previous[0] && !strcmp(previous, rows[i].path))
      selected = i;
    if (playing_path[0] && !strcmp(playing_path, rows[i].path))
      playing_index = i;
  }
}
void ls_calls_set_live(const char *receiver, const ls_calls_live_t *hook) {
  live_receiver = hook ? receiver : NULL;
  live_hook = hook;
  if (opened && !hook)
    live = NULL;
}
void ls_calls_show_talkgroup(uint32_t talkgroup) {
  filter_tg = talkgroup;
  filter = talkgroup ? 4 : 0;
  selected = top = 0;
  focus = -1;
  if (opened)
    load_rows();
}
void ls_calls_open(const char *receiver) {
  live = live_hook && receiver && live_receiver &&
                 !strcmp(receiver, live_receiver)
             ? live_hook
             : NULL;
  call_archive_init();
  call_archive_refresh();
  return_receiver = receiver;
  want_hz = 0;
  opened = true;
  sq_page = false;
  filter = order = 0;
  selected = top = row_count = 0;
  focus = -1;
  note[0] = 0;
  newest_seen = 0;
  playing_path[0] = 0;
  ls_audio_view_open();
}
void ls_calls_replay(const char *receiver, uint32_t hz) {
  ls_calls_open(receiver);
  want_hz = hz;
  want_until = esp_timer_get_time() + 4000000;
}
bool ls_calls_active(void) { return opened; }
void ls_calls_look(void) {
  call_archive_init();
  call_archive_refresh();
}
static EXT_RAM_BSS_ATTR struct { uint32_t hz; int64_t time; } made[CALL_RECENT_MAX];
static int have;
static void read_made(void) {
  static int64_t read_us;
  static EXT_RAM_BSS_ATTR call_entry_t entry;
  const int64_t now = esp_timer_get_time();
  if (!read_us || now - read_us > 1000000) {
    read_us = now;
    have = 0;
    for (int i = 0; i < call_archive_count() && have < CALL_RECENT_MAX; i++) {
      if (!call_archive_entry(i, &entry))
        break;
      made[have].hz = entry.meta.hz;
      made[have++].time = entry.meta.time;
    }
  }
}
int ls_calls_hours(uint32_t hz, uint8_t hour[24]) {
  read_made();
  int n = 0;
  memset(hour, 0, 24);
  for (int i = 0; i < have; i++) {
    const time_t t = (time_t)made[i].time;
    struct tm tm;
    if ((hz && made[i].hz != hz) || made[i].time < 1600000000 || !localtime_r(&t, &tm))
      continue;
    hour[tm.tm_hour % 24]++;
    n++;
  }
  return n;
}
int ls_calls_heard(uint32_t hz, int64_t *newest, bool *more) {
  read_made();
  int n = 0;
  int64_t last = 0;
  for (int i = 0; i < have; i++)
    if (made[i].hz == hz) {
      n++;
      if (made[i].time > last)
        last = made[i].time;
    }
  if (newest)
    *newest = last;
  if (more)
    *more = have >= CALL_RECENT_MAX;
  return n;
}
static bool stop(bool resume) {
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (replay) {
    ls_music_close();
    if (ls_music_is_open()) {
      snprintf(note, sizeof(note), "%s", ls_music_error());
      return false;
    }
    if (resume)
      ls_tui_radio_want(return_receiver);
  }
#else
  (void)resume;
#endif
  replay = false;
  playing_path[0] = 0;
  playing_index = -1;
  ls_audio_view_reset();
  return true;
}
void ls_calls_leave(void) {
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  ls_volume_leave(&speaker);
#endif
  /* An unopened CALLS view owns no audio buffers to reset or release. */
  if (!opened && !replay) return;
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (replay) ls_music_close_request();
#endif
  replay = opened = false;
  playing_path[0] = 0;
  playing_index = -1;
  ls_audio_view_close();
}
static void cancel_delete(void) {}
static void confirm_delete(int index) {
  if (index != 1)
    return;
  if (replay && !strcmp(chosen.path, playing_path) && !stop(true))
    return;
  snprintf(note, sizeof(note), "%s",
           call_archive_delete(chosen.path) ? "Delete queued; refreshing card"
                                            : "Card busy; try again");
}
static void play_selected(void) {
  if (selected < 0 || selected >= row_count)
    return;
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (replay && !strcmp(rows[selected].path, playing_path) &&
      ls_music_state() != LS_MUSIC_STOPPED) {
    if (!ls_music_toggle())
      snprintf(note, sizeof(note), "%s", ls_music_error());
    return;
  }
  ls_tui_radio_want(NULL);
  if (!replay)
    replay = ls_music_open();
  if (!replay || !ls_music_play_path(rows[selected].path)) {
    snprintf(note, sizeof(note), "%s", ls_music_error());
    if (replay)
      stop(true);
    else
      ls_tui_radio_want(return_receiver);
  } else {
    snprintf(playing_path, sizeof(playing_path), "%s", rows[selected].path);
    playing_index = selected;
    playing_meta = rows[selected].meta;
    note[0] = 0;
    ls_audio_view_reset();
  }
#else
  snprintf(note, sizeof(note), "Playback requires the device audio decoder");
#endif
}
/* The recording asked for, once it is in the list. */
static void play_wanted(void) {
  if (!want_hz) return;
  for (int i = 0; i < row_count; i++) {
    if (rows[i].meta.hz != want_hz) continue;
    selected = i;
    want_hz = 0;
    play_selected();
    return;
  }
  if (esp_timer_get_time() < want_until) return;
  snprintf(note, sizeof(note), "No recording of %u.%03u on the card",
           (unsigned)(want_hz / 1000000u), (unsigned)(want_hz % 1000000u / 1000u));
  want_hz = 0;
}
#ifdef ESP_PLATFORM
static void return_from_files(void) {
  int saved_filter = filter, saved_order = order;
  ls_calls_open(return_receiver);
  filter = saved_filter;
  order = saved_order;
  load_rows();
  for (int i = 0; i < row_count; i++)
    if (!strcmp(rows[i].path, chosen.path)) {
      selected = i;
      break;
    }
}
#endif
static void action(int id) {
  focus = -1;
  if (id == BACK) {
    if (stop(true)) {
      opened = false;
      ls_audio_view_close();
    }
    return;
  }
  if (id == OPTIONS) {
    ls_opt_open(&ls_calls_options);
    return;
  }
  if (id == STOP) {
    stop(true);
    return;
  }
  if (id == LIVE0 || id == LIVE1) {
    if (live && live->press)
      live->press(id - LIVE0);
    return;
  }
  if (id >= ALL && id <= TG) {
    if (id == TG) {
      if ((!row_count || !rows[selected].meta.talkgroup) && !filter_tg) {
        LS_SNPUTS(t_ls_calls_select_a_p25_talkgroup, note, sizeof(note), "Select a P25 talkgroup first");
        return;
      }
      if (row_count && rows[selected].meta.talkgroup)
        filter_tg = rows[selected].meta.talkgroup;
    }
    filter = id - ALL;
    top = 0;
    load_rows();
    return;
  }
  if (id == SORT) {
    order = (order + 1) % 5;
    load_rows();
    return;
  }
  if (id == PAGEUP || id == PAGEDOWN) {
    selected += (id == PAGEUP ? -visible : visible);
    if (selected < 0)
      selected = 0;
    if (selected >= row_count)
      selected = row_count ? row_count - 1 : 0;
    return;
  }
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (id == QUIETER || id == LOUDER) {
    ls_media_volume_step(id == LOUDER ? 1 : -1);
    return;
  }
  if (id == MUTE) {
    int v = ls_music_volume();
    if (v) {
      restore_volume = v;
      ls_music_volume_step(-v);
    } else if (restore_volume)
      ls_music_volume_step(restore_volume);
    return;
  }
#endif
  if (!row_count)
    return;
  if (id == PREV || id == NEXT) {
    selected = ls_music_step(playing_index >= 0 ? playing_index : selected,
                             row_count, id == PREV ? -1 : 1);
    play_selected();
    return;
  }
  if (id == PLAY) {
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
    if (replay && ls_music_state() != LS_MUSIC_STOPPED) {
      if (!ls_music_toggle())
        snprintf(note, sizeof(note), "%s", ls_music_error());
      return;
    }
#endif
    play_selected();
    return;
  }
  chosen = rows[selected];
  if (id == KEEP) {
    snprintf(note, sizeof(note), "%s",
             call_archive_protect(chosen.path, !chosen.kept)
                 ? "Protection queued; refreshing card"
                 : "Card busy; try again");
  } else if (id == DELETE) {
    ls_picker_open("DELETE CALL?", confirm_delete);
    ls_picker_back(cancel_delete);
    ls_picker_add("CANCEL", "Keep this recording");
    ls_picker_add("DELETE", LS_TEXT(t_ls_calls_remove_wav_and_metadata, "Remove WAV and metadata"));
    ls_picker_select(0);
  } else if (id == FILES) {
#ifdef ESP_PLATFORM
    extern bool ls_scr_files_show_path(const char *path,
                                       void (*on_return)(void));
    /* FILES is deliberately an explicit action; replay always stays here. */
    if (stop(true) && ls_scr_files_show_path(chosen.path, return_from_files)) {
      opened = false;
      ls_audio_view_close();
    }
#else
    snprintf(note, sizeof(note), "FILES: %s", strrchr(chosen.path, '/') + 1);
#endif
  }
}
/* ------------------------------------------------------------ shared art -- */

uint8_t ls_calls_tg_hue(uint32_t talkgroup) {
  /* Five hues that read on black and are not an alert: one per talkgroup,
     stable across reboots, so a colour comes to mean a talkgroup. */
  /* Blue only ever bright: plain blue is too dark to read on black. */
  static const uint8_t HUES[] = {TUI_CYAN, TUI_GREEN, TUI_MAGENTA, TUI_YELLOW,
                                 TUI_BLUE | TUI_BRIGHT};
  if (!talkgroup)
    return TUI_GREEN;
  return HUES[(talkgroup * 2654435761u >> 16) % 5u];
}
static int big_advance(char c) {
  return c == '.' || c == ':' ? 2 : c == ' ' ? 2 : 4;
}
int ls_calls_big_width(const char *text) {
  int w = 0;
  for (const char *p = text; p && *p; ++p)
    if (ls_glyph_has(*p) || *p == '.' || *p == ':' || *p == ' ')
      w += big_advance(*p);
  return w > 0 ? w - 1 : 0;
}
/* One character as a dot-matrix sign: each stroke of the 3x5 figure is a
   2x2 block of braille dots, three cells wide and three rows tall, with a
   dot of air above and below. Dots, not blocks: it reads like the LED
   sign on a dispatch console and stays in the house's braille idiom. */
static void dot_char(tui_surface *sf, tui_rect clip, int x, int y,
                     const char *const *fig, int cells, uint8_t attr) {
  for (int cy = 0; cy < LS_CALLS_BIG_ROWS; cy++)
    for (int cx = 0; cx < cells; cx++) {
      unsigned bits = 0;
      for (int dy = 0; dy < 4; dy++)
        for (int dx = 0; dx < 2; dx++) {
          const int px = (cx * 2 + dx) / 2, py = (cy * 4 + dy - 1) / 2;
          if (cy * 4 + dy - 1 < 0 || py >= LS_GLYPH_ROWS || px >= LS_GLYPH_COLS)
            continue;
          if (fig[py][px] != 'X')
            continue;
          bits |= dy < 3 ? 1u << (dx * 3 + dy) : 1u << (6 + dx);
        }
      if (bits)
        ls_braille_glyph_put(sf, clip, x + cx, y + cy, (int16_t)(0x2800 | bits), attr);
    }
}
int ls_calls_big_text(tui_surface *sf, tui_rect clip, int x, int y,
                      const char *text, uint8_t attr) {
  static const char *const DOT[LS_GLYPH_ROWS] = {"   ", "   ", "   ", "   ", "X  "};
  static const char *const COLON[LS_GLYPH_ROWS] = {"   ", "X  ", "   ", "X  ", "   "};
  for (const char *p = text; p && *p; ++p) {
    const char c = *p;
    if (c == '.')
      dot_char(sf, clip, x, y, DOT, 1, attr);
    else if (c == ':')
      dot_char(sf, clip, x, y, COLON, 1, attr);
    else if (ls_glyph_has(c))
      dot_char(sf, clip, x, y, ls_glyph_figure(c), 3, attr);
    else if (c != ' ')
      continue;
    x += big_advance(c);
  }
  return x;
}
int ls_calls_chip(tui_surface *sf, tui_rect clip, int x, int y,
                  const char *text, uint8_t hue) {
  const int n = (int)strlen(text);
  if (ls_tui_is_square()) {     /* a word in its colour, no patch behind it */
    char t[24];
    snprintf(t, sizeof(t), " %.20s ", text);
    tui_put_str(sf, clip, x, y, t, TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    return x + n + 3;
  }
  tui_rect chip = tui_rect_intersect(tui_rect_make(x, y, n + 2, 1), clip);
  ls_fill_dither(sf, chip, LS_DITHER_HEAVY, hue);
  tui_put_str(sf, clip, x + 1, y, text,
              TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
  return x + n + 3;
}

/* A ruled band with a title, the CALLS frame: '=' in the accent across the
   top, the title set into it. Lighter than a box, so the cards inside it
   read as the content and the frame as the furniture. */
static void rule(tui_surface *sf, tui_rect r, int y, const char *title,
                 uint8_t hue, bool bright) {
  if (ls_tui_compact()) {
    /* A desk window: the row is a group box's or a well's top edge, drawn
       already; the title is its caption. */
    if (title && r.w > (int)strlen(title) + 6) {
      char cap[48];
      snprintf(cap, sizeof(cap), " %s ", title);
      tui_put_str(sf, r, r.x + 1, y, cap,
                  bright ? ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK))
                         : ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK)));
    }
    return;
  }
  const uint8_t line = ls_ink_hue(TUI_ATTR(hue, TUI_BLACK));
  for (int x = r.x; x < r.x + r.w; x++)
    tui_put_char(sf, r, x, y, '=', line);
  if (title && r.w > (int)strlen(title) + 6) {
    char cap[48];
    snprintf(cap, sizeof(cap), "[ %s ]", title);
    tui_put_str(sf, r, r.x + 2, y, cap,
                ls_ink_hue(TUI_ATTR(bright ? (TUI_WHITE | TUI_BRIGHT) : (hue | TUI_BRIGHT),
                         TUI_BLACK)));
  }
}

/* The part of r clear of the camera hole on the TFT: a hole inside r's
   rows takes the side of r it is nearer. Only what the hole touches moves;
   the screen never shifts (an AMOLED has no hole and draws as before). */
static tui_rect clear_of_hole(tui_rect r) {
  tui_rect hole;
  if (!ls_tui_cutout(&hole) || hole.y >= r.y + r.h || hole.y + hole.h <= r.y ||
      hole.x >= r.x + r.w || hole.x + hole.w <= r.x)
    return r;
  if (hole.x - r.x < r.x + r.w - (hole.x + hole.w)) {
    const int nx = hole.x + hole.w + 1;
    r.w -= nx - r.x;
    r.x = nx;
  } else
    r.w = hole.x - 1 - r.x;
  if (r.w < 0)
    r.w = 0;
  return r;
}
static int clear_x(tui_rect r, int y, int rows) {
  return clear_of_hole(tui_rect_make(r.x, y, r.w, rows)).x;
}

/* ----------------------------------------------------------------- keys -- */

static void button(tui_surface *sf, void *ctx, int id, tui_rect r,
                   const char *label, bool on, bool can) {
  (void)ctx;
  if (ls_tui_compact()) {
    /* A desk window: a one-row key, centred in the room it was given. */
    const ls_btn_t b = {label, NULL, 0, on, !can, false};
    int kw = ls_key1_width(&b);
    if (kw > r.w)
      kw = r.w;
    const int x = r.x + (r.w - kw) / 2, y = r.y + (r.h - 1) / 2;
    ls_key1_draw(sf, tui_rect_make(x, y, kw, 1), x, y, &b, focus == id);
    hits[id] = tui_rect_make(x, y, kw, 1);
    enabled[id] = can;
    return;
  }
  hits[id] = r;
  enabled[id] = can;
  tui_box(sf, r, NULL, ls_ink_hue(TUI_ATTR(can ? TUI_CYAN : LS_FAINT_FG, TUI_BLACK)));
  uint8_t ink =
      can ? (on ? ls_ink(LS_INK_KEY_ON, TUI_ATTR(TUI_BLACK, TUI_CYAN)) : TUI_ATTR(TUI_WHITE, TUI_BLACK))
          : LS_ATTR_FAINT;
  tui_rect inner = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
  if (inner.h < 1)
    inner = tui_rect_make(r.x + 1, r.y, r.w - 2, 1);
  tui_fill(sf, inner, ' ', ink);
  tui_put_str(sf, inner,
              inner.x + (inner.w - (int)strlen(label) > 0
                             ? (inner.w - (int)strlen(label)) / 2
                             : 0),
              inner.y + inner.h / 2, label, ink);
  if (focus == id)
    tui_put_char(sf, r, r.x, r.y, '>',
                 ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
}

/* A row of keys, each as wide as its label needs and the spare shared out,
   on one line when they fit and two when they do not. Returns rows used. */
typedef struct {
  int id;
  const char *label;
  bool on, can;
} calls_key_t;
/* A key is a thumb wide at least: eight columns, or its label and frame. */
static int key_min(const calls_key_t *k) {
  const int w = (int)strlen(k->label) + 2;
  return w < 8 ? 8 : w;
}
static int key_need(const calls_key_t *k, int n, int gap) {
  int need = gap * (n - 1);
  for (int i = 0; i < n; i++)
    need += key_min(&k[i]);
  return need;
}
static int key_rows_needed(int w, const calls_key_t *k, int n) {
  return key_need(k, n, -1) <= w ? 3 : 6;
}
static void key_row(tui_surface *sf, tui_rect r, const calls_key_t *k, int n) {
  if (n <= 0)
    return;
  if (r.h <= 3)
    r = clear_of_hole(r);
  if (r.h >= 6 && key_rows_needed(r.w, k, n) == 6) {
    const int first = (n + 1) / 2;
    key_row(sf, tui_rect_make(r.x, r.y, r.w, 3), k, first);
    key_row(sf, tui_rect_make(r.x, r.y + 3, r.w, 3), k + first, n - first);
    return;
  }
  /* Keys stand apart when there is a column to spare between each, and
     share their borders like the top bar's when there is not. */
  const int gap = key_need(k, n, 1) <= r.w ? 1 : -1;
  int spare = r.w - key_need(k, n, gap);
  if (spare < 0)
    spare = 0;
  int x = r.x;
  for (int i = 0; i < n; i++) {
    int w = key_min(&k[i]) + spare / n + (i < spare % n ? 1 : 0);
    if (i == n - 1)
      w = r.x + r.w - x;
    button(sf, NULL, k[i].id, tui_rect_make(x, r.y, w, 3), k[i].label, k[i].on,
           k[i].can);
    x += w + gap;
  }
}

/* --------------------------------------------------------------- header -- */

static void draw_header(tui_surface *sf, tui_rect r, const char *title,
                        uint8_t hue) {
  call_archive_storage_t card;
  call_archive_storage(&card);
  char stats[64], space[64];
  LS_SNPRINTF(t_ls_calls_d_calls_1fm_archive, stats, sizeof(stats), "%d CALLS  %.1fM ARCHIVE  %s",
           call_archive_count(), card.archive / 1e6,
           card.paused ? "PAUSED" : "READY");
  if (card.valid)
    snprintf(space, sizeof(space), "CARD %.2fG FREE%s", card.free / 1e9,
             card.paused ? " / SPACE GUARD" : "");
  else
    LS_SNPUTS(t_ls_calls_card_unknown_recording_paused, space, sizeof(space), "CARD UNKNOWN / RECORDING PAUSED");
  const int sw = (int)strlen(stats) > (int)strlen(space) ? (int)strlen(stats)
                                                         : (int)strlen(space);
  const int sx = r.x + r.w - sw - 1;
  /* The emblem: a handset under its own signal, in the receiver's hue. */
  const uint8_t ink = ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
  int x = r.x + 1;
  if (sx - x >= 6) {
    tui_put_str(sf, r, x, r.y, "((|))", ink);
    tui_put_str(sf, r, x, r.y + 1, " _|_ ", ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    x += 6;
  }
  if (sx - x >= (int)strlen(title) + 2) {
    tui_put_str(sf, r, x, r.y, title, ink);
    for (int i = 0; i < (int)strlen(title); i++)
      tui_put_char(sf, r, x + i, r.y + 1, '=', ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
  }
  tui_put_str(sf, r, sx, r.y, stats, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
  tui_put_str(sf, r, sx, r.y + 1, note[0] ? note : space,
              note[0] ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK))
              : card.paused || !card.valid
                  ? ls_ink_hue(TUI_ATTR(TUI_YELLOW, TUI_BLACK))
                  : LS_ATTR_DIM);
}

/* ------------------------------------------------------------ one call -- */

static bool is_p25(const call_meta_t *m) {
  return m->rate == 8000 || m->talkgroup || m->source;
}
static const char *tg_alias(uint32_t tg) {
  return tg && live && live->alias ? live->alias(tg) : NULL;
}
static void duration_text(char *out, size_t n, uint32_t ms) {
  unsigned sec = ms / 1000;
  if (sec < 60)
    snprintf(out, n, "%.1fs", ms / 1000.);
  else if (sec < 6000)
    snprintf(out, n, "%u:%02u", sec / 60, sec % 60);
  else if (sec < 86400)
    snprintf(out, n, "%uh%02u", sec / 3600, sec / 60 % 60);
  else
    snprintf(out, n, "%ud%02u", sec / 86400, sec / 3600 % 24);
}
static void size_text(char *out, size_t n, uint32_t bytes) {
  if (bytes >= 1073741824)
    snprintf(out, n, "%.1fG", bytes / 1073741824.);
  else if (bytes >= 1048576)
    snprintf(out, n, "%.1fM", bytes / 1048576.);
  else
    snprintf(out, n, "%.0fK", bytes / 1024.);
}
/* What a call is called on a card: its talkgroup, or the FM channel. */
static void call_name(const call_meta_t *m, char *out, size_t n) {
  if (is_p25(m))
    snprintf(out, n, "TG %lu", (unsigned long)m->talkgroup);
  else
    snprintf(out, n, "FM %.3f", m->hz / 1e6);
}

/* THE STAGE without a live receiver, and during a replay: the one call this
   screen is about, large, with the player under it. */
/* Rule, the headline and its air, two lines of detail, the audio picture
   while replaying, the progress bar and the transport. */
static int stage_rows(bool big, int audio, int h) {
  return 1 + (big ? LS_CALLS_BIG_ROWS + 2 : 0) + 2 + audio + 2 + (h + 4);
}
static void draw_stage(tui_surface *sf, tui_rect r, bool replaying,
                       const call_entry_t *e, bool big, int audio, int h) {
  const uint8_t hue = e ? (is_p25(&e->meta) ? ls_calls_tg_hue(e->meta.talkgroup)
                                            : TUI_GREEN)
                        : TUI_CYAN;
  bool playing = false, paused = false;
  uint32_t pos = 0, total = e ? e->duration_ms : 0;
  bool muted = false;
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  playing = replay && ls_music_state() == LS_MUSIC_PLAYING;
  paused = replay && ls_music_state() == LS_MUSIC_PAUSED;
  pos = replay ? ls_music_position_ms() : 0;
  if (replay && ls_music_duration_ms())
    total = ls_music_duration_ms();
  muted = !ls_music_volume();
#endif
  char title[40];
  if (replaying)
    snprintf(title, sizeof(title), "%s", playing ? "REPLAY" : paused ? "PAUSED" : "ENDED");
  else if (row_count)
    snprintf(title, sizeof(title), "CALL %d OF %d", selected + 1, row_count);
  else
    snprintf(title, sizeof(title), "NO CALLS");
  int y = r.y;
  rule(sf, r, y, title, hue, replaying && playing);
  if (e) {
    /* What the call is, as chips on the rule: a P25 call or FM, whether a
       key was applied to the audio, kept, and whether the recording has a
       gap in it. */
    const char *chips[4];
    uint8_t chip_hue[4];
    int n = 0;
    chips[n] = is_p25(&e->meta) ? "P25" : "FM";
    chip_hue[n++] = is_p25(&e->meta) ? TUI_BLUE : TUI_GREEN;
    if (e->meta.descrambled) {
      chips[n] = "BP";
      chip_hue[n++] = TUI_MAGENTA;
    }
    if (e->kept) {
      chips[n] = "KEEP";
      chip_hue[n++] = TUI_YELLOW;
    }
    if (e->drops) {
      chips[n] = "GAP";
      chip_hue[n++] = TUI_RED;
    }
    int width = 0;
    for (int i = 0; i < n; i++)
      width += (int)strlen(chips[i]) + 3;
    int cx = r.x + r.w - width - 1;
    if (cx > r.x + (int)strlen(title) + 8)
      for (int i = 0; i < n; i++)
        cx = ls_calls_chip(sf, r, cx, y, chips[i], chip_hue[i]);
  }
  y++;
  char text[96], name[32];
  if (!e) {
    ls_safe_line(sf, r, y + 1,
                 filter ? "Nothing matches this filter" : "No recordings yet",
                 LS_ATTR_DIM);
    /* The progress bar goes under the words, not over them: a blank row
       when there is room, else straight below. */
    y += y + 3 + 2 <= r.y + r.h ? 3 : 2;
  } else {
    call_name(&e->meta, name, sizeof(name));
    const char *alias = is_p25(&e->meta) ? tg_alias(e->meta.talkgroup) : NULL;
    bool shouted_alias = false;
    if (big) {
      /* The alias when it fits, else the talkgroup's number: the thing a
         listener says out loud. */
      char shout[24];
      if (alias && ls_calls_big_width(alias) <= r.w - 4) {
        snprintf(shout, sizeof(shout), "%s", alias);
        shouted_alias = true;
      } else if (is_p25(&e->meta))
        snprintf(shout, sizeof(shout), "TG %lu", (unsigned long)e->meta.talkgroup);
      else
        snprintf(shout, sizeof(shout), "%.3f", e->meta.hz / 1e6);
      ls_calls_big_text(sf, r, clear_x(r, y + 1, LS_CALLS_BIG_ROWS) + 2, y + 1, shout,
                        ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
      y += LS_CALLS_BIG_ROWS + 2;
    }
    char stamp[40] = "time unknown";
    struct tm tm;
    if (e->meta.time > 0 && local_tm((time_t)e->meta.time, &tm))
      strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S local", &tm);
    /* Whatever the headline did not already say. */
    int x = clear_x(r, y, 1) + 2;
    const bool named = big && !shouted_alias;
    if (!named || shouted_alias) {
      tui_put_str(sf, r, x, y, name, ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
      x += (int)strlen(name) + 2;
    }
    if (alias && !shouted_alias && x + (int)strlen(alias) < r.x + r.w - 1) {
      tui_put_str(sf, r, x, y, alias, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
      x += (int)strlen(alias) + 2;
    }
    if (is_p25(&e->meta) && e->meta.source)
      snprintf(text, sizeof(text), "UNIT %lu", (unsigned long)e->meta.source);
    else
      snprintf(text, sizeof(text), "%s  %u Hz", is_p25(&e->meta) ? "P25" : "FM MONO",
               e->meta.rate);
    if (x + (int)strlen(text) < r.x + r.w - 1)
      tui_put_str(sf, r, x, y, text, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    y++;
    char dur[16], size[16];
    duration_text(dur, sizeof(dur), e->duration_ms);
    size_text(size, sizeof(size), e->bytes);
    LS_SNPRINTF(t_ls_calls_s_4f_mhz_s, text, sizeof(text), "%s  %.4f MHz  %s  %s", stamp, e->meta.hz / 1e6,
             dur, size);
    if ((int)strlen(text) > r.w - 3)
      snprintf(text, sizeof(text), "%s  %s", stamp, dur);
    tui_put_str(sf, r, clear_x(r, y, 1) + 2, y, text, LS_ATTR_DIM);
    y++;
  }
  if (audio > 0) {
    /* What is being heard, from the decoded audio itself. */
    tui_rect view = clear_of_hole(tui_rect_make(r.x + 1, y, r.w - 2, audio));
    ls_audio_view_draw(sf, view, 3, 0, 0, playing);
    y += audio;
  }
  /* Centred, so a tap's place on the bar is its place in the call. */
  progress_area = clear_of_hole(tui_rect_make(r.x + 1, y, r.w - 2, 2));
  ls_media_progress(sf, progress_area, pos, total);
  y += 2;
  const tui_rect at = ls_media_transport(sf, clear_of_hole(tui_rect_make(r.x, y, r.w, h + 4)), playing, h,
                                         row_count > 0, muted, button, NULL);
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  ls_volume_draw(&speaker, sf, at, TUI_CYAN);
#else
  (void)at;
#endif
}

/* ----------------------------------------------------------- the cards -- */

/* One recording, two rows: who and how long, then when and where. The
   colour down the left edge is the talkgroup's, the bar under the length is
   the call's length against the longest in view. Selected adds the third row
   the old detail box carried. */
static bool expand_selected;
static int card_height(int index) {
  return index == selected && expand_selected ? 4 : 3;
}
static void draw_card(tui_surface *sf, tui_rect clip, int y,
                      const call_entry_t *e, int index, uint32_t longest,
                      bool fresh) {
  const bool sel = index == selected, p25 = is_p25(&e->meta),
             tall = sel && expand_selected;
  const uint8_t hue = p25 ? ls_calls_tg_hue(e->meta.talkgroup) : TUI_GREEN;
  /* A card the camera hole crosses gives up that side, all its rows. */
  const tui_rect around =
      clear_of_hole(tui_rect_make(clip.x, y, clip.w, tall ? 3 : 2));
  clip = tui_rect_make(around.x, clip.y, around.w, clip.h);
  const int x0 = clip.x, w = clip.w;
  for (int k = 0; k < (tall ? 3 : 2); k++)
    tui_put_char(sf, clip, x0, y + k, LS_TUI_BLOCK_LEFT,
                 ls_ink_hue(TUI_ATTR(hue | (sel || fresh ? TUI_BRIGHT : 0), TUI_BLACK)));
  tui_rect line = tui_rect_make(x0 + 1, y, w - 1, 1);
  const uint8_t base = sel ? ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN)) : TUI_ATTR(TUI_WHITE, TUI_BLACK);
  tui_fill(sf, line, ' ', base);
  char name[32], dur[16], text[96];
  call_name(&e->meta, name, sizeof(name));
  duration_text(dur, sizeof(dur), e->duration_ms);
  int x = x0 + 2;
  if (index == playing_index) {
    tui_put_str(sf, line, x, y, ">", sel ? base : ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
    x += 2;
  }
  tui_put_str(sf, line, x, y, name, sel ? base : ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)));
  x += (int)strlen(name) + 2;
  const char *alias = p25 ? tg_alias(e->meta.talkgroup) : NULL;
  int right = x0 + w - (int)strlen(dur) - 1;
  if (alias) {
    tui_rect room = tui_rect_make(x, y, right - x - 1, 1);
    tui_put_str(sf, room, x, y, alias, sel ? base : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
  }
  tui_put_str(sf, line, right, y, dur,
              sel ? base : ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
  /* Second row: unit and clock on the left, the length bar on the right. */
  char stamp[16] = "--:--";
  struct tm tm;
  if (e->meta.time > 0 && local_tm((time_t)e->meta.time, &tm))
    strftime(stamp, sizeof(stamp), same_day(e->meta.time, time(NULL)) ? "%H:%M:%S" : "%m/%d %H:%M", &tm);
  if (p25)
    snprintf(text, sizeof(text), "%s  U%lu", stamp, (unsigned long)e->meta.source);
  else
    snprintf(text, sizeof(text), "%s  MONO", stamp);
  tui_put_str(sf, clip, x0 + 2, y + 1, text, LS_ATTR_DIM);
  int tags = x0 + w - 1;
  if (e->drops) {
    tags -= 3;
    tui_put_str(sf, clip, tags, y + 1, "GAP", ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)));
    tags--;
  }
  if (e->kept) {
    tags -= 4;
    tui_put_str(sf, clip, tags, y + 1, "KEEP", ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)));
    tags--;
  }
  /* Audio a key was applied to, never heard in the clear. */
  if (e->meta.descrambled) {
    tags -= 2;
    tui_put_str(sf, clip, tags, y + 1, "BP", ls_ink(LS_INK_ACCENT, TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK)));
    tags--;
  }
  if (fresh) {
    tags -= 3;
    tui_put_str(sf, clip, tags, y + 1, "NEW", ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)));
    tags--;
  }
  const int bx = x0 + 2 + (int)strlen(text) + 2, bw = tags - bx - 1;
  if (bw >= 6) {
    int fill = longest ? (int)((uint64_t)e->duration_ms * bw / longest) : 0;
    if (fill < 1)
      fill = 1;
    for (int i = 0; i < bw; i++)
      tui_put_char(sf, clip, bx + i, y + 1, i < fill ? '=' : '-',
                   i < fill ? ls_ink_hue(TUI_ATTR(hue | (sel ? TUI_BRIGHT : 0), TUI_BLACK))
                            : LS_ATTR_FAINT);
  }
  if (tall) {
    char full[40] = "time unknown";
    if (e->meta.time > 0 && local_tm((time_t)e->meta.time, &tm))
      strftime(full, sizeof(full), "%Y-%m-%d %H:%M:%S local", &tm);
    char size[16];
    size_text(size, sizeof(size), e->bytes);
    snprintf(text, sizeof(text), "%s  %.4f  %s  %s", full, e->meta.hz / 1e6, size,
             e->meta.gps ? "GPS" : "");
    tui_put_str(sf, clip, x0 + 2, y + 2, text, TUI_ATTR(TUI_CYAN, TUI_BLACK));
  }
}


/* Nothing on the card: the calls heard since the start all the same, from the
   talk log, with how long each was. There is no recording to play. */
static void draw_heard(tui_surface *sf, tui_rect r) {
  const uint32_t now = ls_talk_now();
  uint32_t longest = 1000;
  int n = 0;
  for (const ls_talk_t *t; (t = ls_talk_at(n)); n++)
    if (t->last_ms - t->start_ms > longest)
      longest = t->last_ms - t->start_ms;
  if (!n)
    return;
  char s[48];
  snprintf(s, sizeof(s), "HEARD, NOT RECORDED %d", n);
  rule(sf, r, r.y, s, TUI_YELLOW, false);
  for (int i = 0; i < n && i + 1 < r.h; i++) {
    const ls_talk_t *t = ls_talk_at(i);
    const int y = r.y + 1 + i;
    const uint8_t hue = ls_calls_tg_hue(t->tg);
    const uint32_t ago = (now - t->last_ms) / 1000u, len = t->last_ms - t->start_ms;
    snprintf(s, sizeof(s), ago < 100 ? "%2lus" : "%2lum", (unsigned long)(ago < 100 ? ago : ago / 60u));
    tui_put_str(sf, r, r.x + 1, y, s, LS_ATTR_DIM);
    snprintf(s, sizeof(s), "%lu", (unsigned long)t->tg);
    tui_put_str(sf, r, r.x + 6, y, s, ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    const char *alias = t->sys == LS_TALK_P25 ? tg_alias(t->tg) : NULL;
    if (t->unit) snprintf(s, sizeof(s), "%.12s < %lu", alias ? alias : "", (unsigned long)t->unit);
    else snprintf(s, sizeof(s), "%.12s", alias ? alias : "");
    tui_put_str(sf, r, r.x + 13, y, s, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    const int bx = r.x + 37, bw = r.x + r.w - 11 - bx;
    if (bw >= 4) {
      const int fill = 1 + (int)((uint64_t)len * (uint32_t)(bw - 1) / longest);
      for (int k = 0; k < fill && k < bw; k++)
        tui_put_char(sf, r, bx + k, y, t->flags & LS_TALK_ENC ? ':' : '=', ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)));
    }
    snprintf(s, sizeof(s), "%s%lu:%02lu", t->flags & LS_TALK_ENC ? "ENC " : "", (unsigned long)(len / 60000u), (unsigned long)(len / 1000u % 60u));
    tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(s), y, s, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
  }
}

static void draw_list(tui_surface *sf, tui_rect r) {
  list_area = r;
  card_shown = 0;
  const int64_t newest = archive_newest;
  uint32_t longest = 0;
  for (int i = 0; i < row_count; i++)
    if (rows[i].duration_ms > longest)
      longest = rows[i].duration_ms;
  if (newest_seen && newest > newest_seen)
    ls_fresh_bump(&arrival);
  if (newest > newest_seen)
    newest_seen = newest;
  const bool fresh = arrival.seeded && ls_fresh_level(&arrival, 8000) > 0;
  const uint8_t slide = arrival.seeded ? ls_fresh_level(&arrival, 450) : 0;
  char title[48];
  snprintf(title, sizeof(title), "RECENT %d/%d", row_count ? selected + 1 : 0, row_count);
  rule(sf, r, r.y, title, TUI_CYAN, false);
  if (r.w > 40) {
    char by[16];
    snprintf(by, sizeof(by), " %s ", sorts[order]);
    tui_put_str(sf, r, r.x + r.w - (int)strlen(by) - 2, r.y, by,
                TUI_ATTR(TUI_CYAN, TUI_BLACK));
  }
  tui_rect body = tui_rect_make(r.x, r.y + 1, r.w, r.h - 1);
  if (!row_count) {
    ls_safe_line(sf, body, body.y + 1,
                 filter ? "No matching calls" : "No calls recorded yet", LS_ATTR_DIM);
    ls_safe_line(sf, body, body.y + 2,
                 filter ? "Tap ALL to see every call"
                        : "Calls save here as they are heard",
                 LS_ATTR_FAINT);
    if (!filter && body.h >= 8)
      draw_heard(sf, tui_rect_make(body.x, body.y + 4, body.w, body.h - 4));
    visible = 1;
    return;
  }
  /* How many cards fit with the selection in view, then where to start. */
  int fit = 0, used = 0;
  while (fit < row_count && used + 3 <= body.h) {
    used += 3;
    fit++;
  }
  if (expand_selected && used + 1 > body.h && fit > 1)
    fit--; /* room for the selected card's third row */
  visible = fit < 1 ? 1 : fit;
  top = ls_media_top(selected, row_count, visible, top);
  /* More than fits: a rail down the right edge pages, with a thumb
     between its keys for where in the list this is. */
  if (row_count > visible && body.w >= 40 && body.h >= 8) {
    tui_rect rail = tui_rect_make(body.x + body.w - 8, body.y, 8, body.h);
    body.w -= 9;
    button(sf, NULL, PAGEUP, tui_rect_make(rail.x, rail.y, 8, 3), "^ UP", false,
           selected > 0);
    button(sf, NULL, PAGEDOWN, tui_rect_make(rail.x, rail.y + rail.h - 3, 8, 3),
           "v DN", false, selected + 1 < row_count);
    const int track = rail.h - 6, tx = rail.x + 3;
    if (track > 0) {
      int t0 = top * track / row_count,
          t1 = (top + visible) * track / row_count;
      if (t1 <= t0)
        t1 = t0 + 1;
      tui_rect hole;
      const bool has_hole = ls_tui_cutout(&hole);
      for (int i = 0; i < track; i++) {
        const bool on = i >= t0 && i < t1;
        if (has_hole && tui_rect_contains(hole, tx, rail.y + 3 + i))
          continue;
        /* One dot column: dotted where the list is, solid where the view is. */
        const int16_t cell = (int16_t)(0x2800 | (on ? 0x47 : 0x41));
        ls_braille_put(sf, rail, tx + 1, rail.y + 3 + i, cell,
                       on ? TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_FAINT);
      }
    }
  }
  const int shift = order == 0 && top == 0 && slide ? 3 * slide / 255 : 0;
  int y = body.y - shift;
  for (int i = top; i < row_count && y + 2 <= body.y + body.h; i++) {
    const int ch = card_height(i);
    draw_card(sf, body, y, &rows[i], i, longest,
              fresh && rows[i].meta.time == newest_seen && order == 0);
    if (card_shown < CARD_SLOTS && y >= body.y) {
      card_hit[card_shown] = tui_rect_make(body.x, y, body.w, ch - 1);
      card_index[card_shown++] = i;
    }
    y += ch;
  }
}

/* ---------------------------------------------------------------- draw -- */

/* One toolbar key at x on row y; answers the next free column. */
static int tool_key(tui_surface *sf, tui_rect clip, int x, int y, int id,
                    const char *label, bool on, bool can) {
  const ls_btn_t b = {label, NULL, 0, on, !can, false};
  const int kw = ls_key1_width(&b);
  if (x + kw > clip.x + clip.w)
    return x;
  ls_key1_draw(sf, clip, x, y, &b, focus == id);
  hits[id] = tui_rect_make(x, y, kw, 1);
  enabled[id] = can;
  return x + kw + 1;
}

/* A desk window (compact): one toolbar of the actions under the menu bar,
   the call on the left in a group box (the live card, or the recording with
   its transport), the busiest talkgroups in a well under it, and on the
   right the filters as tabs over the recordings in a white well. The card
   and archive figures go to the window's status bar. No BACK key: the
   window's own close, or Esc, leaves. */
static void draw_compact(tui_surface *sf, tui_rect area) {
  call_archive_storage_t card;
  call_archive_storage(&card);
  char stats[160];
  snprintf(stats, sizeof(stats), "%d calls, %.1f MB, %s. %s", call_archive_count(),
           card.archive / 1e6, card.paused ? "paused" : "ready",
           note[0] ? note : !card.valid ? "No card: not recording" : "");
  if (card.valid && !note[0])
    snprintf(stats + strlen(stats), sizeof(stats) - strlen(stats), "Card %.2f GB free%s",
             card.free / 1e9, card.paused ? " (space guard)" : "");
  ls_tui_status_set(stats, NULL);

  tui_fill(sf, area, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
  const call_entry_t *shown = row_count ? &rows[selected] : NULL;
  if (replay && playing_index >= 0)
    shown = &rows[playing_index];

  /* The toolbar. */
  const tui_rect bar = tui_rect_make(area.x, area.y, area.w, 1);
  int x = area.x;
  x = tool_key(sf, bar, x, area.y, STOP, "STOP", false, replay);
  x = tool_key(sf, bar, x, area.y, KEEP, row_count && rows[selected].kept ? "UNKEEP" : "KEEP",
               false, row_count > 0);
  x = tool_key(sf, bar, x, area.y, DELETE, "DELETE", false, row_count > 0);
  x = tool_key(sf, bar, x, area.y, FILES, "FILES", false, row_count > 0);
  x = tool_key(sf, bar, x, area.y, OPTIONS, "OPTIONS", false, true);
  char sort[24];
  snprintf(sort, sizeof(sort), "SORT %s", sorts[order]);
  tool_key(sf, bar, x + 1, area.y, SORT, sort, false, true);

  const tui_rect body = tui_rect_make(area.x, area.y + 1, area.w, area.h - 1);
  if (body.h < 6)
    return;
  int lw = body.w * 46 / 100;
  if (lw < 34)
    lw = 34;
  if (lw > 60)
    lw = 60;
  const bool wide = body.w - lw >= 30;
  if (!wide)
    lw = body.w;
  const tui_rect stage = tui_rect_make(body.x, body.y, lw, body.h);
  const tui_rect side = wide ? tui_rect_make(body.x + lw + 1, body.y, body.w - lw - 1, body.h)
                             : tui_rect_make(body.x, body.y + body.h, body.w, 0);

  /* Left: the call. */
  bool live_stage = live && live->card_draw && !replay;
  const int live_card = live_stage && live->card_rows ? live->card_rows(stage.w) : 0;
  if (live_card <= 0)
    live_stage = false;
  expand_selected = live_stage;
  int y = stage.y;
  if (live_stage) {
    live->card_draw(sf, tui_rect_make(stage.x, y, stage.w, live_card));
    y += live_card;
    ls_calls_live_key_t lk[2];
    int n = live->keys ? live->keys(lk) : 0;
    if (n > 2)
      n = 2;
    int kx = stage.x + 1;
    for (int i = 0; i < n; i++)
      kx = tool_key(sf, tui_rect_make(stage.x, y, stage.w, 1), kx, y, LIVE0 + i, lk[i].label,
                    lk[i].on, lk[i].can);
    tool_key(sf, tui_rect_make(stage.x, y, stage.w, 1), kx, y, PLAY, "PLAY", false, row_count > 0);
    y += 2;
  } else {
    bool big = true;
    int audio = 0;
    int stage_h = stage_rows(true, 0, 1) + 1;
    if (stage_h > stage.h) {
      big = false;
      stage_h = stage_rows(false, 0, 1) + 1;
    }
    if (replay) {
      audio = stage.h - stage_h - 6;
      if (audio > 10)
        audio = 10;
      if (audio < 4)
        audio = 0;
      stage_h += audio;
    }
    if (stage_h > stage.h)
      stage_h = stage.h;
    ls_dui_group(sf, tui_rect_make(stage.x, y, stage.w, stage_h), NULL);
    draw_stage(sf, tui_rect_make(stage.x + 1, y, stage.w - 2, stage_h - 1), replay, shown, big,
               audio, 1);
    y += stage_h;
  }
  /* The busiest talkgroups, in a well under the call. */
  if (live && live->strip_draw && live->strip_rows && !replay && wide) {
    const int room = stage.y + stage.h - y;
    const int rows = room >= 5 ? live->strip_rows(stage.w - 2, room - 2, false) : 0;
    if (rows > 0) {
      /* Its title row lands on the well's top edge, as the list's does. */
      const tui_rect in = ls_dui_well(sf, tui_rect_make(stage.x, y, stage.w, room), NULL);
      strip_area = tui_rect_make(in.x, in.y - 1, in.w, in.h + 1);
      live->strip_draw(sf, strip_area);
    }
  }

  /* Right: the filters as tabs, the recordings in a well on the page. */
  if (side.h < 6 || side.w < 24)
    return;
  char tg_label[16];
  if (filter_tg)
    snprintf(tg_label, sizeof(tg_label), "TG %lu", (unsigned long)filter_tg);
  else
    snprintf(tg_label, sizeof(tg_label), "TG");
  const char *const names[5] = {"ALL", "P25", "FM", "TODAY", tg_label};
  int16_t tx[5], tw[5];
  const tui_rect page = ls_dui_tabs(sf, side, names, 5, filter, tx, tw);
  for (int i = 0; i < 5; i++)
    if (tx[i] >= 0) {
      hits[ALL + i] = tui_rect_make(tx[i], side.y, tw[i], 2);
      enabled[ALL + i] = i < 4 || filter_tg || (row_count && rows[selected].meta.talkgroup);
    }
  const tui_rect well = tui_rect_make(page.x, page.y, page.w, page.h);
  if (well.h < 4)
    return;
  ls_dui_well(sf, well, NULL);
  draw_list(sf, tui_rect_make(well.x + 1, well.y, well.w - 2, well.h - 1));
}

/* The square glass: every recording two rows under a finger, and a tap plays
   one on a page of its own. */
#ifdef ESP_PLATFORM
static EXT_RAM_BSS_ATTR ls_sq_list_t sq;
#else
static ls_sq_list_t sq;
#endif
static tui_rect sq_bar[2];
static ls_sq_key_t sq_keys[2][3];
static int rec_opt(void) { return return_receiver && !strcmp(return_receiver, "P25") ? CALL_OPT_P25 : CALL_OPT_FM; }
static const char *const kinds[5] = {"ALL", "P25", "FM", "TODAY", "TG"};

static void sq_row(int i, ls_sq_row_t *w) {
  const call_entry_t *e = &rows[i];
  char when[24], dur[16], name[24];
  const char *alias = tg_alias(e->meta.talkgroup);
  ls_sq_when(when, sizeof(when), (time_t)e->meta.time);
  duration_text(dur, sizeof(dur), e->duration_ms);
  call_name(&e->meta, name, sizeof(name));
  snprintf(w->name, sizeof(w->name), "%.23s", alias ? alias : name);
  snprintf(w->right, sizeof(w->right), "%s", when);
  int k = snprintf(w->line, sizeof(w->line), "%-7s%s", dur, alias ? name : "");
  if (alias) k += snprintf(w->line + k, sizeof(w->line) - k, "  ");
  if (e->meta.source) k += snprintf(w->line + k, sizeof(w->line) - k, "unit %lu", (unsigned long)e->meta.source);
  else k += snprintf(w->line + k, sizeof(w->line) - k, "%.3f MHz", e->meta.hz / 1e6);
  if (e->kept) snprintf(w->line + k, sizeof(w->line) - k, "  kept");
  w->hue = is_p25(&e->meta) ? ls_calls_tg_hue(e->meta.talkgroup) : TUI_GREEN;
  w->kind = "";
  w->km = -1;
}

static void sq_call(tui_surface *sf, tui_rect a) {
  static char at[16], only[16];
  const call_entry_t *e = &rows[replay && playing_index >= 0 ? playing_index : selected];
  const int index = (int)(e - rows);
  char t[96], name[32], dur[16], size[16];
  const uint8_t hue = is_p25(&e->meta) ? ls_calls_tg_hue(e->meta.talkgroup) : TUI_GREEN;
  const uint8_t ink = TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK), white = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
  bool playing = false;
  uint32_t pos = 0, total = e->duration_ms;
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (replay) {
    playing = ls_music_state() == LS_MUSIC_PLAYING;
    pos = ls_music_position_ms();
    if (ls_music_duration_ms()) total = ls_music_duration_ms();
  }
#endif
  call_name(&e->meta, name, sizeof(name));
  const char *alias = tg_alias(e->meta.talkgroup);
  tui_hline(sf, a, a.x, a.y, a.w, '=', TUI_ATTR(hue, TUI_BLACK));
  snprintf(t, sizeof(t), alias ? " %s  %.24s " : " %s%s ", name, alias ? alias : "");
  tui_put_str(sf, a, a.x + 1, a.y, t, ink);
  if (e->kept) tui_put_str(sf, a, a.x + a.w - 7, a.y, " KEPT ", white);

  /* Who and when beside how long, then the sound itself. */
  int y = a.y + 1;
  if (e->meta.source) snprintf(t, sizeof(t), "unit %lu", (unsigned long)e->meta.source);
  else snprintf(t, sizeof(t), "FM");
  tui_put_str(sf, a, a.x + 1, y, t, white);
  ls_sq_when(t, sizeof(t), (time_t)e->meta.time);
  tui_put_str(sf, a, a.x + a.w - 1 - (int)strlen(t), y++, t, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
  duration_text(dur, sizeof(dur), e->duration_ms);
  size_text(size, sizeof(size), e->bytes);
  snprintf(t, sizeof(t), "%.4f MHz", e->meta.hz / 1e6);
  tui_put_str(sf, a, a.x + 1, y, t, TUI_ATTR(TUI_GREEN, TUI_BLACK));
  snprintf(t, sizeof(t), "%s  %s", dur, size);
  tui_put_str(sf, a, a.x + a.w - 1 - (int)strlen(t), y++, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));

  const int bottom = a.y + a.h;
  sq_bar[1] = tui_rect_make(a.x, bottom - LS_SQ_KEY_H, a.w, LS_SQ_KEY_H);
  sq_bar[0] = tui_rect_make(a.x, bottom - 2 * LS_SQ_KEY_H, a.w, LS_SQ_KEY_H);
  progress_area = tui_rect_make(a.x + 1, sq_bar[0].y - 2, a.w - 2, 2);
  tui_rect view = tui_rect_make(a.x + 1, y, a.w - 2, progress_area.y - y);
  if (note[0]) {
    tui_put_str(sf, view, view.x, view.y + view.h - 1, note, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    view.h--;
  }
  if (replay && view.h >= 4) ls_audio_view_draw(sf, view, 3, 0, 0, playing);
  /* Not playing: the calls round this one in time, the open one marked. */
  else if (row_count > 1 && view.h >= 4) {
    uint32_t longest = 1;
    for (int i = 0; i < row_count; i++) if (rows[i].duration_ms > longest) longest = rows[i].duration_ms;
    int first = index - view.w / 4;
    if (first > row_count - view.w / 2) first = row_count - view.w / 2;
    if (first < 0) first = 0;
    for (int i = first; i < row_count && i - first < view.w / 2; i++) {
      const uint8_t h = is_p25(&rows[i].meta) ? ls_calls_tg_hue(rows[i].meta.talkgroup) : TUI_GREEN;
      const int up = 1 + (int)((uint64_t)rows[i].duration_ms * (view.h * 4 - 6) / longest);
      for (int r = 0; r < view.h - 1; r++) {
        const int k = up - 4 * r;
        if (k <= 0) break;
        ls_braille_put(sf, view, view.x + 2 * (i - first), view.y + view.h - 2 - r,
                       (int16_t)(0x2800 | ls_braille_column(k > 4 ? 4 : (unsigned)k, 0) | ls_braille_column(k > 4 ? 4 : (unsigned)k, 1)),
                       TUI_ATTR(i == index ? h | TUI_BRIGHT : h & 7, TUI_BLACK));
      }
      if (i == index) tui_put_char(sf, view, view.x + 2 * (i - first), view.y + view.h - 1, '^', white);
    }
  }
  ls_media_progress(sf, progress_area, pos, total);

  snprintf(at, sizeof(at), "%d of %d", index + 1, row_count);
  if (e->meta.talkgroup) snprintf(only, sizeof(only), "TG %lu", (unsigned long)e->meta.talkgroup);
  else snprintf(only, sizeof(only), "FM");
  const ls_sq_key_t k[2][3] = {
      {{"NEWER", TUI_CYAN, false, PREV, index > 0 ? "<" : "newest"},
       {playing ? "PAUSE" : "PLAY", TUI_GREEN, playing, PLAY, playing ? "playing" : replay ? "paused" : dur},
       {"OLDER", TUI_CYAN, false, NEXT, index + 1 < row_count ? ">" : "oldest"}},
      {{e->kept ? "UNKEEP" : "KEEP", TUI_YELLOW, e->kept, KEEP, e->kept ? "kept" : "not kept"},
       {"ALL", TUI_GREEN, false, BACK, at},
       {"ONLY", hue & 7, filter == 4 || filter == 2, TG, only}}};
  memcpy(sq_keys[0], k[0], sizeof(k[0]));
  memcpy(sq_keys[1], k[1], sizeof(k[1]));
  static char len[16];
  snprintf(len, sizeof(len), "%s", dur);
  if (!replay) sq_keys[0][1].now = len;
  ls_sq_keys_draw(sf, sq_bar[0], sq_keys[0], 3);
  ls_sq_keys_draw(sf, sq_bar[1], sq_keys[1], 3);
}

static void draw_square(tui_surface *sf, tui_rect a) {
  char title[24], state[40];
  static char show[16], sheet_sort[12];
  if (filter == 4) snprintf(show, sizeof(show), "TG %lu", (unsigned long)filter_tg);
  else snprintf(show, sizeof(show), "%s", kinds[filter]);
  snprintf(sheet_sort, sizeof(sheet_sort), "%s", sorts[order]);
  const ls_btn_t sheet[5] = {{.label = "SHOW", .value = show, .key = 'v', .on = filter != 0},
                             {.label = "SORT", .value = sheet_sort, .key = 't'},
                             {.label = "DELETE", .value = "THIS", .key = 'd', .dim = !row_count},
                             {.label = "FILES", .value = "CARD", .key = 'f', .dim = !row_count},
                             {.label = "OPTIONS", .value = "CALLS", .key = 'o'}};
  ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y + a.h, a.w, 0), sheet, 5, -1);
  if (sq_page && row_count) { sq_call(sf, a); return; }
  sq_page = false;
  call_archive_storage_t card;
  call_archive_storage(&card);
  sq_bar[0] = tui_rect_make(0, -1, 0, 0);
  sq_bar[1] = tui_rect_make(a.x, a.y + a.h - LS_SQ_KEY_H, a.w, LS_SQ_KEY_H);
  const bool rec = call_archive_option(rec_opt()) != 0;
  /* Lit only while a call would really be kept. */
  sq_keys[1][0] = (ls_sq_key_t){"RECORD", TUI_RED, rec && card.valid && !card.paused, ACTIONS,
                                !rec ? "off" : !card.valid ? "no card" : card.paused ? "card full" : "on"};
  sq_keys[1][1] = (ls_sq_key_t){"LIVE", TUI_GREEN, false, BACK, return_receiver ? return_receiver : "back"};
  ls_sq_keys_draw(sf, sq_bar[1], sq_keys[1], 2);
  snprintf(title, sizeof(title), "%d %s%s%s", row_count, filter ? show : "", filter ? " " : "", row_count == 1 ? "call" : "calls");
  if (note[0]) snprintf(state, sizeof(state), "%.28s", note);
  else if (!rec) snprintf(state, sizeof(state), "not recording");
  else if (!card.valid) snprintf(state, sizeof(state), "NO CARD, NOT RECORDING");
  else if (card.paused) snprintf(state, sizeof(state), "CARD FULL, NOT RECORDING");
  else snprintf(state, sizeof(state), "%.1f GB free", card.free / 1e9);
  a.h -= LS_SQ_KEY_H;
  /* No recording to show: who is talking first, and under it who has been. */
  const bool talk = !row_count && live && live->card_draw && live->card_rows;
  if (talk) {
    int h = live->card_rows(a.w);
    if (h > a.h - 1) h = a.h - 1;
    if (h > 0) live->card_draw(sf, tui_rect_make(a.x, a.y, a.w, h));
    a.y += h; a.h -= h;
  }
  ls_sq_list_draw(&sq, sf, a, talk ? filter ? "none like that" : "none recorded" : title, state, live ? live->hue & 7 : TUI_CYAN, row_count, sq_row,
                  talk ? "" : filter ? "none like that" : "none yet");
  if (talk) {
    a.y++; a.h--;
    const int most = live->strip_draw && live->strip_rows && a.h > 3 ? live->strip_rows(a.w, a.h, true) : 0;
    if (most > 0) live->strip_draw(sf, tui_rect_make(a.x, a.y, a.w, most));
  }
}

static bool square_touch(int col, int row) {
  for (int b = 0; b < 2; b++) {
    const int id = b == 0 && !sq_page ? -1 : ls_sq_keys_hit(sq_bar[b], sq_keys[b], sq_page ? 3 : 2, col, row);
    if (id < 0) continue;
    if (sq_page && id == BACK) {
      stop(true);
      sq_page = false;
    } else if (sq_page && id == TG) {
      /* Only calls like this one, or all of them again. */
      const bool all = filter == 4 || filter == 2;
      filter = all ? 0 : rows[selected].meta.talkgroup ? 4 : 2;
      filter_tg = rows[selected].meta.talkgroup;
      load_rows();
    } else if (sq_page && !replay && (id == PREV || id == NEXT)) {
      const int to = selected + (id == PREV ? -1 : 1);
      if (to >= 0 && to < row_count) selected = to;
    } else if (id == ACTIONS) call_archive_set_option(rec_opt(), !call_archive_option(rec_opt()));
    else action(id);
    return true;
  }
  if (sq_page) {
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
    if (replay && tui_rect_contains(tui_rect_make(progress_area.x, progress_area.y - 1, progress_area.w, 3), col, row) &&
        col >= progress_area.x + 2 && col < progress_area.x + progress_area.w - 2 &&
        ls_music_seek_ms((uint32_t)((uint64_t)(col - progress_area.x - 2) * ls_music_duration_ms() / (progress_area.w - 4))))
      ls_audio_view_reset();
#endif
    return true;
  }
  const int i = ls_sq_list_hit(&sq, col, row);
  if (i >= 0) {
    selected = i;
    sq_page = true;
    play_selected();
  }
  return true;
}

bool ls_calls_swipe(int dx) {
  if (!ls_tui_is_square() || !dx) return false;
  if (sq_page) {
    if (replay) action(dx < 0 ? NEXT : PREV);
    else if (dx < 0 ? selected + 1 < row_count : selected > 0) selected += dx < 0 ? 1 : -1;
    return true;
  }
  filter = filter == 4 ? 0 : (filter + (dx < 0 ? 1 : 3)) % 4;
  sq.top = 0;
  load_rows();
  return true;
}

void ls_calls_draw(tui_surface *sf, tui_rect area) {
  memset(hits, 0, sizeof(hits));
  memset(enabled, 0, sizeof(enabled));
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  ls_level_hide(&speaker);
#endif
  strip_area = tui_rect_make(0, -1, 0, 0);
  list_area = progress_area = tui_rect_make(0, -1, 0, 0);
  load_rows();
  play_wanted();
  if (ls_tui_is_square()) {
    draw_square(sf, area);
    return;
  }
  if (ls_tui_compact()) {
    draw_compact(sf, area);
    return;
  }
  const bool wide = area.w > area.h * 2;
  const char *title = live && live->title ? live->title : "CALLS";
  const uint8_t hue = live ? live->hue : TUI_CYAN;
  draw_header(sf, tui_rect_make(area.x, area.y, area.w, 2), title, hue);
  tui_rect body = tui_rect_make(area.x, area.y + 2, area.w, area.h - 2);
  const call_entry_t *sel = row_count ? &rows[selected] : NULL;
  /* The replayed call, pinned: the list may move under it. */
  const call_entry_t *shown = sel;
  if (replay && playing_index >= 0)
    shown = &rows[playing_index];

  /* Left (or top): what this screen is about now. Right (or below): the
     filters, the recordings and the actions on them. */
  tui_rect stage, side;
  if (wide) {
    int lw = area.w * 46 / 100;
    if (lw < 30)
      lw = 30;
    if (lw > 60)
      lw = 60;
    stage = tui_rect_make(body.x, body.y, lw, body.h);
    side = tui_rect_make(body.x + lw + 1, body.y, body.w - lw - 1, body.h);
  } else {
    stage = side = body;
  }

  /* The actions under everything on the side. */
  calls_key_t act[6] = {
      {STOP, "STOP", false, replay},
      {KEEP, row_count && rows[selected].kept ? "UNKEEP" : "KEEP", false, row_count > 0},
      {DELETE, "DELETE", false, row_count > 0},
      {FILES, "FILES", false, row_count > 0},
      {OPTIONS, "OPTIONS", false, true},
      {BACK, "BACK", false, true},
  };
  const int act_h = key_rows_needed(side.w, act, 6);
  /* Filters, sort and paging: one row where they fit, else two. */
  char tg_label[16];
  if (filter_tg)
    snprintf(tg_label, sizeof(tg_label), "TG %lu", (unsigned long)filter_tg);
  else
    snprintf(tg_label, sizeof(tg_label), "TG");
  calls_key_t chip[6] = {
      {ALL, "ALL", filter == 0, true},
      {P25, "P25", filter == 1, true},
      {FM, "FM", filter == 2, true},
      {TODAY, "TODAY", filter == 3, true},
      {TG, tg_label, filter == 4,
       filter_tg || (row_count && rows[selected].meta.talkgroup)},
      {SORT, sorts[order], false, true},
  };
  const int chips_h = key_rows_needed(side.w, chip, 6);

  const int h = 3;
  bool live_stage = live && live->card_draw && !replay;
  int live_card = live_stage && live->card_rows ? live->card_rows(stage.w) : 0;
  if (live_card <= 0)
    live_stage = false;
  /* With a live card on stage, the selected recording's detail moves into
     its card in the list. */
  expand_selected = live_stage;
  int stage_h, strip_h = 0, audio = 0;
  bool big = true;
  if (live_stage) {
    stage_h = live_card + 3;
  } else {
    /* What the side must keep below the stage in portrait: the chips, a
       few cards and the actions. */
    const int room = wide ? stage.h : stage.h - act_h - chips_h - 10;
    stage_h = stage_rows(true, 0, h);
    if (stage_h > room) {
      big = false;
      stage_h = stage_rows(false, 0, h);
    }
    if (replay) {
      audio = room - stage_h - (wide ? 0 : 8);
      if (audio > 10)
        audio = 10;
      if (audio < 4)
        audio = 0;
      stage_h += audio;
    }
  }
  if (wide && stage_h > stage.h)
    stage_h = stage.h;

  /* Draw the stage. */
  tui_rect st = tui_rect_make(stage.x, stage.y, stage.w, stage_h);
  if (live_stage) {
    live->card_draw(sf, tui_rect_make(st.x, st.y, st.w, live_card));
    ls_calls_live_key_t lk[2];
    int n = live->keys ? live->keys(lk) : 0;
    if (n > 2)
      n = 2;
    calls_key_t k[3];
    int m = 0;
    for (int i = 0; i < n; i++)
      k[m++] = (calls_key_t){LIVE0 + i, lk[i].label, lk[i].on, lk[i].can};
    k[m++] = (calls_key_t){PLAY, "PLAY", false, row_count > 0};
    key_row(sf, tui_rect_make(st.x, st.y + live_card, st.w, 3), k, m);
  } else {
    draw_stage(sf, st, replay, shown, big, audio, h);
  }

  /* The talkgroup strip: under the stage, in whatever the stage left. */
  int y = st.y + st.h;
  if (wide) {
    if (live && live->strip_draw && live->strip_rows && !replay) {
      strip_h = live->strip_rows(stage.w, stage.y + stage.h - y, true);
      if (strip_h > 0) {
        strip_area = tui_rect_make(stage.x, y, stage.w, strip_h);
        live->strip_draw(sf, strip_area);
      }
    }
  }

  /* The side: chips, list, actions. */
  int sy = wide ? side.y : y;
  const int bottom = side.y + side.h;
  key_row(sf, tui_rect_make(side.x, bottom - act_h, side.w, act_h), act, 6);
  int list_h = bottom - act_h - sy - chips_h;
  if (!wide && live && live->strip_draw && live->strip_rows && !replay) {
    /* Nothing recorded: the talkgroups have the page, over the calls heard. */
    const bool bare = !row_count && !filter;
    int most = list_h - (bare && !ls_talk_at(0) ? 4 : 10);
    if (most > 0) {
      strip_h = live->strip_rows(side.w, most, bare);
      if (strip_h > 0) {
        strip_area = tui_rect_make(side.x, sy, side.w, strip_h);
        live->strip_draw(sf, strip_area);
        sy += strip_h;
        list_h -= strip_h;
      }
    }
  }
  key_row(sf, tui_rect_make(side.x, sy, side.w, chips_h), chip, 6);
  sy += chips_h;
  if (list_h >= 3)
    draw_list(sf, tui_rect_make(side.x, sy, side.w, list_h));
}

static void seek(int delta) {
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (!replay)
    return;
  int64_t target = (int64_t)ls_music_position_ms() + delta;
  uint32_t total = ls_music_duration_ms();
  if (target < 0)
    target = 0;
  if (target > total)
    target = total;
  if (!ls_music_seek_ms((uint32_t)target))
    LS_SNPUTS(t_ls_calls_seek_unavailable_decoder_busy, note, sizeof(note), "Seek unavailable / decoder busy");
  else
    ls_audio_view_reset();
#else
  (void)delta;
#endif
}
bool ls_calls_key(ls_tk_t key, char ch) {
  if (key >= LS_TK_F1)
    return false;
  if (key == LS_TK_ESC || key == LS_TK_BACKSPACE) {
    if (ls_tui_is_square() && sq_page) {
      stop(true);
      sq_page = false;
      return true;
    }
    action(BACK);
    return true;
  }
  if (key == LS_TK_TAB) {
    for (int i = 0; i < ACTIONS; i++) {
      focus = (focus + 1) % ACTIONS;
      if (enabled[focus])
        break;
    }
    return true;
  }
  if (key == LS_TK_UP || key == LS_TK_DOWN) {
    focus = -1;
    if (key == LS_TK_UP && selected > 0)
      --selected;
    if (key == LS_TK_DOWN && selected + 1 < row_count)
      ++selected;
    return true;
  }
  if (key == LS_TK_LEFT || key == LS_TK_RIGHT) {
    action(key == LS_TK_LEFT ? PREV : NEXT);
    return true;
  }
  if (key == LS_TK_ENTER) {
    if (focus >= 0)
      action(focus);
    else
      play_selected();
    return true;
  }
  if (key != LS_TK_CHAR)
    return false;
  switch (tolower((unsigned char)ch)) {
  case 'p':
  case ' ':
    action(PLAY);
    break;
  case 'n':
    action(NEXT);
    break;
  case ',':
    action(PREV);
    break;
  case 'v':
    ls_calls_swipe(-1);
    break;
  case 's':
    action(STOP);
    break;
  case 'd':
    action(DELETE);
    break;
  case 'o':
    action(OPTIONS);
    break;
  case 'b':
    action(BACK);
    break;
  case 'k':
    action(KEEP);
    break;
  case 'f':
    action(FILES);
    break;
  case 't':
    action(SORT);
    break;
  case 'u':
    action(PAGEUP);
    break;
  case 'j':
    action(PAGEDOWN);
    break;
  case '1':
  case '2':
  case '3':
  case '4':
  case '5':
    action(ALL + ch - '1');
    break;
  case '-':
  case '<':
    action(QUIETER);
    break;
  case '+':
  case '=':
  case '>':
    action(LOUDER);
    break;
  case 'm':
    action(MUTE);
    break;
  case '[':
    seek(-5000);
    break;
  case ']':
    seek(5000);
    break;
  case 'r':
    call_archive_refresh();
    break;
  case 'h':
    action(LIVE0);
    break;
  case 'l':
    action(LIVE1);
    break;
  default:
    return false;
  }
  return true;
}
bool ls_calls_touch(int col, int row) {
  if (ls_tui_is_square()) {
    if (row < LS_DECK_ROW) return square_touch(col, row);
    static const int SHEET[5] = {ALL, SORT, DELETE, FILES, OPTIONS};
    const int k = ls_btn_hit(col, row);
    if (k < 0 || k > 4) return false;
    if (k) action(SHEET[k]);
    else { sq_page = false; ls_calls_swipe(-1); }
    return true;
  }
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (ls_volume_touch(&speaker, col, row)) return true;
#endif
  for (int i = 0; i < ACTIONS; i++)
    if (enabled[i] && tui_rect_contains(hits[i], col, row)) {
      action(i);
      return true;
    }
  if (live && live->strip_hit && tui_rect_contains(strip_area, col, row)) {
    const uint32_t tg = live->strip_hit(col, row);
    if (tg)
      ls_calls_show_talkgroup(tg == filter_tg && filter == 4 ? 0 : tg);
    return true;
  }
  for (int k = 0; k < card_shown; k++)
    if (tui_rect_contains(card_hit[k], col, row)) {
      const int i = card_index[k];
      if (i == selected)
        play_selected();
      else
        selected = i;
      focus = -1;
      return true;
    }
#if defined(ESP_PLATFORM) || defined(LS_CALLS_HOST_AUDIO)
  if (replay && (row == progress_area.y || row == progress_area.y + 1) &&
      col >= progress_area.x + 2 &&
      col < progress_area.x + progress_area.w - 2) {
    uint32_t target = (uint64_t)(col - progress_area.x - 2) *
                      ls_music_duration_ms() / (progress_area.w - 4);
    if (ls_music_seek_ms(target))
      ls_audio_view_reset();
  }
#endif
  return true;
}
