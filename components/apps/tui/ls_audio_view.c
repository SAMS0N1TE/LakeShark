#include "ls_audio_view.h"
#include "ls_deskui.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_music_backend.h"
#include "ls_pixel_wf.h"
#include "ls_spectro.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_textpack.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
enum { VIEW_LEVEL, VIEW_BANDS, VIEW_SCAN, VIEW_WATERFALL };
static int view, palette, span_step;
#define PALETTES 5
static const uint8_t RAMP[PALETTES][16] = {
    {TUI_BLACK, TUI_BLUE, TUI_BLUE | TUI_BRIGHT, TUI_CYAN,
     TUI_CYAN | TUI_BRIGHT, TUI_GREEN, TUI_GREEN | TUI_BRIGHT, TUI_YELLOW,
     TUI_YELLOW | TUI_BRIGHT, TUI_RED, TUI_RED | TUI_BRIGHT, TUI_MAGENTA,
     TUI_MAGENTA | TUI_BRIGHT, TUI_WHITE, TUI_WHITE | TUI_BRIGHT,
     TUI_WHITE | TUI_BRIGHT},
    {TUI_BLACK, TUI_RED, TUI_RED, TUI_RED | TUI_BRIGHT, TUI_RED | TUI_BRIGHT,
     TUI_MAGENTA, TUI_MAGENTA | TUI_BRIGHT, TUI_YELLOW, TUI_YELLOW,
     TUI_YELLOW | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT, TUI_WHITE, TUI_WHITE,
     TUI_WHITE | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT},
    {TUI_BLACK, TUI_MAGENTA, TUI_MAGENTA, TUI_MAGENTA | TUI_BRIGHT,
     TUI_MAGENTA | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT,
     TUI_CYAN, TUI_CYAN | TUI_BRIGHT, TUI_CYAN | TUI_BRIGHT,
     TUI_GREEN | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT,
     TUI_WHITE, TUI_WHITE | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT},
    {TUI_BLACK, TUI_BLUE, TUI_BLUE, TUI_BLUE | TUI_BRIGHT,
     TUI_BLUE | TUI_BRIGHT, TUI_CYAN, TUI_CYAN, TUI_CYAN | TUI_BRIGHT,
     TUI_CYAN | TUI_BRIGHT, TUI_WHITE, TUI_WHITE, TUI_WHITE,
     TUI_WHITE | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT, TUI_WHITE | TUI_BRIGHT,
     TUI_WHITE | TUI_BRIGHT},
    {TUI_BLACK, TUI_GREEN, TUI_GREEN, TUI_GREEN, TUI_GREEN, TUI_GREEN,
     TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT,
     TUI_GREEN | TUI_BRIGHT, TUI_GREEN | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT,
     TUI_YELLOW | TUI_BRIGHT, TUI_WHITE, TUI_WHITE | TUI_BRIGHT,
     TUI_WHITE | TUI_BRIGHT}};
static uint8_t ramp(int level) {
  return RAMP[palette][level < 0 ? 0 : level > 15 ? 15 : level];
}

/* The scan keeps its history in PSRAM while the app is open; internal RAM
   is too scarce for it. The waterfall's much larger buffers are below. */
#define SCAN_MAX 128
#define SCAN_TOP_DB (-12.0f)
#define SCAN_FLOOR_DB (-84.0f)
typedef struct {
  float scan[SCAN_MAX], scan_cap[SCAN_MAX], now[SCAN_MAX];
  int64_t scan_until[SCAN_MAX];
  int scan_n;
} vis_t;
static vis_t *vis;
static unsigned source_epoch;
static void *vis_alloc(void) {
#ifdef ESP_PLATFORM
  return heap_caps_calloc(1, sizeof(vis_t),
                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  return calloc(1, sizeof(vis_t));
#endif
}
static void vis_free(void) {
#ifdef ESP_PLATFORM
  heap_caps_free(vis);
#else
  free(vis);
#endif
  vis = NULL;
}
static const uint8_t white = TUI_ATTR(TUI_WHITE, TUI_BLACK),
                     cyan = TUI_ATTR(TUI_CYAN, TUI_BLACK),
                     ghost = TUI_ATTR(LS_FAINT_FG, TUI_BLACK);

/* Meter segments light at these output levels, dBFS after the volume.
   Sixty dB deep, because the volume takes up to fifty of them: at a usual
   listening setting a loud track reads in the -40s and -30s, and full
   volume still has the fine steps near the top. */
#define SEGS 20
static const float SEG[SEGS] = {-60, -54, -48, -44, -40, -36, -32,
                                -28, -24, -20, -17, -14, -12, -10,
                                -8,  -6,  -4,  -3,  -2,  0};
static const char *const SEG_NAME[SEGS] = {
    "-60", "-54", "-48", "-44", "-40", "-36", "-32", "-28", "-24", "-20",
    "-17", "-14", "-12", "-10", "-8",  "-6",  "-4",  "-3",  "-2",  "0"};
/* ISO 2/3-octave centres, 63 Hz to 16 kHz. */
#define BANDS 13
#define LO_HZ 63.0f
#define HI_HZ 16000.0f
static const char *const BAND_NAME[BANDS] = {
    "63",   "100",  "160", "250",  "400", "630", "1k",
    "1.6k", "2.5k", "4k",  "6.3k", "10k", "16k"};
#define FLOOR_DB (-60.0f)
#define METER_FALL_DB_S 24.0f
#define BAND_FALL_DB_S 36.0f
#define CAP_FALL_DB_S 18.0f
#define HOLD_US 1500000
#define CAP_US 800000
#define OVER_US 2000000
/* meter_db and hold_db are the output, what the bars and PEAK HOLD show;
   source_db is the decoded file before the volume, for the small marker. */
EXT_RAM_BSS_ATTR static float meter_db[2], hold_db[2], source_db[2],
    source_hold[2], band_db[BANDS], cap_db[BANDS];
EXT_RAM_BSS_ATTR static int64_t hold_until[2], over_until[2], source_until[2],
    cap_until[BANDS];
static int64_t last_us;
static int usable_bands = BANDS;
static void reset_levels(void) {
  for (int ch = 0; ch < 2; ch++)
    meter_db[ch] = hold_db[ch] = source_db[ch] = source_hold[ch] = FLOOR_DB - 1,
    over_until[ch] = 0;
  for (int b = 0; b < BANDS; b++)
    band_db[b] = cap_db[b] = FLOOR_DB - 1;
  last_us = 0;
}
static void settle_to(float floor, float *level, float *hold, int64_t *until,
                      float now_db, float fall, float hold_fall,
                      int64_t hold_us, int64_t now, float dt) {
  *level = now_db > *level ? now_db : fmaxf(now_db, *level - fall * dt);
  if (*level < floor - 1)
    *level = floor - 1;
  if (*level >= *hold) {
    *hold = *level;
    *until = now + hold_us;
  } else if (now > *until)
    *hold = fmaxf(*level, *hold - hold_fall * dt);
}
static void settle(float *level, float *hold, int64_t *until, float now_db,
                   float fall, float hold_fall, int64_t hold_us, int64_t now,
                   float dt) {
  settle_to(FLOOR_DB, level, hold, until, now_db, fall, hold_fall, hold_us, now,
            dt);
}
static float scan_top_hz(void) {
  ls_music_format_t f;
  float hi = ls_music_format(&f) ? f.rate_hz * 0.45f : 16000.0f;
  return hi > 20000.0f ? 20000.0f : hi;
}
#define SCAN_LO_HZ 40.0f
/* Thin bars fall fast; their dots hang a moment and drop more slowly. */
static void update_scan(bool playing, int n, int64_t now, float dt) {
  if (!vis || n < 2)
    return;
  if (n > SCAN_MAX)
    n = SCAN_MAX;
  vis->scan_n = n;
  int measured =
      playing ? ls_music_spectrum(SCAN_LO_HZ, scan_top_hz(), n, vis->now) : 0;
  for (int i = 0; i < n; i++)
    settle_to(SCAN_FLOOR_DB, &vis->scan[i], &vis->scan_cap[i],
              &vis->scan_until[i],
              i < measured ? vis->now[i] : SCAN_FLOOR_DB - 1, 60.0f, 24.0f,
              350000, now, dt);
}
/* This frame's clock, for the views that settle while they draw. */
static int64_t frame_now;
static float frame_dt;
static void update_levels(bool playing) {
  int64_t now = esp_timer_get_time();
  float dt = last_us ? (float)(now - last_us) / 1e6f : 0;
  if (dt < 0 || dt > 0.25f)
    dt = 0.25f;
  last_us = now;
  frame_now = now;
  frame_dt = dt;
  const int volume = ls_music_volume();
  const float volume_db = ls_music_volume_db();
  const bool muted = ls_music_muted();
  for (int ch = 0; ch < 2; ch++) {
    unsigned peak = ls_music_peak(ch);
    float src = peak ? 20.0f * log10f(peak / 32768.0f) : FLOOR_DB - 1;
    float out = ls_audio_view_output_db(peak, volume, volume_db, muted);
    if (!(out > FLOOR_DB - 1))
      out = FLOOR_DB - 1;
    /* OVER is the output reaching full scale: a clipped source at full
       volume. A clip turned down is not heard as one. */
    if (out >= -0.05f)
      over_until[ch] = now + OVER_US;
    settle(&meter_db[ch], &hold_db[ch], &hold_until[ch], out, METER_FALL_DB_S,
           METER_FALL_DB_S, HOLD_US, now, dt);
    settle(&source_db[ch], &source_hold[ch], &source_until[ch], src,
           METER_FALL_DB_S, METER_FALL_DB_S, HOLD_US, now, dt);
  }
  float db[BANDS];
  int measured = playing && view == VIEW_BANDS
                     ? ls_music_spectrum(LO_HZ, HI_HZ, BANDS, db)
                     : 0;
  if (measured)
    usable_bands = measured;
  for (int b = 0; b < BANDS; b++)
    settle(&band_db[b], &cap_db[b], &cap_until[b],
           b < measured ? db[b] : FLOOR_DB - 1, BAND_FALL_DB_S, CAP_FALL_DB_S,
           CAP_US, now, dt);
}

static void center(tui_surface *sf, tui_rect r, int y, const char *text,
                   uint8_t attr) {
  int n = (int)strlen(text);
  if (n > r.w - 2)
    n = r.w - 2;
  if (n < 1)
    return;
  char cut[160];
  snprintf(cut, sizeof(cut), "%.*s", n, text);
  tui_put_str(sf, r, r.x + (r.w - n) / 2, y, cut, attr);
}
static uint8_t seg_hue(float db) {
  return db >= -2.0f   ? TUI_RED | TUI_BRIGHT
         : db >= -6.0f ? TUI_YELLOW | TUI_BRIGHT
                       : TUI_CYAN | TUI_BRIGHT;
}
static uint8_t band_hue(float db) {
  return db >= -6.0f    ? TUI_RED | TUI_BRIGHT
         : db >= -18.0f ? TUI_YELLOW | TUI_BRIGHT
                        : TUI_YELLOW;
}
static void db_text(char *out, size_t n, float db) {
  if (db < FLOOR_DB)
    snprintf(out, n, "  -- ");
  else
    snprintf(out, n, "%5.1f", db);
}
/* The segment the held peak sits in, or -1. */
static int hold_segment(float hold) {
  int s = -1;
  while (s + 1 < SEGS && hold >= SEG[s + 1])
    s++;
  return s;
}
static uint8_t seg_attr(int s, float level, int held) {
  if (s == held && level < SEG[s])
    return TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
  return level >= SEG[s] ? TUI_ATTR(seg_hue(SEG[s]), TUI_BLACK) : ghost;
}
/* A desk window: the meters are line ladders, not filled blocks. A lit
   segment is a heavy rule in its zone's colour, the held peak a white one,
   an unlit segment a faint dot on its first cell and nothing else - never a
   grey slab. `up` draws a column meter's rows (horizontal rules). */
static bool line_meters(void) { return ls_tui_compact(); }   /* the desk, art mode or not */
static void seg_line(tui_surface *sf, tui_rect clip, int x, int y, int s,
                     int c, int pitch, float level, int held, bool up, bool dots) {
  const bool lit = level >= SEG[s], peak = s == held && !lit;
  if (lit || peak) {
    const bool gap = !up && pitch > 1 && c == pitch - 1;
    tui_put_char(sf, clip, x, y, gap ? ' ' : up ? 0x2501 : 0x2503,
                 peak ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
                      : TUI_ATTR(seg_hue(SEG[s]), TUI_BLACK));
  } else
    tui_put_char(sf, clip, x, y, dots && c == 0 ? '.' : ' ', ghost);
}
static void over_lamp(tui_surface *sf, tui_rect clip, int x, int y, int ch) {
  bool on = esp_timer_get_time() < over_until[ch];
  tui_put_str(sf, clip, x, y, "OVER",
              on ? TUI_ATTR(TUI_BLACK, TUI_RED | TUI_BRIGHT) : ghost);
}
/* L-R difference of the meters, a notch per 2 dB either side. */
static void balance(tui_surface *sf, tui_rect a, int y) {
  const int side = 6;
  int w = 2 * side + 1, x = a.x + (a.w - (w * 2 + 12)) / 2;
  if (x < a.x + 1)
    x = a.x + 1;
  bool live = meter_db[0] >= FLOOR_DB || meter_db[1] >= FLOOR_DB;
  float diff = meter_db[1] - meter_db[0];
  int pos = (int)lroundf(diff / 2.0f);
  if (pos < -side)
    pos = -side;
  if (pos > side)
    pos = side;
  tui_put_str(sf, a, x, y, "BALANCE  L", LS_ATTR_DIM);
  x += 11;
  for (int i = -side; i <= side; i++) {
    bool mark = live && i == pos;
    tui_put_str(sf, a, x + (i + side) * 2, y,
                mark ? "##"
                : i  ? ". "
                     : "| ",
                mark ? TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)
                : i  ? LS_ATTR_DIM
                     : cyan);
  }
  tui_put_str(sf, a, x + w * 2, y, "R", LS_ATTR_DIM);
}

/* The file's own level before the volume: a small mark beside each bar and
   this line, so turning the volume down shows how far below the source the
   output now sits. x < 0 centres it. */
static const uint8_t source_mark = TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK);
static void source_line(tui_surface *sf, tui_rect a, int x, int y,
                        const char *marks) {
  char l[16], r[16], line[48];
  db_text(l, sizeof(l), source_db[0]);
  db_text(r, sizeof(r), source_db[1]);
  int n = LS_SNPRINTF(t_ls_audio_view_s_source_l_s, line, sizeof(line), "%s SOURCE  L %s  R %s", marks, l, r);
  if (n > a.w - 2)
    return;
  if (x < 0)
    x = a.x + (a.w - n) / 2;
  tui_put_str(sf, a, x, y, line, LS_ATTR_DIM);
  tui_put_str(sf, a, x, y, marks, source_mark);
}

/* Landscape: two long horizontal bars with the scale between them. */
static void meters_across(tui_surface *sf, tui_rect a) {
  const int label = 3, readout = 13;
  int pitch = (a.w - label - readout) / SEGS;
  if (pitch > 4)
    pitch = 4;
  if (pitch < 1)
    return;
  int span = pitch * SEGS,
      x0 = a.x + label + (a.w - label - readout - span) / 2;
  int thick = (a.h - 7) / 2;      /* the bars have all the height there is */
  if (thick < 1)
    thick = 1;
  int block = 2 * thick + 1 + (a.h >= 2 * thick + 6 ? 4 : 0);
  int y0 = a.y + (a.h - block) / 2;
  for (int ch = 0; ch < 2; ch++) {
    int y = y0 + ch * (thick + 1), held = hold_segment(hold_db[ch]);
    for (int s = 0; s < SEGS; s++) {
      uint8_t at = seg_attr(s, meter_db[ch], held);
      /* An unlit segment is a faint dot on black, as on the desk: a
         block in the faint ink was a grey slab on the AMOLED. */
      if (line_meters() || at == ghost) {
        for (int yy = 0; yy < thick; yy++)
          for (int c = 0; c < pitch; c++)
            seg_line(sf, a, x0 + s * pitch + c, y + yy, s, c, pitch,
                     meter_db[ch], held, false, yy == thick / 2);
        continue;
      }
      for (int yy = 0; yy < thick; yy++)
        for (int c = 0; c < pitch; c++)
          tui_put_char(sf, a, x0 + s * pitch + c, y + yy,
                       c < pitch - 1 || pitch == 1 ? LS_TUI_BLOCK_FULL
                                                   : LS_TUI_BLOCK_LEFT,
                       at);
    }
    tui_put_str(sf, a, x0 - label, y + thick / 2, ch ? "R" : "L", cyan);
    char text[16];
    db_text(text, sizeof(text), meter_db[ch]);
    tui_put_str(sf, a, x0 + span + 2, y + thick / 2, text, white);
    over_lamp(sf, a, x0 + span + 8, y + thick / 2, ch);
  }
  int scale = y0 + thick, last = x0 - label;
  tui_put_str(sf, a, x0 + span + 2, scale, "dBFS", LS_ATTR_DIM);
  for (int s = 0; s < SEGS; s++) {
    int n = (int)strlen(SEG_NAME[s]),
        x = x0 + s * pitch + (pitch - 1) / 2 - (n - 1) / 2;
    if (!n || x <= last)
      continue;
    tui_put_str(sf, a, x, scale, SEG_NAME[s],
                SEG[s] >= -2.0f ? TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)
                                : LS_ATTR_DIM);
    last = x + n;
  }
  /* The source marks: L's above its bar, R's below, each over the segment
     the file itself reaches before the volume. */
  for (int ch = 0; ch < 2; ch++) {
    int s = hold_segment(source_db[ch]);
    int y = ch ? y0 + 2 * thick + 1 : y0 - 1;
    if (s >= 0 && y >= a.y && y < a.y + a.h)
      tui_put_char(sf, a, x0 + s * pitch + (pitch - 1) / 2, y, ch ? '^' : 'v',
                   source_mark);
  }
  if (block == 2 * thick + 1)
    return;
  int y = y0 + 2 * thick + 2;
  char line[64], l[16], r[16];
  db_text(l, sizeof(l), hold_db[0]);
  db_text(r, sizeof(r), hold_db[1]);
  LS_SNPRINTF(t_ls_audio_view_peak_hold_l_s, line, sizeof(line), "PEAK HOLD   L %s   R %s", l, r);
  tui_put_str(sf, a, x0, y, line, white);
  source_line(sf, a, x0, y + 1, "v^");
  balance(sf, a, y + 2);
}

/* Portrait: two tall columns with the scale between them. */
static void meters_up(tui_surface *sf, tui_rect a) {
  const int mid = 6;
  int bar = (a.w - mid - 4) / 2;
  if (bar > 14)
    bar = 14;
  int rows = a.h - 5, per = rows / SEGS;
  if (bar < 2 || rows < SEGS / 2)
    return;
  if (per < 1)
    per = 1;
  int height = per * SEGS < rows ? per * SEGS : rows;
  int step_num = height, x0 = a.x + (a.w - (2 * bar + mid)) / 2,
      y_top = a.y + 1 + (rows - height) / 2, base = y_top + height - 1;
  for (int ch = 0; ch < 2; ch++) {
    int x = x0 + ch * (bar + mid), held = hold_segment(hold_db[ch]);
    over_lamp(sf, a, x + (bar - 4) / 2, y_top - 1, ch);
    for (int i = 0; i < height; i++) {
      int s = i * SEGS / step_num;
      bool gap = (i + 1) * SEGS / step_num != s || i == height - 1;
      uint8_t at = seg_attr(s, meter_db[ch], held);
      if (line_meters() || at == ghost) {
        /* A rung a segment; the rows between rungs stay clear. */
        for (int c = 0; c < bar; c++) {
          if (gap) seg_line(sf, a, x + c, base - i, s, c == bar / 2 ? 0 : 1, 1, meter_db[ch], held, true, true);
          else tui_put_char(sf, a, x + c, base - i, ' ', ghost);
        }
        continue;
      }
      for (int c = 0; c < bar; c++)
        tui_put_char(sf, a, x + c, base - i,
                     gap ? LS_TUI_SEXT(0x3C) : LS_TUI_BLOCK_FULL, at);
    }
    char text[24], db[16];
    db_text(db, sizeof(db), meter_db[ch]);
    snprintf(text, sizeof(text), "%s %s", ch ? "R" : "L", db);
    tui_put_str(sf, a, x + (bar - (int)strlen(text)) / 2, base + 1, text,
                white);
  }
  int last = -1;
  for (int i = height - 1; i >= 0; i--) {
    int s = i * SEGS / step_num;
    if (i + 1 < height && (i + 1) * SEGS / step_num == s)
      continue;
    int y = base - i;
    if (!*SEG_NAME[s] || y <= last)
      continue;
    char text[8];
    snprintf(text, sizeof(text), "%4s", SEG_NAME[s]);
    tui_put_str(sf, a, x0 + bar + 1, y, text,
                SEG[s] >= -2.0f ? TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)
                                : LS_ATTR_DIM);
    last = y;
  }
  /* The source marks sit in the gutter beside each bar, pointing at it. */
  for (int ch = 0; ch < 2; ch++) {
    int s = hold_segment(source_db[ch]), top = -1;
    for (int i = 0; i < height; i++)
      if (i * SEGS / step_num == s)
        top = i;
    if (top >= 0)
      tui_put_char(sf, a, ch ? x0 + bar + mid - 1 : x0 + bar, base - top,
                   ch ? '>' : '<', source_mark);
  }
  char l[16], r[16], line[48];
  db_text(l, sizeof(l), hold_db[0]);
  db_text(r, sizeof(r), hold_db[1]);
  LS_SNPRINTF(t_ls_audio_view_peak_hold_l_s_2, line, sizeof(line), "PEAK HOLD  L %s  R %s", l, r);
  center(sf, a, base + 2, line, LS_ATTR_DIM);
  balance(sf, a, base + 3);
  source_line(sf, a, -1, base + 4, "<>");
}

static void spectrum(tui_surface *sf, tui_rect a) {
  const int scale = 4;
  int pitch = (a.w - scale) / BANDS;
  if (pitch > 6)
    pitch = 6;
  if (pitch < 2)
    return;
  bool stagger = pitch < 5;
  int span = pitch * BANDS - 1, x0 = a.x + scale + (a.w - scale - span) / 2;
  int rows = a.h - (stagger ? 2 : 1);
  if (rows < 4)
    return;
  int base = a.y + rows - 1;
  for (int db = 0; db > FLOOR_DB; db -= 12) {
    char text[8];
    snprintf(text, sizeof(text), "%3d", db);
    int y = a.y + (int)(-db * rows / -FLOOR_DB);
    tui_put_str(sf, a, x0 - scale, y, text, LS_ATTR_DIM);
    for (int b = 1; b < BANDS; b++)
      tui_put_char(sf, a, x0 + b * pitch - 1, y, '.', ghost);
  }
  for (int b = 0; b < BANDS; b++) {
    int x = x0 + b * pitch;
    bool measured = b < usable_bands;
    int lit = measured
                  ? (int)lroundf((band_db[b] - FLOOR_DB) / -FLOOR_DB * rows)
                  : 0,
        cap = measured
                  ? (int)lroundf((cap_db[b] - FLOOR_DB) / -FLOOR_DB * rows) - 1
                  : -1;
    for (int i = 0; i < rows; i++) {
      float row_db = FLOOR_DB + (i + 1) * -FLOOR_DB / rows;
      uint8_t at = !measured ? ghost
                   : i < lit ? TUI_ATTR(band_hue(row_db), TUI_BLACK)
                   : i == cap && cap >= lit
                       ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK)
                       : ghost;
      /* Unlit is black over a dotted floor and a band past the source's
         Nyquist a ':' texture: blocks in the faint ink were a grey grid. */
      for (int c = 0; c < pitch - 1; c++)
        tui_put_char(sf, a, x + c, base - i,
                     !measured ? ':' : at != ghost ? LS_TUI_SEXT(0x3C)
                     : i ? ' ' : '.', at);
    }
    int n = (int)strlen(BAND_NAME[b]);
    int lx = x + (pitch - 1) / 2 - (n - 1) / 2;
    tui_put_str(sf, a, lx, base + 1 + (stagger && b % 2), BAND_NAME[b],
                measured ? cyan : ghost);
  }
}

static void freq_text(char *out, size_t n, float hz) {
  if (hz >= 1000.0f)
    snprintf(out, n,
             hz >= 10000.0f || fmodf(hz, 1000.0f) < 1 ? "%.0fk" : "%.1fk",
             (double)(hz / 1000.0f));
  else
    snprintf(out, n, "%.0f", (double)hz);
}
/* Many thin bars, one per column, coloured by height, each with a dot that
   hangs above it and then falls: the sub-GHz scan's look, over audio. */
static void scan_view(tui_surface *sf, tui_rect a, bool playing) {
  const int scale = 4;
  tui_rect plot = tui_rect_make(a.x + scale, a.y, a.w - scale - 1, a.h - 1);
  if (!vis || plot.w < 8 || plot.h < 4)
    return;
  int n = plot.w > SCAN_MAX ? SCAN_MAX : plot.w;
  update_scan(playing, n, frame_now, frame_dt);
  const float range = SCAN_TOP_DB - SCAN_FLOOR_DB;
  const int rows = plot.h;
  for (int db = (int)SCAN_TOP_DB; db >= (int)SCAN_FLOOR_DB; db -= 12) {
    char text[8];
    snprintf(text, sizeof(text), "%3d", db);
    int y = plot.y + (int)((SCAN_TOP_DB - db) / range * (rows - 1) + 0.5f);
    tui_put_str(sf, a, a.x, y, text, LS_ATTR_DIM);
  }
  for (int i = 0; i < n; i++) {
    float v = (vis->scan[i] - SCAN_FLOOR_DB) / range;
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    int eighths = (int)(v * rows * 8 + 0.5f), h = (eighths + 7) / 8;
    float cv = (vis->scan_cap[i] - SCAN_FLOOR_DB) / range;
    cv = cv < 0 ? 0 : cv > 1 ? 1 : cv;
    int cap = (int)(cv * rows + 0.5f);
    for (int from_bottom = 0; from_bottom < rows; from_bottom++) {
      int level = 1 + from_bottom * 14 / (rows > 1 ? rows - 1 : 1);
      char g;
      uint8_t at;
      if (from_bottom < h - 1) {
        g = LS_TUI_TRACE(8);
        at = TUI_ATTR(ramp(level), TUI_BLACK);
      } else if (from_bottom == h - 1) {
        g = LS_TUI_TRACE(eighths - from_bottom * 8);
        at = TUI_ATTR(ramp(level) | TUI_BRIGHT, TUI_BLACK);
      } else if (from_bottom == cap - 1 && cap > h) {
        g = LS_TUI_TRACE(1);
        at = TUI_ATTR(ramp(level + 2) | TUI_BRIGHT, TUI_BLACK);
      } else if (from_bottom == 0) {
        g = LS_TUI_TRACE(1);
        at = TUI_ATTR(ramp(2), TUI_BLACK);
      } else
        continue;
      tui_put_char(sf, plot, plot.x + i, plot.y + rows - 1 - from_bottom, g,
                   at);
    }
  }
  static const float MARKS[] = {50,   100,  200,   500,  1000,
                                2000, 5000, 10000, 20000};
  float hi = scan_top_hz();
  int last = plot.x - 1;
  for (unsigned m = 0; m < sizeof(MARKS) / sizeof(*MARKS); m++) {
    if (MARKS[m] > hi)
      break;
    char text[8];
    freq_text(text, sizeof(text), MARKS[m]);
    int len = (int)strlen(text);
    int x =
        plot.x +
        (int)(logf(MARKS[m] / SCAN_LO_HZ) / logf(hi / SCAN_LO_HZ) * (n - 1) +
              0.5f) -
        (len - 1) / 2;
    if (x <= last)
      continue;
    tui_put_str(sf, a, x, plot.y + rows, text, cyan);
    last = x + len;
  }
}
/* THE WATERFALL, IN PANEL PIXELS.

   Time runs left to right, one pixel column per FFT line with the newest at
   the right edge; frequency runs up, 0 Hz at the bottom, which is how a
   picture or a message hidden in audio is drawn and so how it reads. The
   picture sits behind image cells at the panel's own resolution, one image
   pixel to one panel pixel.

   Each line is a 2048-point Hann window, a new one every hop (512 samples
   at the fastest span, so windows overlap by three quarters). The lines are
   kept at full FFT resolution, 1024 bins of half-dB codes, so the colour
   map, the axis and the zoom can all change while the picture is held and
   the whole history redraws in the new reading.

   The work runs on the UI task, below the decoder's priority, in at most a
   few milliseconds a frame: lines that cannot be done in time are dropped
   (the backend's cursor skips ahead), and the audio path is never waited on.
   All of it is PSRAM; nothing here is on the UI task's 6 KB stack. */
#define WF_BINS (LS_MUSIC_FFT_SIZE / 2)
#define WF_LINES_PER_FRAME 24
#define WF_BUDGET_US 6000
#define WF_GUTTER 5
/* The picture is drawn and handed over at most this often; lines that
   arrive between go into the history and land together. */
#define WF_COMPOSE_US 33000
static ls_audio_wf_opts_t wf_opts = {-100.0f, 80.0f, false, false, 1};
typedef struct {
  float power[WF_BINS];
  ls_music_cursor_t cursor;
  ls_pwf_t pwf; /* the pixels: history, ring picture, colours, axis */
  unsigned rows_rate;
  bool rows_log;
  int rows_div;
} wf_t;
static wf_t *wf;
static void wf_release_image(void) {
  if (wf)
    ls_pwf_release(&wf->pwf);
}
static void wf_clear(void) {
  if (!wf)
    return;
  memset(&wf->cursor, 0, sizeof(wf->cursor));
  ls_pwf_clear(&wf->pwf);
}
static bool wf_size(int w, int h) {
  if (!wf) {
#ifdef ESP_PLATFORM
    wf = heap_caps_calloc(1, sizeof(*wf), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    wf = calloc(1, sizeof(*wf));
#endif
  }
  if (!wf)
    return false;
  const bool fresh = !wf->pwf.img || wf->pwf.w != w || wf->pwf.h != h;
  if (!ls_pwf_size(&wf->pwf, LS_PWF_LEFT, w, h, WF_BINS))
    return false;
  if (fresh) {
    memset(&wf->cursor, 0, sizeof(wf->cursor));
    wf->rows_rate = 0;
  }
  return true;
}
/* Smooth colour maps for real pixels, after the cell palettes' hues. */
static const ls_pwf_stop_t WF_STOPS[PALETTES][8] = {
    {{0, 0, 0, 0}, {36, 12, 20, 140}, {73, 0, 140, 230}, {109, 30, 200, 100},
     {146, 240, 220, 40}, {182, 245, 80, 40}, {219, 230, 70, 210},
     {255, 255, 255, 255}},
    {{0, 0, 0, 0}, {60, 110, 0, 0}, {120, 220, 40, 0}, {175, 255, 140, 0},
     {220, 255, 225, 70}, {255, 255, 255, 235}},
    {{0, 0, 0, 0}, {50, 60, 0, 90}, {100, 200, 0, 200}, {150, 70, 90, 255},
     {190, 0, 225, 255}, {225, 130, 255, 90}, {255, 255, 255, 210}},
    {{0, 0, 0, 0}, {70, 0, 12, 95}, {140, 20, 95, 225}, {200, 70, 210, 255},
     {255, 255, 255, 255}},
    {{0, 0, 0, 0}, {80, 0, 60, 12}, {160, 20, 180, 45}, {220, 130, 255, 90},
     {255, 235, 255, 205}}};
static const int WF_NSTOPS[PALETTES] = {8, 6, 7, 5, 5};
static void wf_settings(unsigned rate) {
  /* The codes are half-dB steps up from LS_SPECTRO_CODE_FLOOR_DB. */
  const float lo = (wf_opts.floor_db - LS_SPECTRO_CODE_FLOOR_DB) * 2.0f;
  ls_pwf_colours(&wf->pwf, WF_STOPS[palette], WF_NSTOPS[palette], lo,
                 lo + wf_opts.range_db * 2.0f);
  if (wf->rows_rate != rate || wf->rows_log != wf_opts.log_axis ||
      wf->rows_div != wf_opts.top_div) {
    ls_spectro_rows(wf->pwf.h, LS_MUSIC_FFT_SIZE, rate, wf_opts.log_axis,
                    rate / 2.0f / wf_opts.top_div, wf->pwf.first, wf->pwf.last);
    ls_pwf_axis_changed(&wf->pwf);
    if (wf->rows_rate && wf->rows_rate != rate)
      ls_pwf_clear(&wf->pwf); /* the old lines' bins stood at other frequencies */
    wf->rows_rate = rate;
    wf->rows_log = wf_opts.log_axis;
    wf->rows_div = wf_opts.top_div;
  }
}
/* Every line decoded since the last frame, in order, within the budget. */
static void wf_pull(unsigned hop) {
  const int64_t t0 = esp_timer_get_time();
  for (int n = 0; n < WF_LINES_PER_FRAME; n++) {
    if (n && esp_timer_get_time() - t0 > WF_BUDGET_US)
      break;
    if (!ls_music_spectrogram_line(&wf->cursor, hop, wf->power))
      break;
    uint8_t *col = ls_pwf_push(&wf->pwf);
    for (int k = 0; k < WF_BINS; k++)
      col[k] = ls_spectro_code(ls_spectro_db(wf->power[k]));
  }
}
/* The frequency marks, low to high: on a linear axis a round step that
   keeps labels two text rows apart, on a log axis 1-2-5. */
static int wf_ticks(float top, float *out, int max) {
  int n = 0;
  if (wf_opts.log_axis) {
    static const float LOG_MARKS[] = {50,   100,  200,   500,   1000,
                                      2000, 5000, 10000, 20000, 50000};
    for (unsigned i = 0; i < sizeof(LOG_MARKS) / sizeof(*LOG_MARKS); i++)
      if (LOG_MARKS[i] <= top && n < max)
        out[n++] = LOG_MARKS[i];
    return n;
  }
  int cw = 0, ch = 0;
  ls_tui_geometry(NULL, NULL, &cw, &ch);
  float step = ls_spectro_tick_hz(top, wf->pwf.h, 2 * (ch > 0 ? ch : 17));
  for (float hz = 0; hz <= top + 1 && n < max; hz += step)
    out[n++] = hz;
  return n;
}
static void waterfall_view(tui_surface *sf, tui_rect a, bool live) {
  tui_rect plot =
      tui_rect_make(a.x + WF_GUTTER, a.y, a.w - WF_GUTTER, a.h - 1);
  if (plot.w < 8 || plot.h < 3)
    return;
  int cw = 0, ch = 0;
  ls_tui_geometry(NULL, NULL, &cw, &ch);
  if (cw <= 0 || ch <= 0)
    cw = 10, ch = 17;
  ls_music_format_t f = {0};
  ls_music_format(&f);
  const unsigned rate = f.rate_hz ? f.rate_hz : 44100;
  if (!wf_size(plot.w * cw, plot.h * ch)) {
    ls_safe_line(sf, a, a.y + a.h / 2, LS_TEXT(t_ls_audio_view_not_enough_psram_for, "Not enough PSRAM for this view"),
                 LS_ATTR_DIM);
    return;
  }
  const unsigned hop = ls_audio_view_hop(span_step);
  const float top = rate / 2.0f / wf_opts.top_div;
  wf_settings(rate);
  if (live && !wf_opts.hold)
    wf_pull(hop);
  ls_pwf_compose(&wf->pwf, frame_now, WF_COMPOSE_US);
  ls_pwf_show(&wf->pwf, sf, plot);

  /* Frequency labels in kHz, on the cell row of each tick. */
  float ticks[16];
  const int nt = wf_ticks(top, ticks, 16);
  int last_row = -10;
  for (int i = nt - 1; i >= 0; i--) {
    int px = ls_spectro_hz_row(ticks[i], wf->pwf.h, wf_opts.log_axis, top);
    if (px < 0)
      continue;
    int row = plot.y + px / ch;
    if (row - last_row < 2)
      continue;
    char text[8];
    ls_spectro_khz(text, sizeof(text), ticks[i]);
    int n = (int)strlen(text);
    if (n > WF_GUTTER - 1)
      n = WF_GUTTER - 1;
    tui_put_str(sf, a, plot.x - 1 - n, row, text, LS_ATTR_DIM);
    tui_put_char(sf, a, plot.x - 1, row, '-', cyan);
    last_row = row;
  }

  /* Time along the bottom: seconds back from the right edge. */
  const int axis = plot.y + plot.h;
  const float px_s = (float)rate / hop; /* pixel columns a second */
  static const float STEPS[] = {0.25f, 0.5f, 1, 2, 5, 10, 20, 30, 60};
  float step = 60;
  for (unsigned i = 0; i < sizeof(STEPS) / sizeof(*STEPS); i++)
    if (STEPS[i] * px_s >= 8.0f * cw) {
      step = STEPS[i];
      break;
    }
  const char *now = wf_opts.hold ? " HOLD " : "NOW";
  const int now_n = (int)strlen(now), now_x = plot.x + plot.w - now_n;
  int free_from = plot.x;
  for (int k = (int)((wf->pwf.w - 1) / (step * px_s)); k >= 1; k--) {
    /* A tick under the column, its label just right of it. */
    int x = plot.x + (int)((wf->pwf.w - 1 - k * step * px_s) / cw);
    char text[12];
    int n = snprintf(text, sizeof(text), step < 1 ? "-%.2gs" : "-%.0fs",
                     (double)(k * step));
    if (x < free_from || x + 1 + n >= now_x)
      continue;
    tui_put_char(sf, a, x, axis, '\'', cyan);
    tui_put_str(sf, a, x + 1, axis, text, LS_ATTR_DIM);
    free_from = x + n + 2;
  }
  tui_put_str(sf, a, now_x, axis, now,
              wf_opts.hold ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)
                           : cyan);
  if (!wf->pwf.filled)
    center(sf, plot, plot.y + plot.h / 2,
           live ? "Listening for the first window" : "Waiting for audio",
           LS_ATTR_DIM);
}

void ls_audio_view_waterfall(const ls_audio_wf_opts_t *opts) {
  if (!opts)
    return;
  wf_opts = *opts;
  if (!(wf_opts.range_db >= 10.0f))
    wf_opts.range_db = 10.0f;
  if (wf_opts.top_div != 2 && wf_opts.top_div != 4 && wf_opts.top_div != 8)
    wf_opts.top_div = 1;
}
float ls_audio_view_output_db(unsigned peak, int volume, float volume_db,
                              bool muted) {
  if (!peak || muted || volume <= 0)
    return -INFINITY;
  return 20.0f * log10f(peak / 32768.0f) + volume_db;
}

void ls_audio_view_open(void) {
  reset_levels();
  wf_clear();
  if (!vis)
    vis = vis_alloc();
  if (vis) {
    memset(vis, 0, sizeof(*vis));
    for (int i = 0; i < SCAN_MAX; i++)
      vis->scan[i] = vis->scan_cap[i] = SCAN_FLOOR_DB - 1;
  }
}
void ls_audio_view_close(void) {
  vis_free();
  /* The next owner (CALLS embeds this view) starts from the defaults. */
  wf_opts = (ls_audio_wf_opts_t){-100.0f, 80.0f, false, false, 1};
  if (wf) {
    ls_pwf_free(&wf->pwf);
#ifdef ESP_PLATFORM
    heap_caps_free(wf);
#else
    free(wf);
#endif
    wf = NULL;
  }
}
void ls_audio_view_reset(void) { ls_audio_view_open(); }
uint8_t ls_audio_view_color(int scheme, int level) {
  palette = scheme % PALETTES;
  return ramp(level);
}
void ls_audio_view_draw(tui_surface *sf, tui_rect r, int mode, int scheme,
                        int span, bool live) {
  if (r.w < 12 || r.h < 3)
    return;
  ls_music_format_t format={0};
  ls_music_format(&format);
  if(source_epoch!=format.epoch){ls_audio_view_reset();source_epoch=format.epoch;}
  view = mode;
  palette = scheme % PALETTES;
  span_step = span % 3;
  update_levels(live);
  switch (view) {
  case VIEW_LEVEL:
    if (r.w > r.h * 2)
      meters_across(sf, r);
    else
      meters_up(sf, r);
    break;
  case VIEW_BANDS:
    spectrum(sf, r);
    break;
  case VIEW_SCAN:
    scan_view(sf, r, live);
    break;
  default:
    waterfall_view(sf, r, live);
    break;
  }
  if (view != VIEW_WATERFALL)
    wf_release_image();
  if (!vis && view == VIEW_SCAN)
    ls_safe_line(sf, r, r.y + r.h / 2, LS_TEXT(t_ls_audio_view_not_enough_psram_for, "Not enough PSRAM for this view"),
                 LS_ATTR_DIM);
}
