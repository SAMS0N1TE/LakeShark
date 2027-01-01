/* NOTES: a field notebook. A list of notes, a reader that shows the data
   lines a note carries as data (a live map for a MAP line, a tick box for a
   checklist item), and an editor with a real cursor, the docked keyboard
   when no physical one is attached, and an INSERT menu that writes live
   readings in at the cursor. The notes are Markdown files; see ls_notes.h. */
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_input_ev.h"
#include "../../ls_deskui.h"
#include "../../ls_notes.h"
#include "../../ls_note_blocks.h"
#include "../../../../../app-sdk/lib/ls_textbuf.h"
#include "../../ls_keydock.h"
#include "../../ls_keyboard.h"
#include "../../ls_picker.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_field.h"
#include "../../ls_app.h"
#include "../../ls_map.h"
#include "../../ls_compass_live.h"
#include "../../ls_motion.h"
#include "../../ls_radio_select.h"
#include "scr_sq_kit.h"
#include "../../ls_geo.h"
#include "../../ls_map_ink.h"
#include "ls_keypad.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "core/ls_time.h"
#include "core/ls_location.h"
#include "core/ls_tz.h"
#include <time.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "ls_textpack.h"
#include "../../ls_slide.h"
#include "../../ls_radio_select.h"
#include "scr_sq_kit.h"

extern const ls_tui_screen_t ls_scr_journal;
void ls_notes_kept_enter(void);
void ls_notes_kept_options(void);

typedef enum { V_LIST, V_READ, V_EDIT, V_MAP, V_PLACES } view_t;
static bool s_kept;

static void kept_set(bool on)
{
    if (s_kept == on) return;
    if (on) ls_notes_kept_enter();
    else { ls_scr_journal.leave(); ls_field_watch(true); }
    s_kept = on;
}

#define AUTOSAVE_US 20000000LL
#define MAP_ROWS    14

EXT_RAM_BSS_ATTR static char s_text[LS_NOTE_TEXT_MAX];
EXT_RAM_BSS_ATTR static ls_note_info_t s_info;
EXT_RAM_BSS_ATTR static char s_filter[40];
static ls_textbuf_t s_tb;
static view_t s_view;
static int s_sel, s_first, s_read_scroll, s_read_rows;
/* A finger dragged on the list moves the window on its own; the selection
   stays where it was until a key or a tap moves it, and only then does the
   window go back to following it. */
static ls_slide_pick_t s_drag;
static ls_drag_scroll_t s_read_drag;
static bool s_free;
static int button_focus = -1, button_slot;
/* s_dock is whether the touch keys are wanted; they are shown only while
   the keyboard is not attached, which is checked every frame, so attaching
   it mid-note puts them away and taking it off brings them back. */
static bool s_dock = true, s_new, s_loaded;
static uint32_t s_save_ticket, s_png_ticket, s_trash_ticket;
EXT_RAM_BSS_ATTR static char s_saved[LS_NOTE_TEXT_MAX];
EXT_RAM_BSS_ATTR static char s_map_line[200];
static int s_check = -1;
static bool s_done_requested;
static tui_rect s_map_area;

static bool dock_shown(void) { return s_dock && !ls_keypad_present(); }
static int64_t s_last_edit_us, s_trash_armed_us;
EXT_RAM_BSS_ATTR static char s_feedback[80];
static tui_rect s_list_area, s_text_area, s_dock_area;
EXT_RAM_BSS_ATTR static int s_row_index[80];         /* list row -> index, for taps */
static int s_row_count;
/* Reader: which text line is on each screen row, so a tap can find a
   checklist item. -1 for rows that are not the start of a line. */
EXT_RAM_BSS_ATTR static int s_read_line_at[120];
static tui_rect s_read_area;
/* Map picture capture. */
static double s_map_lat, s_map_lon;

static void say(const char *text) { snprintf(s_feedback, sizeof(s_feedback), "%s", text); }

/* ------------------------------------------------------------ helpers -- */

/* A note stays in the list when its title or its text has the words looked
   for, and when a day is picked in the calendar, when it is from that day. */
static int day_of(const ls_note_info_t *n);
static int s_day;                            /* 0: every day */
static bool matches(const ls_note_info_t *n)
{
    if (s_day && day_of(n) != s_day) return false;
    if (!s_filter[0]) return true;
    char a[LS_NOTE_TITLE], b[sizeof(s_filter)];
    size_t i;
    for (i = 0; n->title[i] && i < sizeof(a) - 1; i++) a[i] = (char)tolower((unsigned char)n->title[i]);
    a[i] = 0;
    for (i = 0; s_filter[i] && i < sizeof(b) - 1; i++) b[i] = (char)tolower((unsigned char)s_filter[i]);
    b[i] = 0;
    return strstr(a, b) != NULL || ls_notes_hit(n->stem, NULL, 0);
}

/* Filtered position -> index into ls_notes, worked out again only when the
   notes, the search or the day change. */
EXT_RAM_BSS_ATTR static int16_t s_vis[LS_NOTES_MAX];
static int s_vis_n = -1, s_vis_day, s_placed;
static uint32_t s_vis_gen;
EXT_RAM_BSS_ATTR static char s_vis_filter[sizeof(s_filter)];
static int visible_count(void)
{
    const uint32_t gen = ls_notes_generation();
    if (s_vis_n >= 0 && gen == s_vis_gen && s_vis_day == s_day && !strcmp(s_vis_filter, s_filter)) return s_vis_n;
    s_vis_gen = gen;
    s_vis_day = s_day;
    snprintf(s_vis_filter, sizeof(s_vis_filter), "%s", s_filter);
    s_vis_n = s_placed = 0;
    ls_note_info_t info;
    for (int i = 0; i < LS_NOTES_MAX && ls_notes_at(i, &info); i++) {
        s_placed += info.has_place;
        if (matches(&info)) s_vis[s_vis_n++] = (int16_t)i;
    }
    return s_vis_n;
}

static int visible_index(int k) { return k >= 0 && k < visible_count() ? s_vis[k] : -1; }
static int places(void) { visible_count(); return s_placed; }   /* how many know where they were written */

/* When a note is from: its own date line, else the one in its file name, both
   UTC. A page shows it on the clock here. */
static time_t made_at(const ls_note_info_t *n)
{
    const char *u = strchr(n->stem, '_');
    return n->when[0] ? sq_utc(n->when) : u ? sq_utc(u + 1) : 0;
}
static void made_text(const ls_note_info_t *n, char *out, size_t cap)
{
    const time_t t = made_at(n);
    if (t) sq_date(out, cap, t, true);
    else out[0] = 0;
}

/* Days since 1970 of a civil date, and the day a note is from: its own date
   line, else the one in its file name. 0 when neither says. */
static int days(int y, int m, int d)
{
    y -= m <= 2;
    const int era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static int local_day(time_t t)
{
    struct tm at;
    return t && ls_tz_local(t, &at) ? days(at.tm_year + 1900, at.tm_mon + 1, at.tm_mday) : 0;
}
static int day_of(const ls_note_info_t *n) { return local_day(made_at(n)); }
static int today(void) { const time_t t = time(NULL); return t > 1600000000 ? local_day(t) : 0; }

/* The words looked for, lit where they stand in a line already written. */
static void light(tui_surface *sf, tui_rect r, int x, int y, const char *s)
{
    const size_t n = strlen(s_filter);
    if (!n) return;
    for (const char *p = s; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)s_filter[i])) i++;
        if (i < n) continue;
        for (i = 0; i < n; i++) tui_put_char(sf, r, x + (int)(p - s) + (int)i, y, p[i], ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)));
        p += n - 1;
    }
}

static bool fresh_place(double *lat, double *lon)
{
    ls_field_sample_t p;
    ls_field_sample_snapshot(&p);
    if (!p.gps_valid) return false;
    *lat = p.lat; *lon = p.lon;
    return true;
}

/* How far a note's place is and which way, "" with no place on either end. */
static void away(const ls_note_info_t *n, char *out, size_t cap)
{
    double lat, lon;
    out[0] = 0;
    if (!n->has_place || (!fresh_place(&lat, &lon) && ls_location_here(&lat, &lon) == LS_LOC_SRC_NONE)) return;
    static const char *const W[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    const double k = 3.14159265358979 / 180, dl = (n->lon - lon) * k;
    const double b = atan2(sin(dl) * cos(n->lat * k), cos(lat * k) * sin(n->lat * k) - sin(lat * k) * cos(n->lat * k) * cos(dl)) / k;
    const char *w = W[((int)((b < 0 ? b + 360 : b) / 45 + 0.5)) & 7];
    const float km = ls_location_km(lat, lon, n->lat, n->lon), mi = km * 0.62137f;
    if (ls_units_imperial()) { if (mi < 0.19f) snprintf(out, cap, "%d ft %s", (int)(km * 3280.84f), w); else snprintf(out, cap, "%.1f mi %s", (double)mi, w); }
    else if (km < 1) snprintf(out, cap, "%d m %s", (int)(km * 1000), w);
    else snprintf(out, cap, "%.1f km %s", (double)km, w);
}

/* -------------------------------------------------------------- saving -- */

static void insert_line(const char *line);

static void poll_saves(void)
{
    if (s_save_ticket) {
        int result = ls_notes_result(s_save_ticket);
        if (result) {
            s_save_ticket = 0;
            if (result > 0 && !strcmp(s_text, s_saved)) {
                ls_textbuf_mark_clean(&s_tb);
                if (s_done_requested) { s_view = V_READ; s_read_scroll = 0; }
            }
            s_done_requested = false;
            /* Saved, but not the latest text (a tick since): the next save says so. */
            if (result <= 0 || !strcmp(s_text, s_saved))
                say(result > 0 ? "Saved to the SD card" : "SAVE FAILED: edits kept. DONE retries");
        }
    }
    if (s_png_ticket) {
        int result = ls_notes_result(s_png_ticket);
        if (result) {
            s_png_ticket = 0;
            if (result > 0) { insert_line(s_map_line); s_view = V_EDIT; say(LS_TEXT(t_scr_notes_map_picture_saved_beside, "Map picture saved beside the note")); }
            else say(LS_TEXT(t_scr_notes_map_picture_failed_save, "MAP PICTURE FAILED: SAVE to retry"));
        }
    }
    if (s_trash_ticket) {
        int result = ls_notes_result(s_trash_ticket);
        if (result) {
            s_trash_ticket = 0;
            if (result > 0) { s_view = V_LIST; s_loaded = false; }
            say(result == 2 ? "Note moved; some pictures stayed behind" : result > 0 ? "Moved to notes/trash" : "Could not move the note; try again");
        }
    }
}

static void save_now(void)
{
    poll_saves();
    if (!s_loaded || !s_tb.dirty || s_save_ticket || s_png_ticket) return;
    bool ok;
    if (s_new) {
        ok = ls_notes_create_tracked(s_text, s_info.stem, sizeof(s_info.stem), &s_save_ticket);
        if (ok) s_new = false;
    } else ok = ls_notes_save_tracked(s_info.stem, s_text, &s_save_ticket);
    if (ok) { snprintf(s_saved, sizeof(s_saved), "%s", s_text); ls_notes_summarize(s_text, &s_info); }
    s_last_edit_us = esp_timer_get_time();
    say(ok ? "Saving to the SD card" : "Not saved: edits kept. DONE retries");
}

static bool can_replace(void)
{
    poll_saves();
    if (s_save_ticket || s_png_ticket || s_trash_ticket || (s_loaded && s_tb.dirty)) {
        save_now(); say(LS_TEXT(t_scr_notes_unsaved_note_kept_wait, "Unsaved note kept: wait for save or retry DONE")); return false;
    }
    return true;
}

static void open_note(int index)
{
    if (!can_replace() || !ls_notes_at(index, &s_info)) return;
    /* The editor owns the buffer; the file is read into it after, because
       starting the editor empties it. */
    ls_textbuf_init(&s_tb, s_text, sizeof(s_text), NULL);
    if (!ls_notes_load(s_info.stem, s_text, sizeof(s_text))) {
        s_text[0] = 0;
        s_loaded = false; say(ls_notes_status()); return;
    }
    s_tb.len = (int)strlen(s_text);
    s_loaded = true; s_new = false;
    s_view = V_READ; s_read_scroll = 0; s_trash_armed_us = 0; s_check = -1;
}

static void new_note(void)
{
    if (!can_replace()) return;
    char stamp[LS_TIME_STAMP_MAX], seed[96];
    ls_time_render_stamp(stamp, sizeof(stamp));
    snprintf(seed, sizeof(seed), "# \n%s\n\n", stamp);
    ls_textbuf_init(&s_tb, s_text, sizeof(s_text), seed);
    s_tb.cursor = 2;                   /* type the title first */
    memset(&s_info, 0, sizeof(s_info));
    s_loaded = true; s_new = true; s_tb.dirty = true; s_done_requested = false;
    s_view = V_EDIT;
    s_dock = true;
    ls_keydock_reset(true);
    s_last_edit_us = esp_timer_get_time();
}

static void edit_note(void)
{
    s_done_requested = false;
    s_view = V_EDIT;
    s_tb.cursor = s_tb.len; s_tb.want_col = -1;
    s_dock = true;
    ls_keydock_reset(false);
    s_last_edit_us = esp_timer_get_time();
}

static void leave_editor(void)
{
    s_done_requested = true;
    save_now();
    if (!s_tb.dirty && !s_save_ticket && !s_png_ticket) { s_done_requested = false; s_view = V_READ; s_read_scroll = 0; }
}

/* -------------------------------------------------------------- insert -- */

static void insert_line(const char *line)
{
    if (!line || !line[0]) { say(LS_TEXT(t_scr_notes_nothing_live_to_insert, "Nothing live to insert right now")); return; }
    s_done_requested = false;
    /* Data lines start on a line of their own. */
    if (s_tb.cursor > 0 && s_text[s_tb.cursor - 1] != '\n') ls_textbuf_insert_char(&s_tb, '\n');
    if (!ls_textbuf_insert(&s_tb, line)) say("The note is full");
    s_last_edit_us = esp_timer_get_time();
}

enum { INS_TIME, INS_GPS, INS_HEADING, INS_MAP, INS_SENSORS, INS_CHECK, INS_HEADER, INS_RULE, INS_RADIO };
static const char *s_radio_group[6];
static int s_radio_n;

static void begin_map_capture(void)
{
    double lat, lon;
    if (!fresh_place(&lat, &lon)) ls_map_get_center(&lat, &lon);
    s_map_lat = lat; s_map_lon = lon;
    ls_map_center(lat, lon);
    s_view = V_MAP;
    if (ls_tui_is_square()) s_feedback[0] = 0;
    else say(LS_KEYS(LS_TEXT(t_scr_notes_arrows_tap_edges_pan, "Arrows/tap edges pan. TAB buttons."), "Tap the edges to pan."));
}

static void insert_done(int i)
{
    char line[400];
    if (i >= INS_RADIO) {
        const int g = i - INS_RADIO;
        if (g < s_radio_n) { ls_note_live_radio(line, sizeof(line), s_radio_group[g]); insert_line(line); }
        return;
    }
    switch (i) {
    case INS_TIME:    ls_note_live_time(line, sizeof(line)); insert_line(line); break;
    case INS_GPS:     ls_note_live_gps(line, sizeof(line)); insert_line(line); break;
    case INS_HEADING: {
        ls_compass_reading_t r; ls_compass_live(&r);
        ls_note_fmt_heading(line, sizeof(line), r.magnetic, r.true_deg, r.tilt, r.calibrated);
        insert_line(line); break; }
    case INS_MAP:     begin_map_capture(); break;
    case INS_SENSORS: {
        ls_field_sample_t p; ls_field_sample_snapshot(&p);
        if (!p.imu_valid) { say(LS_TEXT(t_scr_notes_motion_sensor_not_answering, "Motion sensor not answering")); break; }
        const float field = p.imu.mag_valid ? sqrtf(p.imu.mx * p.imu.mx + p.imu.my * p.imu.my + p.imu.mz * p.imu.mz) : NAN;
        ls_note_fmt_sensors(line, sizeof(line), p.imu.ax, p.imu.ay, p.imu.az, field, p.imu.temp_c, NAN);
        insert_line(line); break; }
    case INS_CHECK:   insert_line("- [ ] "); break;
    case INS_HEADER:  insert_line("## "); break;
    case INS_RULE:    insert_line("---\n"); break;
    }
}

static void open_insert(void)
{
    ls_picker_open("INSERT AT CURSOR", insert_done);
    ls_picker_add("Time", "now"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("GPS position", LS_TEXT(t_scr_notes_fix_altitude_accuracy, "fix, altitude, accuracy")); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Heading", LS_TEXT(t_scr_notes_compass_magnetic_and_true, "compass, magnetic and true")); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Map picture", LS_TEXT(t_scr_notes_saved_beside_the_note, "saved beside the note as PNG")); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Sensors", LS_TEXT(t_scr_notes_motion_magnetic_field_temperature, "motion, magnetic field, temperature")); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Checklist item", LS_TEXT(t_scr_notes_tap_it_in_the, "- [ ] tap it in the reader to tick")); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Heading line", "## a section title"); ls_picker_as(LS_PICK_DO);
    ls_picker_add("Divider", "---"); ls_picker_as(LS_PICK_DO);
    const char *labels[6];
    s_radio_n = ls_note_radio_groups(s_radio_group, labels, 6);
    for (int k = 0; k < s_radio_n; k++) {
        char label[32]; snprintf(label, sizeof(label), "Radio: %s", labels[k]);
        ls_picker_add(label, LS_TEXT(t_scr_notes_what_that_radio_is, "what that radio is reporting now")); ls_picker_as(LS_PICK_DO);
    }
    if (!s_radio_n) { ls_picker_add("Radio", LS_TEXT(t_scr_notes_no_radio_is_reporting, "no radio is reporting yet")); ls_picker_as(LS_PICK_DO); }
}

static void save_map_picture(void)
{
    if (s_png_ticket) { say(LS_TEXT(t_scr_notes_picture_saving_please_wait, "Picture saving; please wait")); return; }
    if (ls_map_render_busy()) { say(LS_TEXT(t_scr_notes_map_still_drawing_save, "Map still drawing; SAVE again in a moment")); return; }
    int w = 0, h = 0;
    const uint16_t *px = ls_map_render(&w, &h);
    double lat, lon; ls_map_get_center(&lat, &lon);
    char line[200];
    if (px && w > 0 && h > 0) {
        /* The picture is named after the note, so a new note goes to the
           card first. Its seed (the heading and the time) is not an edit and
           save_now() skips a note with none, so a picture taken before
           anything was typed used to be dropped for want of a name. */
        if (s_new) { s_tb.dirty = true; save_now(); }
        if (!s_info.stem[0]) { say(LS_TEXT(t_scr_notes_the_card_is_busy, "The card is busy; SAVE again for the picture")); return; }
        char leaf[LS_NOTE_STEM + 16] = "";
        ls_notes_picture_leaf(s_info.stem, leaf, sizeof(leaf));
        char file[LS_NOTE_STEM + 24];
        snprintf(file, sizeof(file), "%s.png", leaf);
        if (!ls_notes_save_png_tracked(leaf, px, w, h, &s_png_ticket)) { say(LS_TEXT(t_scr_notes_a_picture_is_still, "A picture is still being written; try again")); return; }
        ls_note_fmt_map(line, sizeof(line), lat, lon, ls_map_zoom(), file);
        snprintf(s_map_line, sizeof(s_map_line), "%s", line); say(LS_TEXT(t_scr_notes_saving_map_picture_please, "Saving map picture; please wait"));
        return;
    }
    /* No frame to save: keep the place, and say why from the map itself. */
    ls_note_fmt_map(line, sizeof(line), lat, lon, ls_map_zoom(), NULL);
    s_view = V_EDIT; insert_line(line);
    const char *why = ls_map_status();
    char msg[96];
    LS_SNPRINTF(t_scr_notes_no_picture_s_position, msg, sizeof(msg), "No picture (%s): position saved", why ? why : "no map frame");
    say(msg);
}

/* -------------------------------------------------------------- drawing -- */

static uint8_t tag_hue(const char *tag)
{
    if (!strncmp(tag, "GPS", 3) || !strncmp(tag, "MAP", 3)) return TUI_GREEN;
    if (!strncmp(tag, "RADIO", 5)) return TUI_MAGENTA;
    if (!strncmp(tag, "BEARING", 7) || !strncmp(tag, "FIX", 3) || !strncmp(tag, "HEADING", 7)) return TUI_YELLOW;
    return TUI_CYAN;
}

/* One source line, wrapped, as data where it is data. Returns rows used. */
/* A data line as a person here reads it: local time, feet, and nothing about
   the picture that stands under it. The file keeps UTC and metres. */
static time_t s_line_day;       /* the day the note drawn is from: a GPS line has the time only */
static int sq_plain(const char *line, int n, char *out, int cap)
{
    int k = 0;
    bool feet = false;
    for (int i = 0; i < n && k < cap - 24;) {
        int e = i;
        while (e < n && line[e] != ' ') e++;
        const char *w = line + i;
        const int len = e - i;
        int h, m, s, end = 0;
        char tok[24];
        snprintf(tok, sizeof(tok), "%.*s", len < 23 ? len : 23, w);
        const time_t day = s_line_day;
        if (len == 20 && sq_utc(w)) { sq_date(out + k, cap - k, sq_utc(w), true); k += (int)strlen(out + k); }
        else if (len == 9 && day && sscanf(tok, "%2d:%2d:%2dZ%n", &h, &m, &s, &end) == 3 && end == 9) {
            struct tm at;
            if (ls_tz_local(day / 86400 * 86400 + h * 3600 + m * 60 + s, &at)) ls_tz_clock_text(out + k, cap - k, at.tm_hour, at.tm_min, ls_tz_24h());
            k += (int)strlen(out + k);
        } else if (feet && sq_miles()) { k += snprintf(out + k, cap - k, "%.0f ft", atof(tok) * 3.28084); if (e + 1 < n && line[e + 1] == 'm') e += 2; }
        else if (len > 4 && !strncmp(w + len - 4, ".png", 4)) {}
        else for (int j = 0; j < len && k < cap - 2; j++) out[k++] = w[j];
        feet = len == 3 && !strncmp(w, "alt", 3);
        while (e < n && line[e] == ' ') { if (k < cap - 2) out[k++] = ' '; e++; }
        i = e;
    }
    while (k && out[k - 1] == ' ') k--;
    out[k] = 0;
    return k;
}
/* A title that is, or starts with, the stamp a new note opens on: local and short. */
static const char *sq_title(const char *title, char *out, int cap)
{
    const time_t at = sq_utc(title);
    if (!at || strlen(title) < 20 || title[19] != 'Z') return title;
    sq_date(out, cap, at, true);
    snprintf(out + strlen(out), cap - strlen(out), "%s", title + 20);
    return out;
}
static int draw_line(tui_surface *sf, tui_rect clip, int x, int y, int w, const char *line, int n)
{
    char plain[200];
    if (n < 160 && (line[0] == '>' || (n == 20 && sq_utc(line)))) { n = sq_plain(line, n, plain, sizeof(plain)); line = plain; }
    const uint8_t text = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    int indent = 0; uint8_t attr = text;
    const char *body = line;
    const char *limit = line + n;
    if (line[0] == '#') {
        int level = 0; while (line[level] == '#') level++;
        body = line + level; while (body < limit && *body == ' ') body++;
        attr = ls_ink_hue(TUI_ATTR((level == 1 ? TUI_CYAN : TUI_GREEN) | TUI_BRIGHT, TUI_BLACK));
    } else if (line[0] == '>' ) {
        const char *tag = line + 1; while (tag < limit && *tag == ' ') tag++;
        int tl = 0; while (tag + tl < limit && tag[tl] != ' ') tl++;
        char chip[16]; snprintf(chip, sizeof(chip), " %.*s ", tl > 10 ? 10 : tl, tag);
        const uint8_t hue = tag_hue(tag);
        if (sf) tui_put_str(sf, clip, x, y, chip, ls_tui_is_square() ? SQ_INK(hue) : TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
        indent = (int)strlen(chip) + 1;
        body = tag + tl; while (body < limit && *body == ' ') body++;
        attr = ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
    } else if (!strncmp(line, "- [ ]", 5) || !strncmp(line, "- [x]", 5) || !strncmp(line, "- [X]", 5)) {
        const bool done = line[3] != ' ';
        if (sf) tui_put_str(sf, clip, x, y, done ? "[x]" : "[ ]",
                    ls_ink_hue(TUI_ATTR((done ? TUI_GREEN : TUI_YELLOW) | TUI_BRIGHT, TUI_BLACK)));
        indent = 4; body = line + 5; while (body < limit && *body == ' ') body++;
        attr = done ? LS_ATTR_DIM : text;
    } else if (n == 3 && !strncmp(line, "---", 3)) {
        for (int i = 0; sf && i < w; i++) tui_put_char(sf, clip, x + i, y, '-', LS_ATTR_DIM);
        return 1;
    }
    const int bw = w - indent;
    if (bw < 4) return 1;
    int rows = 0, len = (int)(limit - body), start = 0;
    if (!len) return 1;
    while (start < len) {
        int end, next = ls_textbuf_line(body, len, start, bw, &end);
        for (int i = start; sf && i < end; i++)
            tui_put_char(sf, clip, x + indent + i - start, y + rows, body[i], attr);
        rows++;
        if (next <= start) break;
        start = next;
    }
    return rows ? rows : 1;
}

/* A view's keys: on the desk one Note menu and one toolbar of raised
   buttons (keys.c's desk form), elsewhere the raised key row. Answers the
   rows the keys took. */
#if LS_TUI_HAS_COMPACT
static EXT_RAM_BSS_ATTR ls_dui_keys_t s_dkeys;
static bool s_desk;
#endif
static int keys_bar(tui_surface *sf, tui_rect a, const ls_btn_t *b, int n)
{
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk()) {
        s_desk = true;
        return ls_dui_keys_draw(sf, a, &s_dkeys, "Note", b, n, TUI_CYAN);
    }
#endif
    const int bar_h = ls_btn_raised_height(a, n);
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, bar_h), b, n, button_focus);
    return bar_h;
}

/* When the notes are from: a row a weekday, a column a week, back from this
   one. A day is brighter the more was written on it; a tap keeps that day. */
static tui_rect s_cal;
static int s_cal_first;                      /* the day at the top of the first column */
static void calendar(tui_surface *sf, tui_rect r)
{
    static const char *const MON[12] = { "JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC" };
    static const char *const WD[7] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
    EXT_RAM_BSS_ATTR static uint8_t per[60 * 7];
    char t[48];
    int now = today(), newest = 0;
    ls_note_info_t n;
    for (int i = 0; ls_notes_at(i, &n); i++) { const int d = day_of(&n); if (d > newest) newest = d; }
    if (!now || newest > now) now = newest;
    const int weeks = (r.w - 7) / 2 > 60 ? 60 : (r.w - 7) / 2;
    s_cal = tui_rect_make(0, 0, 0, 0);
    if (!now || weeks < 8) return;
    const int mon1 = !ls_units_imperial();             /* a week starts on Monday where metres are used */
    s_cal_first = now - (now + 4 - mon1) % 7 - (weeks - 1) * 7;      /* 1970-01-01 was a Thursday */
    memset(per, 0, sizeof(per));
    int seen = 0, days_n = 0;
    for (int i = 0; ls_notes_at(i, &n); i++) {
        const int at = day_of(&n) - s_cal_first;
        if (at >= 0 && at < weeks * 7) { if (!per[at]) days_n++; if (per[at] < 255) per[at]++; seen++; }
    }
    snprintf(t, sizeof(t), "WRITTEN / %d WEEKS", weeks);
    ls_panel_box(sf, r, t, TUI_GREEN);
    snprintf(t, sizeof(t), " %d NOTE%s ON %d DAY%s ", seen, seen == 1 ? "" : "S", days_n, days_n == 1 ? "" : "S");
    if (r.w > 50) tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), r.y, t, LS_ATTR_DIM);
    const int sel = visible_index(s_sel);
    const int picked = sel >= 0 && ls_notes_at(sel, &n) ? day_of(&n) : -1;
    s_cal = tui_rect_make(r.x + 5, r.y + 1, weeks * 2, 7);
    int said = -9, mon = -1;
    for (int d = 0; d < 7 && d < r.h - 2; d++) {
        tui_put_str(sf, r, r.x + 1, r.y + 1 + d, WD[(d + mon1) % 7], d == (now + 4 - mon1) % 7 ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
        for (int w = 0; w < weeks; w++) {
            const int day = s_cal_first + w * 7 + d, c = per[w * 7 + d];
            if (day > now) continue;
            const int x = s_cal.x + w * 2, y = s_cal.y + d;
            uint8_t at = !c ? LS_ATTR_FAINT : ls_ink_hue(TUI_ATTR(c > 2 ? TUI_YELLOW | TUI_BRIGHT : c > 1 ? TUI_GREEN | TUI_BRIGHT : TUI_GREEN, TUI_BLACK));
            if (day == s_day || (c && day == picked)) at = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT));
            tui_put_char(sf, r, x, y, !c ? day == now ? '+' : '.' : c > 9 ? '*' : (char)('0' + c), at);
        }
    }
    if (r.h >= 10)
        for (int w = 0; w < weeks; w++) {              /* the months under the weeks they begin in */
            const int z = s_cal_first + w * 7 + 719468, doe = z % 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            const int mp = (5 * (doe - (365 * yoe + yoe / 4 - yoe / 100)) + 2) / 153, m = mp < 10 ? mp + 2 : mp - 10;
            if (m != mon && w - said >= 2 && w < weeks - 1) { if (mon >= 0 || w) tui_put_str(sf, r, s_cal.x + w * 2, r.y + 8, MON[m], LS_ATTR_DIM); mon = m; said = w; }
        }
}

/* The note under the cursor at a glance: its first lines, without opening it. */
static void glance(tui_surface *sf, tui_rect r)
{
    ls_note_info_t n;
    EXT_RAM_BSS_ATTR static char text[LS_NOTE_PEEK];
    const int idx = visible_index(s_sel);
    if (idx < 0 || !ls_notes_at(idx, &n)) return;
    char far[24];
    away(&n, far, sizeof(far));
    ls_panel_box(sf, r, n.title, TUI_CYAN);
    if (far[0]) { char t[32]; snprintf(t, sizeof(t), " %s ", far); tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), r.y, t, ls_ink_hue(TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK))); }
    const tui_rect c = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    if (!ls_notes_peek(n.stem, text, sizeof(text))) return;
    s_line_day = made_at(&n);
    int row = 0;
    bool first = true;
    for (const char *line = text; *line && row < c.h;) {
        const char *eol = strchr(line, '\n');
        const int len = eol ? (int)(eol - line) : (int)strlen(line);
        /* its title is on the frame and its date in the list */
        if (!(first && line[0] == '#') && !(row == 0 && (!len || (line[0] == '2' && len > 15 && line[10] == 'T')))) row += draw_line(sf, c, c.x, c.y + row, c.w, line, len);
        first = false;
        if (!eol) break;
        line = eol + 1;
    }
}

/* A desk window: panels are white wells (text, lists, the edit), the
   foot line is the window's status bar, a map sits on black glass. */
static void panel_frame(tui_surface *sf, tui_rect r, const char *title, uint8_t hue)
{
    if (ls_tui_compact()) ls_dui_well(sf, r, title);
    else ls_panel_box(sf, r, title, hue);
}
static void foot_line(tui_surface *sf, tui_rect a, const char *text)
{
    if (ls_tui_compact()) ls_tui_status_set(text, NULL);
    else ls_safe_line(sf, a, a.y + a.h - 1, text, LS_ATTR_DIM);
}
static int foot_h(void) { return ls_tui_compact() ? 0 : 1; }

/* ------------------------------------------------------ a square face -- */

/* The keys that stand on the page there; the rest are on the bottom sheet. */
static tui_rect s_key[4];
static char s_key_do[4];
static void sq_read(tui_surface *sf, tui_rect a);

static void note_map(tui_surface *sf, tui_rect box, double lat, double lon);
static bool s_first_map;        /* the first page drew a map: it is given back when the page goes */

/* A tall or a wide glass with no note yet: the ways to begin one as four
   faces, each showing what would stand in the note if it were pressed now. */
static tui_rect first_face(tui_surface *sf, tui_rect a, int i, tui_rect r, char how, const char *word, uint8_t hue)
{
    s_key[i] = r;
    s_key_do[i] = how;
    ls_fill_dither(sf, tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2), LS_DITHER_LIGHT, hue);
    ls_panel_box(sf, r, NULL, hue);
    char t[40];
    snprintf(t, sizeof(t), " %.30s ", ls_tr(word));
    tui_put_str(sf, a, r.x + 2, r.y, t, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
    return tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
}

/* A sheet of the notebook in the middle of a face. */
static tui_rect first_sheet(tui_surface *sf, tui_rect in, int w, int h, uint8_t hue)
{
    if (w > in.w - 4) w = in.w - 4;
    if (h > in.h - 2) h = in.h - 2;
    if (h < 4) h = in.h < 4 ? in.h : 4;
    const tui_rect p = tui_rect_make(in.x + (in.w - w) / 2, in.y + (in.h - h + 1) / 2, w, h);
    const uint8_t edge = SQ_BRIGHT(hue);
    tui_fill(sf, p, ' ', SQ_INK(TUI_WHITE));
    tui_hline(sf, in, p.x + 1, p.y, w - 2, '-', edge);
    tui_hline(sf, in, p.x + 1, p.y + h - 1, w - 2, '-', edge);
    tui_put_char(sf, in, p.x, p.y, '.', edge);
    tui_put_char(sf, in, p.x + w - 1, p.y, '.', edge);
    tui_put_char(sf, in, p.x, p.y + h - 1, '\'', edge);
    tui_put_char(sf, in, p.x + w - 1, p.y + h - 1, '\'', edge);
    for (int y = 1; y < h - 1; y++) {
        tui_put_char(sf, in, p.x, p.y + y, y & 1 ? 'o' : '|', edge);
        tui_put_char(sf, in, p.x + w - 1, p.y + y, '|', edge);
    }
    return tui_rect_make(p.x + 3, p.y + 1, w - 5, h - 2);
}

static void first_radio(tui_surface *sf, tui_rect r, const char *group)
{
    /* "> RADIO FM  freq 162.5500 MHz  mode NFM": the line the note would get,
       a reading to a row. Read twice a second, the console list is long. */
    EXT_RAM_BSS_ATTR static char line[400];
    static int64_t at;
    static const char *of;
    const int64_t now = esp_timer_get_time();
    if (of != group || now - at > 500000) {
        if (!ls_note_live_radio(line, sizeof(line), group)) line[0] = 0;
        at = now; of = group;
    }
    int y = r.y;
    const char *q = strstr(line, "  ");
    while (q && *q && y < r.y + r.h) {
        q += 2;
        const char *e = strstr(q, "  "), *v = strchr(q, ' ');
        const int n = e ? (int)(e - q) : (int)strcspn(q, "\n");
        if (!v || v > q + n) { q = e; continue; }
        const int nn = (int)(v - q);
        char t[64];
        snprintf(t, sizeof(t), "%.*s", nn < 14 ? nn : 14, q);
        tui_put_str(sf, r, r.x, y, t, SQ_INK(TUI_MAGENTA));
        snprintf(t, sizeof(t), "%.*s", n - nn - 1 < 60 ? n - nn - 1 : 60, v + 1);
        tui_put_str(sf, r, r.x + 15, y++, t, SQ_BRIGHT(TUI_WHITE));
        q = e;
    }
}

/* The places by themselves, for where the card has no map: from the picked note
   every other one stands in its true direction and at its true distance, north
   up, with rings to read it by and the way from note to note as written. */
static struct { bool on; int zoom, cw, ch; double lat, lon, ox, oy, m_px; tui_rect box; int64_t empty_us; } s_chart;

/* Metres east and north of the picked note. */
static void chart_m(double lat, double lon, double *e, double *n)
{
    double brg, m;
    ls_geo_bearing_range(s_chart.lat, s_chart.lon, lat, lon, &brg, &m);
    brg *= 3.14159265358979 / 180;
    *e = m * sin(brg); *n = m * cos(brg);
}
/* In dots of the box, 2 across and 4 down a cell; far ones held near the edge
   of what a line needs. */
static void chart_dot(double e, double n, int *x, int *y)
{
    const double fx = (e - s_chart.ox) / s_chart.m_px * 2 / s_chart.cw, fy = (s_chart.oy - n) / s_chart.m_px * 4 / s_chart.ch;
    *x = s_chart.box.w + (int)lround(fmax(-3000, fmin(3000, fx)));
    *y = s_chart.box.h * 2 + (int)lround(fmax(-3000, fmin(3000, fy)));
}
static bool chart_point(double lat, double lon, int *col, int *row)
{
    double e, n;
    int x, y;
    chart_m(lat, lon, &e, &n);
    chart_dot(e, n, &x, &y);
    if (x < 0 || y < 0) return false;
    *col = s_chart.box.x + x / 2; *row = s_chart.box.y + y / 4;
    return tui_rect_contains(s_chart.box, *col, *row);
}
static bool place_point(double lat, double lon, tui_rect box, int *x, int *y)
{
    return s_chart.on ? chart_point(lat, lon, x, y) : ls_map_preview_point(lat, lon, box, x, y);
}
static bool chart_free(tui_surface *sf, int x, int y, int w)
{
    const tui_rect b = s_chart.box;
    if (x < b.x || x + w > b.x + b.w || y < b.y || y >= b.y + b.h) return false;
    for (int i = 0; i < w; i++) {
        const int16_t c = sf->back[y * sf->w + x + i].ch;
        if (c != ' ' && !(c >= 0x2800 && c <= 0x28FF)) return false;
    }
    return true;
}
/* Beside a mark of w cells, over it or under it, wherever there is room. */
static bool chart_name(tui_surface *sf, int x, int y, int w, const char *t, uint8_t at, bool must)
{
    const tui_rect b = s_chart.box;
    const int n = (int)strlen(t);
    int mid = x - n / 2;
    if (mid + n > b.x + b.w) mid = b.x + b.w - n;
    if (mid < b.x) mid = b.x;
    const int to[][2] = {{x + w + 1, y}, {x - 1 - n, y}, {mid, y - 1}, {mid, y + 1}, {mid, y - 2}, {mid, y + 2}};
    for (int i = 0; i < 6; i++) {
        /* Two cells of air to anything else in the row, or a name reads as the next mark's. */
        const int l = to[i][0] - (i ? 2 : 0) < b.x ? b.x : to[i][0] - (i ? 2 : 0), e = to[i][0] + n + (i == 1 ? 0 : 2);
        if (chart_free(sf, to[i][0], to[i][1], n) && chart_free(sf, l, to[i][1], (e > b.x + b.w ? b.x + b.w : e) - l)) { tui_put_str(sf, b, to[i][0], to[i][1], t, at); return true; }
    }
    if (must) tui_put_str(sf, b, mid, y > b.y ? y - 1 : y + 1, t, at);
    return must;
}
/* `feet` keeps a ring in the unit its step is in. */
static void chart_far(char *out, size_t cap, double m, bool feet)
{
    const double mi = m / 1609.344, big = ls_units_imperial() ? mi : m / 1000;
    if (feet || (ls_units_imperial() ? m < 402 : m < 1000)) snprintf(out, cap, ls_units_imperial() ? "%.0f ft" : "%.0f m", ls_units_imperial() ? m * 3.28084 : m);
    else snprintf(out, cap, "%.6g %s", big < 10 ? round(big * 100) / 100 : big < 100 ? round(big * 10) / 10 : round(big), ls_units_imperial() ? "mi" : "km");
}
static double chart_step(double least)
{
    static const double FT[] = {25, 50, 100, 250, 500, 1000, 2640, 5280, 10560, 26400, 52800, 132000, 264000, 528000, 1320000, 2640000, 5280000, 13200000},
                        MT[] = {5, 10, 25, 50, 100, 250, 500, 1000, 2000, 5000, 10000, 25000, 50000, 100000, 250000, 500000, 1000000, 2500000};
    const bool ft = ls_units_imperial();
    for (int i = 0; i < 17; i++) if ((ft ? FT[i] * 0.3048 : MT[i]) >= least) return ft ? FT[i] * 0.3048 : MT[i];
    return 5000000;
}
/* The way from each note to the next one written, oldest first, as dots. */
static void places_way(tui_rect box, bool sextant)
{
    ls_note_info_t n;
    int px = 0, py = 0, x, y;
    bool have = false;
    for (int k = visible_count() - 1; k >= 0; k--) {
        const int idx = visible_index(k);
        if (idx < 0 || !ls_notes_at(idx, &n) || !n.has_place) continue;
        if (sextant) {
            if (!ls_map_preview_point(n.lat, n.lon, box, &x, &y)) { have = false; continue; }
            x = (x - box.x) * 2 + 1; y = (y - box.y) * 3 + 1;
        } else { double e, no; chart_m(n.lat, n.lon, &e, &no); chart_dot(e, no, &x, &y); }
        if (have) ls_ink_line(px, py, x, y, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK), 3, -2);
        px = x; py = y; have = true;
    }
}
/* No piece of map came for half a second: the places stand without it. */
static bool map_missing(int state, const char *why)
{
    const int64_t now = esp_timer_get_time();
    if (state || !why || !strncmp(why, "opening", 7) || !strncmp(why, "loading", 7)) { s_chart.empty_us = 0; s_chart.on = false; }
    else if (!s_chart.empty_us) s_chart.empty_us = now;
    else if (now - s_chart.empty_us > 500000) s_chart.on = true;
    return s_chart.on;
}
/* The map under a page: what ls_map_preview_app says, and 0 as well for a map
   that has pieces, but none of this place. s_chart.on is then the chart's turn. */
static int map_under(tui_surface *sf, tui_rect box, double lat, double lon)
{
    const char *why = NULL;
    int state = ls_map_preview_app(sf, box, lat, lon, 0, false, &why);
    if (state && !ls_map_cartocore_style()) {
        ls_map_stats_t st = {0};
        ls_map_stats(&st);
        if (st.tiles_wanted && !st.tiles_drawn && !st.tiles_waiting) { state = 0; why = "none here"; }
    }
    map_missing(state, why);
    return state;
}
/* For KEPT (scr_journal.c, the same module): draws the map, or is false when the
   board has none of this place. */
bool notes_map_under(tui_surface *sf, tui_rect box, double lat, double lon)
{
    (void)map_under(sf, box, lat, lon);
    return !s_chart.on;
}
/* Round the picked note, or round you while none has a place; false with
   neither to draw from. */
static bool draw_chart(tui_surface *sf, tui_rect box, const char *edge)
{
    ls_note_info_t n;
    int idx = visible_index(s_sel);
    char t[LS_NOTE_TITLE + 4];
    s_chart.box = box;
    if (idx >= 0 && ls_notes_at(idx, &n) && n.has_place) { s_chart.lat = n.lat; s_chart.lon = n.lon; }
    else if (!fresh_place(&s_chart.lat, &s_chart.lon)) return false;
    ls_tui_geometry(NULL, NULL, &s_chart.cw, &s_chart.ch);
    if (s_chart.cw < 4 || s_chart.ch < 4) { s_chart.cw = 10; s_chart.ch = 17; }
    /* Everything in view, then nearer round the picked one. */
    double x0 = 0, x1 = 0, y0 = 0, y1 = 0, e, no, la = 0, lo = 0;
    const int total = visible_count();
    for (int k = 0; k < total; k++) {
        idx = visible_index(k);
        if (idx < 0 || !ls_notes_at(idx, &n) || !n.has_place) continue;
        chart_m(n.lat, n.lon, &e, &no);
        x0 = fmin(x0, e); x1 = fmax(x1, e); y0 = fmin(y0, no); y1 = fmax(y1, no);
    }
    const double size = fmax(fmax(x1 - x0, y1 - y0), 150);
    const bool me = fresh_place(&la, &lo);
    if (me) {                                     /* you as well, unless that would make the notes one dot */
        chart_m(la, lo, &e, &no);
        if (hypot(e, no) < 2 * size) { x0 = fmin(x0, e); x1 = fmax(x1, e); y0 = fmin(y0, no); y1 = fmax(y1, no); }
    }
    const double fit = fmax(fmax((x1 - x0) / ((box.w - 14) * s_chart.cw), (y1 - y0) / ((box.h > 16 ? box.h - 8 : box.h > 8 ? box.h - 4 : 4) * s_chart.ch)), 0.15);
    s_chart.m_px = fit * pow(1.6, -s_chart.zoom);
    const double keep = s_chart.zoom > 0 ? pow(0.4, s_chart.zoom) : 1;
    s_chart.ox = (x0 + x1) / 2 * keep; s_chart.oy = (y0 + y1) / 2 * keep;

    tui_fill(sf, box, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    const double step = chart_step(s_chart.m_px * fmax(fmin(box.h * s_chart.ch, box.w * s_chart.cw) / 5.5, 3.5 * s_chart.ch));
    const double w_m = box.w * s_chart.cw / 2.0 * s_chart.m_px + fabs(s_chart.ox), h_m = box.h * s_chart.ch / 2.0 * s_chart.m_px + fabs(s_chart.oy);
    int cx, cy, rings = 0;
    chart_dot(0, 0, &cx, &cy);
    if (ls_ink_begin_braille(box)) {
        ls_ink_set_tint(0);
        for (double r = step; r < hypot(w_m, h_m) && rings < 12; r += step, rings++)
            ls_ink_ellipse(cx, cy, (int)(r / s_chart.m_px * 2 / s_chart.cw), (int)(r / s_chart.m_px * 4 / s_chart.ch), TUI_ATTR(TUI_GREEN, TUI_BLACK), 1, -3);
        places_way(box, false);
        ls_ink_flush(sf, (tui_rect){0});
    }
    /* The marks, numbered as written; the picked one last and with its name. */
    int count = 0, ord = 0, x, y;
    for (int k = 0; k < total; k++) if ((idx = visible_index(k)) >= 0 && ls_notes_at(idx, &n) && n.has_place) count++;
    for (int pass = 0; pass < 2; pass++) {
        ord = count + 1;
        for (int k = 0; k < total; k++) {
            if ((idx = visible_index(k)) < 0 || !ls_notes_at(idx, &n) || !n.has_place) continue;
            ord--;
            if ((k == s_sel) != (pass == 0) || !chart_point(n.lat, n.lon, &x, &y)) continue;
            snprintf(t, sizeof(t), ord < 100 ? "%d" : "o", ord);
            const int w = (int)strlen(t), days_ago = today() && day_of(&n) ? today() - day_of(&n) : 999;
            for (int i = 0; pass && i < 3 && !chart_free(sf, x, y, w); i++) x += w + 1;      /* two written on one spot stand side by side */
            if (pass && !chart_free(sf, x, y, w)) continue;
            tui_put_str(sf, box, x, y, t, pass ? TUI_ATTR((days_ago < 7 ? TUI_YELLOW : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK) : TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
            if (pass) continue;
            snprintf(t, sizeof(t), " %.*s ", box.w - 6 < LS_NOTE_TITLE ? box.w - 6 : LS_NOTE_TITLE, n.title);
            chart_name(sf, x, y, w, t, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT), true);
        }
    }
    if (me && chart_point(la, lo, &x, &y) && chart_free(sf, x, y, 1)) {
        tui_put_char(sf, box, x, y, '+', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
        chart_name(sf, x, y, 1, "YOU", TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK), false);
    }
    /* Halfway along each leg: which way it went and how far. */
    double pe = 0, pn = 0;
    bool have = false;
    for (int k = total - 1; k >= 0; k--) {
        if ((idx = visible_index(k)) < 0 || !ls_notes_at(idx, &n) || !n.has_place) continue;
        chart_m(n.lat, n.lon, &e, &no);
        const double de = e - pe, dn = no - pn, m = hypot(de, dn), px = m / s_chart.m_px;
        if (have && px > 6 * s_chart.cw) {
            int dx, dy;
            chart_dot(pe + de / 2, pn + dn / 2, &dx, &dy);
            x = box.x + dx / 2; y = box.y + dy / 4;
            if (dx >= 0 && dy >= 0 && chart_free(sf, x, y, 1)) {
                tui_put_char(sf, box, x, y, fabs(de) > fabs(dn) ? de > 0 ? '>' : '<' : dn > 0 ? '^' : 'v', TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
                chart_far(t, sizeof(t), m, false);
                if (px > 12 * s_chart.cw) chart_name(sf, x, y, 1, t, TUI_ATTR(TUI_CYAN, TUI_BLACK), false);
            }
        }
        pe = e; pn = no; have = true;
    }
    for (int k = 0; k < total; k++) {
        if (k == s_sel || (idx = visible_index(k)) < 0 || !ls_notes_at(idx, &n) || !n.has_place || !chart_point(n.lat, n.lon, &x, &y)) continue;
        const int fit_n = ls_fit_words(n.title, 24);
        snprintf(t, sizeof(t), n.title[fit_n] ? "%.*s.." : "%.*s", fit_n, n.title);
        chart_name(sf, x, y, count > 9 ? 2 : 1, t, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), false);
    }
    /* What a ring is worth, the scale of the page and which way is up. */
    static const int8_t D[][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    int side = 0, most = 0, every = 1;
    for (int pass = 0; pass < 5; pass++) {        /* all on the one side that has room for most of them */
        const int d = pass < 4 ? pass : side;
        int fits = 0, seen = 0;
        for (int i = 1; i <= rings; i++) {
            int dx, dy;
            chart_dot(D[d][0] * step * i, D[d][1] * step * i, &dx, &dy);
            chart_far(t, sizeof(t), step * i, step < 402);
            const int w = (int)strlen(t);
            x = box.x + dx / 2 - w / 2; y = box.y + dy / 4;
            if (dx < 0 || dy < 0 || !tui_rect_contains(box, x, y)) continue;
            seen++;
            if ((pass == 4 && i % every) || y >= box.y + box.h - 1 || !chart_free(sf, x - 1, y, w + 2)) continue;
            fits++;
            if (pass == 4) tui_put_str(sf, box, x, y, t, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        }
        if (pass < 4 && fits > most) { most = fits; side = d; every = seen > 3 ? 2 : 1; }
    }
    const int end = box.y + box.h - 1, bar = (int)(step / s_chart.m_px / s_chart.cw + 0.5);
    int left = box.x + 1;
    if (bar > 1 && bar < box.w / 2) {
        chart_far(t, sizeof(t), step, step < 402);
        tui_hline(sf, box, left, end, bar + 1, '-', TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        tui_put_char(sf, box, left, end, '|', TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        tui_put_char(sf, box, left + bar, end, '|', TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
        tui_put_str(sf, box, left + bar + 2, end, t, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        left += bar + 3 + (int)strlen(t);
    }
    if (edge && left + (int)strlen(edge) < box.x + box.w - 1) tui_put_str(sf, box, box.x + box.w - 1 - (int)strlen(edge), end, edge, LS_ATTR_DIM);
    if (chart_free(sf, box.x + box.w - 2, box.y, 1)) tui_put_char(sf, box, box.x + box.w - 2, box.y, '^', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    if (chart_free(sf, box.x + box.w - 2, box.y + 1, 1)) tui_put_char(sf, box, box.x + box.w - 2, box.y + 1, 'N', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    return true;
}

static void first_page(tui_surface *sf, tui_rect a)
{
    const bool side = a.w >= 90;
    const char *label[1], *group[1];
    double la = 0, lo = 0;
    const bool place = fresh_place(&la, &lo);
    /* MESH aside, the groups are an SDR's: with none plugged in they hold old settings. */
    const bool radio = ls_note_radio_groups(group, label, 1) &&
        (!strcmp(group[0], "mesh") || !ls_rsel_absent(LS_RSEL_SDR_RTL) || !ls_rsel_absent(LS_RSEL_SDR_HACKRF));
    a.h -= foot_h();
    tui_rect n, c, p = tui_rect_make(0, 0, 0, 0), q = p;
    if (side) {
        /* the two plain ones over each other, the live ones beside them */
        const int w = place || radio ? a.w * (place && radio ? 30 : 42) / 100 : a.w, h = a.h * 6 / 10;
        if (place || radio) {
            n = tui_rect_make(a.x, a.y, w, h);
            c = tui_rect_make(a.x, a.y + h, w, a.h - h);
        } else {
            n = tui_rect_make(a.x, a.y, w * 6 / 10, a.h);
            c = tui_rect_make(a.x + n.w + 1, a.y, w - n.w - 1, a.h);
        }
        const int rest = a.w - w - 1, pw = place && radio ? rest * 55 / 100 : rest;
        if (place) p = tui_rect_make(a.x + w + 1, a.y, pw, a.h);
        if (radio) q = tui_rect_make(place ? p.x + pw + 1 : a.x + w + 1, a.y, place ? rest - pw - 1 : rest, a.h);
    } else {
        /* upright: a blank page and a list side by side, the live ones in
           full width under them, the map with the most rows */
        const int h = place || radio ? (a.h >= 48 ? 14 : a.h * 3 / 10) : a.h > 30 ? 30 : a.h, w = a.w * 56 / 100, left = a.h - h;
        n = tui_rect_make(a.x, a.y, w, h);
        c = tui_rect_make(a.x + w + 1, a.y, a.w - w - 1, h);
        int rh = !radio ? 0 : !place ? left : left * 4 / 10;
        if (rh > 16) rh = place ? 16 : rh > 20 ? 20 : rh;
        if (place) p = tui_rect_make(a.x, a.y + h, a.w, left - rh);
        if (radio) q = tui_rect_make(a.x, a.y + h + p.h, a.w, rh);
    }

    tui_rect in = first_face(sf, a, 0, n, 'n', "NEW NOTE", TUI_GREEN);
    tui_rect t = first_sheet(sf, in, 30, 12, TUI_GREEN);
    char stamp[LS_TIME_STAMP_MAX];
    ls_time_render_stamp(stamp, sizeof(stamp));
    if (sq_utc(stamp)) sq_date(stamp, sizeof(stamp), sq_utc(stamp), true);      /* the file gets it in full */
    tui_put_str(sf, t, t.x, t.y, "#", SQ_BRIGHT(TUI_GREEN));
    tui_put_str(sf, t, t.x + 2, t.y, " ", TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT));
    tui_put_str(sf, t, t.x, t.y + 1, stamp, SQ_INK(TUI_WHITE));
    for (int y = 3; y < t.h; y++) tui_hline(sf, t, t.x, t.y + y, t.w - 1, '.', LS_ATTR_FAINT);

    in = first_face(sf, a, 1, c, 'L', "CHECKLIST", TUI_CYAN);
    t = first_sheet(sf, in, 24, 12, TUI_CYAN);
    for (int y = 0; y < t.h; y += t.h >= 8 ? 2 : 1) {
        tui_put_str(sf, t, t.x, t.y + y, "[ ]", SQ_BRIGHT(TUI_CYAN));
        tui_hline(sf, t, t.x + 4, t.y + y, t.w - 5, '.', LS_ATTR_FAINT);
    }

    int k = 2;
    if (place) {
        in = first_face(sf, a, k++, p, 'G', "NOTE THIS PLACE", TUI_YELLOW);
        /* the map round here, or where there is none the rings and the scale */
        const tui_rect box = tui_rect_make(in.x, in.y, in.w, in.h - 1);
        map_under(sf, box, la, lo);
        if (!s_chart.on || !draw_chart(sf, box, "no map here")) note_map(sf, box, la, lo);
        s_first_map = true;
        char at[48];
        snprintf(at, sizeof(at), " %.5f, %.5f ", la, lo);
        tui_fill(sf, tui_rect_make(in.x, in.y + in.h - 1, in.w, 1), ' ', SQ_INK(TUI_WHITE));
        tui_put_str(sf, in, in.x, in.y + in.h - 1, at, SQ_BRIGHT(TUI_YELLOW));
    }
    if (radio) {
        char word[40];
        snprintf(word, sizeof(word), "NOTE THE RADIO: %.16s", label[0]);
        in = first_face(sf, a, k, q, 'R', word, TUI_MAGENTA);
        t = tui_rect_make(in.x + 1, in.y + 1, in.w - 2, in.h - 2);
        tui_fill(sf, t, ' ', SQ_INK(TUI_WHITE));
        first_radio(sf, tui_rect_make(t.x + 1, t.y, t.w - 1, t.h), group[0]);
    }
    foot_line(sf, tui_rect_make(a.x, a.y, a.w, a.h + foot_h()), s_feedback[0] ? s_feedback : ls_notes_status());
}

static void draw_list(tui_surface *sf, tui_rect a)
{
    const int total = visible_count();
    if (s_sel >= total) s_sel = total ? total - 1 : 0;
    char find[48]; snprintf(find, sizeof(find), "%s", s_filter[0] ? s_filter : "ALL");
    /* COMPASS APP was the fourth key here; it is on HOME and still on C. */
    char where[8]; snprintf(where, sizeof(where), "%d", places());
    ls_btn_t buttons[] = {{"NEW", "NOTE", 'n', false, false}, {"FIND", find, 'f', s_filter[0] != 0, false},
                          {"OPEN", total ? "READ" : NULL, 'o', false, !total},
                          {"PLACES", where, 'p', false, !places()},
                          {"KEPT", NULL, 'j', false, false}, {"OPTIONS", NULL, 'm', false, false}};   /* desk: the page keys too */
    int bar_h = 0;
    memset(s_key, 0, sizeof(s_key));
    if (!ls_tui_compact() && a.w >= 44 && a.h >= 20 &&
        !ls_notes_count() && !ls_notes_scanning() && !s_filter[0]) {
        s_row_count = 0;
        s_list_area = tui_rect_make(0, 0, 0, 0);
        ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 0), buttons, 3, button_focus);
        first_page(sf, a);
        return;
    }
    if (ls_tui_compact()) {      /* the keys first, under the menu bar */
        const int kh = keys_bar(sf, a, buttons, 6);
        a = tui_rect_make(a.x + 1, a.y + kh, a.w - 2, a.h - kh - 1);
    }
    if (!ls_tui_compact()) {
    bar_h = ls_btn_raised_height(a, 4);
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, bar_h), buttons, 4, button_focus);
    }
    /* Beside the list when sideways, over and under it when tall: when they
       were written, and the one under the cursor. */
    const tui_rect all = a;
    s_cal = tui_rect_make(0, 0, 0, 0);
    if (ls_notes_count() && a.w >= 96 && a.h - bar_h >= 14) {
        const int cw = a.w * 45 / 100;
        const tui_rect side = tui_rect_make(a.x + a.w - cw, a.y + bar_h, cw, a.h - bar_h - foot_h());
        const int ch = side.h >= 18 ? 10 : 9;
        calendar(sf, tui_rect_make(side.x, side.y, side.w, ch));
        glance(sf, tui_rect_make(side.x, side.y + ch, side.w, side.h - ch));
        a.w -= cw;
    } else if (ls_notes_count() && !ls_tui_compact() && a.h - bar_h >= 36) {
        calendar(sf, tui_rect_make(a.x, a.y + bar_h, a.w, 10));
        bar_h += 10;
        const int gh = (a.h - bar_h) / 3;
        glance(sf, tui_rect_make(a.x, a.y + a.h - foot_h() - gh, a.w, gh));   /* the foot line stays under it */
        a.h -= gh;
    }
    tui_rect panel = tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h - foot_h());
    char title[40];
    if (ls_dui_desk()) snprintf(title, sizeof(title), "Notes: %d on the card", ls_notes_count());
    else if (s_filter[0]) snprintf(title, sizeof(title), ls_notes_searching() ? "%d WITH \"%.16s\", READING" : "%d WITH \"%.16s\"", total, s_filter);
    else if (s_day) snprintf(title, sizeof(title), "%d FROM THAT DAY", total);
    else snprintf(title, sizeof(title), "%d SAVED", ls_notes_count());
    panel_frame(sf, panel, title, TUI_CYAN);
    s_list_area = tui_rect_make(panel.x + 2, panel.y + 2, panel.w - 8, panel.h - 3);
    const int per = 3, rows = s_list_area.h / per;
    s_row_count = 0;
    if (!total && ls_dui_desk()) {
#if LS_TUI_HAS_COMPACT
        ls_dui_empty(sf, s_list_area, ls_notes_scanning() ? "Reading the SD card..." : s_filter[0] ? "No note has that in it."
                     : "Nothing on the card yet.", NULL);
#endif
    } else if (!total) {
        const char *lines[] = { ls_notes_scanning() ? "Reading the SD card..." : s_filter[0] ? ls_notes_searching() ? "Reading every note..." : "No note has that in it." :
                                "No notes yet." };
        for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); i++)
            tui_put_str(sf, panel, s_list_area.x, s_list_area.y + 1 + (int)i, lines[i], LS_ATTR_DIM);
    }
    if (rows > 0 && ls_drag_scroll(&s_drag.drag, s_list_area, per, &s_first, total, rows)) s_free = true;
    if (!s_free) {
        if (s_sel < s_first) s_first = s_sel;
        if (rows > 0 && s_sel >= s_first + rows) s_first = s_sel - rows + 1;
    }
    if (rows > 0 && s_first > total - rows) s_first = total - rows > 0 ? total - rows : 0;
    if (s_first < 0) s_first = 0;
    for (int r = 0; r < rows && s_first + r < total; r++) {
        const int k = s_first + r, idx = visible_index(k);
        ls_note_info_t n;
        if (idx < 0 || !ls_notes_at(idx, &n)) break;
        const int y = s_list_area.y + r * per;
        if (s_row_count < (int)(sizeof(s_row_index) / sizeof(s_row_index[0]))) s_row_index[s_row_count++] = k;
        const bool band = k == s_sel && ls_tui_compact();
        const uint8_t bd = ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_WHITE, TUI_BLUE));
        if (band) tui_fill(sf, tui_rect_make(s_list_area.x, y, s_list_area.w, 2), ' ', bd);
        else if (k == s_sel) ls_fill_dither(sf, tui_rect_make(s_list_area.x, y, s_list_area.w, 2), LS_DITHER_LIGHT, TUI_CYAN);
        char named[LS_NOTE_TITLE + 24];
        const char *title = sq_title(n.title, named, sizeof(named));
        tui_put_str(sf, panel, s_list_area.x + 1, y, title, band ? bd : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        if (!band) light(sf, panel, s_list_area.x + 1, y, title);
        char sub[120], when[24];
        made_text(&n, when, sizeof(when));
        for (int gap = 2; gap > 0; gap--) {        /* one space between them where two do not fit */
            snprintf(sub, sizeof(sub), "%s%*s%s%*s%s%*s%s%*s%s%*s%s", when[0] ? when : n.stem,
                     n.badges & LS_NOTE_HAS_GPS ? gap : 0, "", n.badges & LS_NOTE_HAS_GPS ? "GPS" : "",
                     n.badges & LS_NOTE_HAS_MAP ? gap : 0, "", n.badges & LS_NOTE_HAS_MAP ? "MAP" : "",
                     n.badges & LS_NOTE_HAS_RADIO ? gap : 0, "", n.badges & LS_NOTE_HAS_RADIO ? "RADIO" : "",
                     n.badges & LS_NOTE_HAS_BEARING ? gap : 0, "", n.badges & LS_NOTE_HAS_BEARING ? "BEARING" : "",
                     n.badges & LS_NOTE_HAS_SENSORS ? gap : 0, "", n.badges & LS_NOTE_HAS_SENSORS ? "SENSORS" : "");
            if (s_list_area.x + 1 + (int)strlen(sub) < panel.x + panel.w - 1) break;
        }
        if (s_filter[0] && ls_notes_hit(n.stem, sub, sizeof(sub)) && strncmp(sub, "# ", 2)) {      /* the line it was found in */
            tui_put_str(sf, panel, s_list_area.x + 1, y + 1, sub, band ? bd : TUI_ATTR(TUI_WHITE, TUI_BLACK));
            if (!band) light(sf, panel, s_list_area.x + 1, y + 1, sub);
        } else {
            tui_put_str(sf, panel, s_list_area.x + 1, y + 1, sub, band ? bd : LS_ATTR_DIM);
            away(&n, when, sizeof(when));
            const int wx = s_list_area.x + s_list_area.w - (int)strlen(when) - 1;
            if (when[0] && wx > s_list_area.x + (int)strlen(sub) + 2) tui_put_str(sf, panel, wx, y + 1, when, band ? bd : ls_ink_hue(TUI_ATTR(TUI_GREEN, TUI_BLACK)));
        }
        if (n.checks_open + n.checks_done) {
            char c[24]; snprintf(c, sizeof(c), "[%u/%u]", n.checks_done, n.checks_open + n.checks_done);
            const int cx = s_list_area.x + s_list_area.w - (int)strlen(c) - 1;
            tui_put_str(sf, panel, cx, y, c, ls_ink_hue(TUI_ATTR((n.checks_open ? TUI_YELLOW : TUI_GREEN) | TUI_BRIGHT, TUI_BLACK)));
        }
    }
    if (total > rows) {
        tui_put_char(sf, panel, s_list_area.x + s_list_area.w + 2, s_list_area.y, '^', LS_ATTR_DIM);
        tui_put_char(sf, panel, s_list_area.x + s_list_area.w + 2, s_list_area.y + s_list_area.h - 1, 'v', LS_ATTR_DIM);
    }
    foot_line(sf, all, s_feedback[0] ? s_feedback : ls_notes_status());
}

/* PLACES: every note that knows where it was written, on the map. */

/* The next one with a place from the cursor, d either way, round the list. */
static void place_step(int d)
{
    const int total = visible_count();
    ls_note_info_t n;
    for (int k = 1; k <= total; k++) {
        const int at = ((s_sel + d * k) % total + total) % total, idx = visible_index(at);
        if (idx >= 0 && ls_notes_at(idx, &n) && n.has_place) { s_sel = at; ls_map_center(n.lat, n.lon); return; }
    }
}

static void draw_places(tui_surface *sf, tui_rect a)
{
    ls_btn_t buttons[] = {{"OPEN", "READ", 'o', false, false}, {"NEXT", NULL, 'n', false, places() < 2},
                          {"ZOOM", "-", '-', false, false}, {"ZOOM", "+", '+', false, false}, {"BACK", "LIST", 'b', false, false}};
    const int bar_h = keys_bar(sf, a, buttons, 5);
    if (ls_dui_desk()) a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 1);
    tui_rect box = tui_rect_make(a.x + 1, a.y + bar_h, a.w - 2, a.h - bar_h - 1);
    if (ls_tui_compact()) box = ls_dui_glass(sf, tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h));
    s_map_area = box;
    double lat, lon;
    ls_map_get_center(&lat, &lon);
    const int state = map_under(sf, box, lat, lon);
    ls_note_info_t n;
    const int total = visible_count();
    int px, py;
    if (s_chart.on) draw_chart(sf, box, "no map here");
    for (int k = 0; !s_chart.on && k < total; k++) {             /* the map's own names keep off the notes */
        const int idx = visible_index(k);
        if (idx >= 0 && ls_notes_at(idx, &n) && n.has_place && ls_map_preview_point(n.lat, n.lon, box, &px, &py))
            ls_map_preview_reserve(box, px, py, k == s_sel ? (int)strlen(n.title) + 4 : 1);
    }
    if (!s_chart.on) {
        ls_map_preview_labels(sf, box);
        if (state && ls_ink_begin(box)) { places_way(box, true); ls_ink_flush(sf, (tui_rect){0}); }
    }
    for (int pass = 0; !s_chart.on && pass < 2; pass++)          /* the one picked last, over the others */
        for (int k = 0; k < total; k++) {
            const int idx = visible_index(k);
            if ((k == s_sel) != (pass == 1) || idx < 0 || !ls_notes_at(idx, &n) || !n.has_place || !ls_map_preview_point(n.lat, n.lon, box, &px, &py)) continue;
            const int days_ago = today() && day_of(&n) ? today() - day_of(&n) : 999;
            if (!pass) { ls_tui_put_glass(sf, box, px, py, 'o', TUI_ATTR((days_ago < 7 ? TUI_YELLOW : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK)); continue; }
            char t[LS_NOTE_TITLE + 4];
            snprintf(t, sizeof(t), " %s ", n.title);
            const int w = (int)strlen(t);
            ls_tui_put_glass(sf, box, px, py, '@', TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
            int tx = px + 2, ty = py;
            if (tx + w > box.x + box.w) tx = px - 1 - w;
            if (tx < box.x) {                      /* wide as the map: above it or below, never cut at both ends */
                tx = px - w / 2;
                if (tx + w > box.x + box.w) tx = box.x + box.w - w;
                if (tx < box.x) tx = box.x;
                ty = py > box.y ? py - 1 : py + 1;
            }
            tui_put_str(sf, box, tx, ty, t, TUI_ATTR(TUI_BLACK, TUI_CYAN | TUI_BRIGHT));
        }
    char line[120], far[24], when[24];
    const int idx = visible_index(s_sel);
    if (idx < 0 || !ls_notes_at(idx, &n)) return;
    away(&n, far, sizeof(far));
    made_text(&n, when, sizeof(when));
    /* The name is on the map already: a narrow line keeps the date and the way. */
    if (a.w < 60) snprintf(line, sizeof(line), "%s  %s", when, far);
    else snprintf(line, sizeof(line), "%.36s  %s  %s", n.title, when, far);
    foot_line(sf, a, line);
}

static void places_action(int i)
{
    if (i == 0) { const int idx = visible_index(s_sel); if (idx >= 0) open_note(idx); }
    else if (i == 1) place_step(1);
    else if (i == 2 || i == 3) {
        const int d = i == 2 ? -1 : 1;
        if (!s_chart.on) ls_map_zoom_by(d);
        else if (s_chart.zoom + d >= -2 && s_chart.zoom + d <= 8) s_chart.zoom += d;
    }
    else if (i == 4) { s_chart.zoom = 0; s_view = V_LIST; ls_map_preview_leave(); }
}

/* A finger on the map: the note nearest to it, or the map itself moved. */
static void places_tap(int col, int row)
{
    ls_note_info_t n;
    int best = 5 * 5, at = -1, px, py;
    for (int k = 0; k < visible_count(); k++) {
        const int idx = visible_index(k);
        if (idx < 0 || !ls_notes_at(idx, &n) || !n.has_place || !place_point(n.lat, n.lon, s_map_area, &px, &py)) continue;
        const int d = (px - col) * (px - col) + 4 * (py - row) * (py - row);
        if (d < best) { best = d; at = k; }
    }
    if (at >= 0) { if (at == s_sel) places_action(0); else s_sel = at; return; }
    if (!s_chart.on) ls_map_pan((col - s_map_area.x - s_map_area.w / 2) * 8, (row - s_map_area.y - s_map_area.h / 2) * 14);
}

static void note_map(tui_surface *sf, tui_rect box, double lat, double lon)
{
    ls_map_preview(sf, box, lat, lon);
    int x, y;
    if (ls_map_preview_point(lat, lon, box, &x, &y)) {
        ls_map_preview_reserve(box, x, y, 1);
        ls_tui_put_glass(sf, box, x, y, '+', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    }
    ls_map_preview_labels(sf, box);
}

static void draw_read(tui_surface *sf, tui_rect a)
{
    const bool square = ls_tui_is_square();
    tui_rect panel = a;
    if (square) sq_read(sf, a);
    else {
    const bool armed = s_trash_armed_us && esp_timer_get_time() - s_trash_armed_us < 4000000;
    ls_btn_t buttons[] = {{"EDIT", NULL, 'e', false, false}, {"MAP", "PLACE", 'm', false, !s_info.has_place},
                          {"GO TO", "COMPASS", 'g', false, !s_info.has_place},
                          {armed ? "SURE?" : "TRASH", armed ? "TAP AGAIN" : NULL, 't', armed, false},
                          {"BACK", "LIST", 'b', false, false}};
    const int bar_h = keys_bar(sf, a, buttons, 5);
    if (ls_dui_desk()) a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 1);
    panel = tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h - foot_h());
    panel_frame(sf, panel, NULL, TUI_CYAN);
    s_read_area = tui_rect_make(panel.x + 2, panel.y + 1, panel.w - 4, panel.h - 2);
    }
    for (unsigned i = 0; i < sizeof(s_read_line_at) / sizeof(s_read_line_at[0]); i++) s_read_line_at[i] = -1;
    ls_drag_scroll(&s_read_drag, s_read_area, 1, &s_read_scroll, s_read_rows, s_read_area.h);
    s_line_day = made_at(&s_info);
    int row = -s_read_scroll, total = 0;
    bool map_shown = false;
    for (const char *line = s_text; *line;) {
        const char *eol = strchr(line, '\n');
        const int n = eol ? (int)(eol - line) : (int)strlen(line);
        const int y = s_read_area.y + row;
        int used = draw_line(sf, s_read_area, s_read_area.x, y, s_read_area.w, line, n);
        for (int r = row < 0 ? 0 : row; r < row + used && r < s_read_area.h && r < 120; r++)
            s_read_line_at[r] = (int)(line - s_text);
        if (s_check == (int)(line - s_text) && row >= 0 && row < s_read_area.h)
            tui_put_char(sf, panel, s_read_area.x - 1, y, '>', LS_ATTR_DIM);
        row += used; total += used;
        double lat, lon; int zoom; char file[64];
        if (!map_shown && ls_notes_parse_map(line, &lat, &lon, &zoom, file, sizeof(file))) {
            /* One live map per screen: the pane has a single picture slot. */
            map_shown = true;
            const int y0 = s_read_area.y + row;
            const int fits = square && row >= 0 && s_read_area.h - row >= 4 && s_read_area.h - row < MAP_ROWS ? s_read_area.h - row : MAP_ROWS;
            if (row >= 0 && y0 + fits <= s_read_area.y + s_read_area.h) {
                tui_rect box = tui_rect_make(s_read_area.x, y0, s_read_area.w, fits);
#if LS_TUI_HAS_COMPACT
                if (ls_dui_desk()) ls_dui_art_ground(sf, box);     /* the map keeps its own inks in the well */
#endif
                note_map(sf, box, lat, lon);
            } else {
                /* Drawn only whole: say what the blank rows are, or a short
                   landscape pane looks as if the note ended at > MAP. */
                const int top = y0 > s_read_area.y ? y0 : s_read_area.y;
                if (!square && top < s_read_area.y + s_read_area.h && top < y0 + MAP_ROWS)
                    tui_put_str(sf, s_read_area, s_read_area.x + 2, top, "[ map picture: scroll to show it whole ]", LS_ATTR_DIM);
            }
            row += MAP_ROWS; total += MAP_ROWS;
        }
        if (!eol) break;
        line = eol + 1;
    }
    s_read_rows = total;
    if (square) {
        sq_place(sf, tui_rect_make(a.x, s_read_area.y, a.w - 1, s_read_area.h), s_read_scroll, total, s_read_area.h, TUI_CYAN);
        const int left = s_read_area.h - total - 1;
        if (!map_shown && s_info.has_place && left >= 5) {     /* the place it names, in the rows the text left */
            const tui_rect m = tui_rect_make(s_read_area.x, s_read_area.y + total + 1, s_read_area.w, left);
            int px, py;
            map_shown = true;
            ls_map_preview(sf, m, s_info.lat, s_info.lon);
            if (ls_map_preview_point(s_info.lat, s_info.lon, m, &px, &py)) tui_put_char(sf, m, px, py, '@', SQ_BRIGHT(TUI_CYAN));
        }
        if (!map_shown) ls_map_preview_leave();
        return;
    }
    if (!map_shown) ls_map_preview_leave();
    char foot[160];
    const unsigned done = s_info.checks_done, all = done + s_info.checks_open;
    if (s_feedback[0] || ls_tui_compact()) snprintf(foot, sizeof(foot), "%s", s_feedback[0] ? s_feedback : s_info.title);
    else if (all) snprintf(foot, sizeof(foot), "%u of %u ticked", done, all);
    else foot[0] = 0;
    foot_line(sf, a, foot);
}

/* ------------------------------------------------------ a square face -- */

/* The notes have the page, the map of where they were written fills what a
   short list leaves, and the two keys a thumb wants stand under them. */
static tui_rect s_tab[2], s_places;
static void sq_foot(tui_surface *sf, tui_rect a, int i, int count, char what, const char *label, const char *value, uint8_t hue)
{
    s_key_do[i] = what;
    s_key[i] = sq_footer_key(sf, a, i, count, label, value, hue, false);
}
static void sq_deck(tui_surface *sf, tui_rect a, const ls_btn_t *b, int n)
{
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 0), b, n, -1);
}
/* What went wrong. What went right the note itself shows. */
static bool sq_trouble(tui_surface *sf, tui_rect a, int y)
{
    if (!s_feedback[0] || !strncmp(s_feedback, "Sav", 3)) return false;
    char t[48];
    snprintf(t, sizeof(t), "%.*s", a.w - 4 < 47 ? a.w - 4 : 47, s_feedback);
    tui_put_str(sf, a, a.x + 2, y, t, SQ_BRIGHT(TUI_YELLOW));
    return true;
}
static int sq_badges(tui_surface *sf, tui_rect r, int x, int y, const ls_note_info_t *n)
{
    static const struct { uint8_t bit, hue; const char *w; } B[] = {
        {LS_NOTE_HAS_GPS, TUI_GREEN, "GPS"}, {LS_NOTE_HAS_MAP, TUI_GREEN, "MAP"}, {LS_NOTE_HAS_BEARING, TUI_YELLOW, "BEARING"},
        {LS_NOTE_HAS_RADIO, TUI_MAGENTA, "RADIO"}, {LS_NOTE_HAS_SENSORS, TUI_CYAN, "SENSORS"}};
    for (int i = 0; i < 5; i++)
        if (n->badges & B[i].bit) { tui_put_str(sf, r, x, y, B[i].w, SQ_INK(B[i].hue)); x += (int)strlen(B[i].w) + 1; }
    return x;
}
/* No notes yet: the page is the ways to start one that work right now. */
static void sq_first(tui_surface *sf, tui_rect a)
{
    static const uint8_t HUE[4] = {TUI_GREEN, TUI_CYAN, TUI_YELLOW, TUI_MAGENTA};
    const char *labels[1], *group[1], *word[4] = {"NEW NOTE", "CHECKLIST"}, *what[4] = {"a blank page", "boxes to tick"};
    char what_does[4] = "nL", place[40], radio[40];
    int n = 2;
    double la, lo;
    if (fresh_place(&la, &lo)) {
        snprintf(place, sizeof(place), "%.5f, %.5f", la, lo);
        word[n] = "NOTE THIS PLACE"; what[n] = place; what_does[n++] = 'G';
    }
    /* MESH aside, the groups are an SDR's: with none plugged in they hold old settings. */
    if (ls_note_radio_groups(group, labels, 1) &&
        (!strcmp(group[0], "mesh") || !ls_rsel_absent(LS_RSEL_SDR_RTL) || !ls_rsel_absent(LS_RSEL_SDR_HACKRF))) {
        snprintf(radio, sizeof(radio), "what %.24s has on now", labels[0]);
        word[n] = "NOTE THE RADIO"; what[n] = radio; what_does[n++] = 'R';
    }
    const int room = a.h - 4 - sq_trouble(sf, a, a.y + a.h - 1), h = n > 3 ? 4 : 5, first = room - (n - 1) * h > 10 ? 10 : room - (n - 1) * h;
    for (int i = 0, y = a.y + 4; i < n; i++) {      /* the first and biggest is the plain one */
        s_key[i] = tui_rect_make(a.x, y, a.w, i ? h : first);
        y += s_key[i].h;
        s_key_do[i] = what_does[i];
        ls_key_face(sf, s_key[i], ls_tr(word[i]), what[i], HUE[i], false, "page");
    }
}
/* A new note with its first line in it, whatever that way of starting gives. */
static void sq_start(char how)
{
    new_note();
    if (!s_new) return;
    s_tb.cursor = s_tb.len;
    if (how == 'L') insert_done(INS_CHECK);
    else if (how == 'G') insert_done(INS_GPS);
    else if ((s_radio_n = ls_note_radio_groups(s_radio_group, (const char *[6]){0}, 6)) > 0) insert_done(INS_RADIO);
    s_tb.cursor = 2;            /* and the title is what gets typed */
}
static void sq_list(tui_surface *sf, tui_rect a)
{
    char t[96], when[24];
    const int total = visible_count(), end = a.y + a.h - 4;
    memset(when, 0, sizeof(when));
    if (s_sel >= total) s_sel = total ? total - 1 : 0;
    ls_note_info_t n;
    ls_note_info_t at;
    const bool has = total && ls_notes_at(visible_index(s_sel), &at);
    if (!ls_notes_count() && !ls_notes_scanning() && !s_filter[0]) {
        s_list_area = s_places = (tui_rect){0};
        ls_map_preview_leave();
        sq_first(sf, a);
        return;
    }
    const ls_btn_t deck[] = {{"FIND", s_filter[0] ? s_filter : "ALL", 'f', s_filter[0] != 0, false}, {"COMPASS", NULL, 'c', false, false}};
    sq_deck(sf, a, deck, 2);
    snprintf(t, sizeof(t), s_filter[0] ? "%d of %d here" : "%d on the card", s_filter[0] ? total : ls_notes_count(), ls_notes_count());
    sq_foot(sf, a, 0, 2, 'n', "NEW NOTE", ls_notes_count() ? t : "the first one", TUI_GREEN);
    sq_foot(sf, a, 1, 2, 'f', s_filter[0] ? "SHOW ALL" : "FIND", s_filter[0] ? s_filter : "all titles", s_filter[0] ? TUI_YELLOW : TUI_CYAN);
    if (!total) {
        snprintf(t, sizeof(t), "%.42s", ls_notes_scanning() ? "reading the card" : s_filter[0] ? "no title has that in it" :
                 s_feedback[0] ? s_feedback : ls_notes_count() ? "" : "no notes on the card yet");
        tui_put_str(sf, a, a.x + (a.w - (int)strlen(t)) / 2, a.y + 10, t, SQ_INK(TUI_WHITE));
        s_list_area = s_places = (tui_rect){0};
        ls_map_preview_leave();
        return;
    }
    int room = end - a.y - SQ_TAB_ROWS;
    room -= sq_trouble(sf, a, end - 1);
    tui_rect l = tui_rect_make(a.x, a.y + SQ_TAB_ROWS, a.w, room);
    ls_open_key(sf, &l, "OPEN", TUI_CYAN);
    room = l.h;
    bool placed = false;
    for (int i = 0; i < total && !placed; i++) placed = ls_notes_at(visible_index(i), &n) && n.has_place;
    int rows = placed && total * 2 > room - 8 ? (room - 8) / 2 : room / 2;
    if (rows > total) rows = total;
    s_list_area = tui_rect_make(a.x + 1, a.y + SQ_TAB_ROWS, a.w - 2, rows * 2);
    if (ls_slide_list(&s_drag, s_list_area, 2, &s_first, total, rows, &s_sel)) s_free = true;
    if (!s_free) {
        if (s_sel < s_first) s_first = s_sel;
        if (s_sel >= s_first + rows) s_first = s_sel - rows + 1;
    }
    if (s_first > total - rows) s_first = total - rows;
    if (s_first < 0) s_first = 0;
    s_row_count = 0;
    const tui_rect r = s_list_area;
    for (int i = 0; i < rows; i++) {
        const int k = s_first + i, y = r.y + i * 2;
        if (!ls_notes_at(visible_index(k), &n)) break;
        s_row_index[s_row_count++] = k;
        const bool on = k == s_sel;
        const unsigned checks = n.checks_open + n.checks_done;
        char named[LS_NOTE_TITLE + 24];
        const char *title = sq_title(n.title, named, sizeof(named));
        snprintf(t, sizeof(t), "%.*s", ls_fit_words(title, r.w - (checks ? 13 : 4)), title);
        tui_put_str(sf, r, r.x + 2, y, t, SQ_BRIGHT(on ? TUI_CYAN : TUI_WHITE));
        if (checks) {
            snprintf(t, sizeof(t), "%u of %u", n.checks_done, checks);
            tui_put_str(sf, r, r.x + r.w - 2 - (int)strlen(t), y, t, SQ_BRIGHT(n.checks_open ? TUI_YELLOW : TUI_GREEN));
        }
        const time_t made = made_at(&n);
        sq_date(when, sizeof(when), made, true);
        if (made && strcmp(when, title)) tui_put_str(sf, r, r.x + 2, y + 1, when, LS_ATTR_DIM);
        sq_badges(sf, r, r.x + 20, y + 1, &n);
        if (on) for (int j = 0; j < 2; j++) tui_put_char(sf, r, r.x, y + j, '|', SQ_BRIGHT(TUI_CYAN));
    }
    sq_place(sf, r, s_first, total, rows, TUI_CYAN);
    /* Where they were written, round the picked one, or what the picked one is. */
    const int top = r.y + r.h + (room - r.h > 9);
    s_places = (tui_rect){0};
    if (top + 5 > r.y + room) { ls_map_preview_leave(); return; }
    const tui_rect in = tui_rect_make(a.x + 1, top, a.w - 2, r.y + room - top);
    double la, lo;
    char far[24] = "";
    if (has && !at.has_place)      /* the map stays with a note that has a place */
        for (int i = 0; i < total; i++) if (ls_notes_at(visible_index(i), &n) && n.has_place) { at.lat = n.lat; at.lon = n.lon; at.has_place = true; far[0] = 1; break; }
    if (!has || !at.has_place) { ls_map_preview_leave(); return; }
    if (far[0]) far[0] = 0;
    else if (fresh_place(&la, &lo)) sq_far(far, sizeof(far), la, lo, at.lat, at.lon);
    sq_rule(sf, in, top, "WHERE", far, TUI_GREEN);
    s_places = tui_rect_make(in.x, top + 1, in.w, in.h - 1);
    map_under(sf, s_places, at.lat, at.lon);
    if (s_places.h >= 6 && s_chart.on && draw_chart(sf, s_places, NULL)) return;
    s_chart.on = false;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < total; i++) {
            int px, py;
            if ((i == s_sel) != (pass == 1) || !ls_notes_at(visible_index(i), &n) || !n.has_place ||
                !ls_map_preview_point(n.lat, n.lon, s_places, &px, &py)) continue;
            tui_put_char(sf, s_places, px, py, pass ? '@' : 'o', SQ_BRIGHT(pass ? TUI_CYAN : TUI_YELLOW));
        }
}

static void sq_read(tui_surface *sf, tui_rect a)
{
    const bool armed = s_trash_armed_us && esp_timer_get_time() - s_trash_armed_us < 4000000;
    const ls_btn_t deck[] = {{"EDIT", NULL, 'e', false, false}, {"MAP", "PLACE", 'm', false, !s_info.has_place},
                             {"GO TO", "COMPASS", 'g', false, !s_info.has_place}, {"TRASH", NULL, 't', armed, false},
                             {"BACK", "LIST", 'b', false, false}};
    sq_deck(sf, a, deck, 5);
    double la, lo;
    char far[24] = "on the compass", much[24], trashed[LS_NOTE_TITLE + 24];
    if (s_info.checks_open + s_info.checks_done) snprintf(much, sizeof(much), "%u left to do", s_info.checks_open);
    else snprintf(much, sizeof(much), "%d letters", s_tb.len);
    if (s_info.has_place && fresh_place(&la, &lo)) sq_far(far, sizeof(far), la, lo, s_info.lat, s_info.lon);
    if (armed) sq_foot(sf, a, 0, 1, 't', "MOVE TO TRASH", sq_title(s_info.title, trashed, sizeof(trashed)), TUI_RED);
    else {
        sq_foot(sf, a, 0, s_info.has_place ? 2 : 1, 'e', "EDIT", s_tb.dirty ? "saving" : much, TUI_CYAN);
        if (s_info.has_place) sq_foot(sf, a, 1, 2, 'g', "GO TO", far, TUI_GREEN);
    }
    const int end = a.y + a.h - 4 - sq_trouble(sf, a, a.y + a.h - 5);
    s_read_area = tui_rect_make(a.x + 2, a.y + 1, a.w - 5, end - a.y - 1);
}

/* The text and its caret, in s_text_area. */
static bool edit_text(tui_surface *sf)
{
    const int w = s_text_area.w, rows = s_text_area.h;
    if (w < 4 || rows < 1) return false;
    ls_textbuf_keep_visible(&s_tb, w, rows);
    /* Draw by visual row, colouring a data line's tag so the raw text still
       reads as what it is. */
    int start = ls_textbuf_row_start(&s_tb, w, s_tb.scroll);
    for (int r = 0; r < rows && start <= s_tb.len; r++) {
        int end, next = ls_textbuf_line(s_text, s_tb.len, start, w > 1 ? w - 1 : 1, &end);
        const bool line_start = start == 0 || s_text[start - 1] == '\n';
        uint8_t attr = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
        if (line_start && s_text[start] == '#') attr = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
        else if (line_start && s_text[start] == '>') attr = ls_ink_hue(TUI_ATTR(tag_hue(s_text + start + 2) | TUI_BRIGHT, TUI_BLACK));
        char when[24];
        if (line_start && end - start == 20 && sq_utc(s_text + start)) {      /* the stamp: the file has it in full */
            sq_date(when, sizeof(when), sq_utc(s_text + start), true);
            tui_put_str(sf, s_text_area, s_text_area.x, s_text_area.y + r, when, SQ_INK(TUI_WHITE));
        } else
        for (int i = start; i < end; i++)
            tui_put_char(sf, s_text_area, s_text_area.x + i - start, s_text_area.y + r, s_text[i], attr);
        if (next == start || (next >= s_tb.len && end >= s_tb.len)) break;
        start = next;
    }
    int crow, ccol;
    ls_textbuf_locate(&s_tb, w, &crow, &ccol);
    const bool blink = true;   /* steady caret: nothing blinks on a timer */
    if (crow >= s_tb.scroll && crow < s_tb.scroll + rows && blink) {
        const int cx = s_text_area.x + ccol, cy = s_text_area.y + crow - s_tb.scroll;
        const char under = s_tb.cursor < s_tb.len && s_text[s_tb.cursor] != '\n' ? s_text[s_tb.cursor] : ' ';
        tui_put_char(sf, s_text_area, cx, cy, under, ls_ink(LS_INK_SELECT, TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT)));
    }
    return true;
}

static void draw_edit(tui_surface *sf, tui_rect a)
{
    if (ls_tui_is_square()) {
        const ls_btn_t deck[] = {{"KEYS", s_dock ? "ON" : "OFF", 'k', dock_shown(), ls_keypad_present()}};
        sq_deck(sf, a, deck, 1);
        const int dock = dock_shown() ? ls_keydock_height(a) : 1, ky = a.y + a.h - dock - 4;
        s_dock_area = tui_rect_make(a.x, a.y + a.h - dock, a.w, dock_shown() ? dock : 0);
        const tui_rect keys = tui_rect_make(a.x + 1, ky, a.w - 2, 4);
        s_key_do[0] = 's';
        sq_slot(sf, keys, 2, 0, &s_key[0], "DONE", s_save_ticket ? "saving" : s_tb.dirty ? "not saved yet" : "saved", TUI_GREEN, false);
        s_key_do[1] = 'i';
        sq_slot(sf, keys, 2, 1, &s_key[1], "INSERT", "live data", TUI_MAGENTA, false);
        s_text_area = tui_rect_make(a.x + 2, a.y + 1, a.w - 4, ky - a.y - 1 - sq_trouble(sf, a, ky - 1));
        edit_text(sf);
        if (dock_shown()) ls_keydock_draw(sf, s_dock_area);
        return;
    }
    ls_btn_t buttons[] = {{"DONE", s_tb.dirty ? "SAVE" : "SAVED", 's', false, false},
                          {"INSERT", "DATA", 'i', false, false},
                          {"KEYS", ls_keypad_present() ? "KB ON" : s_dock ? "ON" : "OFF", 'k',
                           dock_shown(), ls_keypad_present()}};
    const int bar_h = keys_bar(sf, a, buttons, 3);
    if (ls_dui_desk()) a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 1);
    tui_rect body = tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h - foot_h());
    int dock_h = dock_shown() ? ls_keydock_height(body) : 0;
    s_dock_area = tui_rect_make(body.x, body.y + body.h - dock_h, body.w, dock_h);
    tui_rect panel = tui_rect_make(body.x, body.y, body.w, body.h - dock_h);
    panel_frame(sf, panel, s_new ? "NEW NOTE" : "EDIT", TUI_GREEN);
    s_text_area = tui_rect_make(panel.x + 2, panel.y + 1, panel.w - 4, panel.h - 2);
    if (!edit_text(sf)) return;
    if (dock_h) ls_keydock_draw(sf, s_dock_area);
    char foot[100];
    snprintf(foot, sizeof(foot), "%s  %d/%d bytes", s_feedback[0] ? s_feedback : (s_tb.dirty ? "unsaved changes" : ls_notes_status()),
             s_tb.len, LS_NOTE_TEXT_MAX - 1);
    foot_line(sf, a, foot);
}
static void draw_map(tui_surface *sf, tui_rect a)
{
    if (ls_tui_is_square()) {
        double la, lo;
        const char *trouble = ls_map_status();
        char t[64];
        ls_map_get_center(&la, &lo);
        sq_foot(sf, a, 0, 4, 's', "SAVE PNG", s_png_ticket ? "saving" : ls_map_render_busy() ? "drawing" : "to note", TUI_GREEN);
        sq_foot(sf, a, 1, 4, '-', "-", "out", TUI_CYAN);
        sq_foot(sf, a, 2, 4, '+', "+", "in", TUI_CYAN);
        sq_foot(sf, a, 3, 4, 'h', "HERE", "GPS", TUI_YELLOW);
        s_map_area = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 5);
        ls_map_preview(sf, s_map_area, la, lo);
        int x, y;
        if (ls_map_preview_point(la, lo, s_map_area, &x, &y)) tui_put_char(sf, s_map_area, x, y, '+', SQ_BRIGHT(TUI_RED));
        snprintf(t, sizeof(t), "%.5f, %.5f  zoom %d", la, lo, ls_map_zoom());
        if (trouble) snprintf(t, sizeof(t), "%.42s", trouble);
        if (!sq_trouble(sf, a, a.y + a.h - 5)) tui_put_str(sf, a, a.x + 2, a.y + a.h - 5, t, SQ_INK(TUI_WHITE));
        return;
    }
    ls_btn_t buttons[] = {{"SAVE", "PICTURE", 's', false, ls_map_render_busy()}, {"ZOOM", "-", '-', false, false},
                          {"ZOOM", "+", '+', false, false}, {"HERE", "GPS", 'h', false, false},
                          {"CANCEL", NULL, 'x', false, false}};
    const int bar_h = keys_bar(sf, a, buttons, 5);
    if (ls_dui_desk()) a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 1);
    tui_rect box = tui_rect_make(a.x + 1, a.y + bar_h + 1, a.w - 2, a.h - bar_h - 3);
    if (ls_tui_compact()) box = ls_dui_glass(sf, tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h));
    s_map_area = box;
    double lat, lon; ls_map_get_center(&lat, &lon);
    note_map(sf, box, lat, lon);
    char line[100];
    /* ls_map_status() is NULL when the map is fine; a NULL under %s took the
       board down on the first finished frame. */
    const char *why = ls_map_status();
    snprintf(line, sizeof(line), "%.5f, %.5f  z%d  %s", lat, lon, ls_map_zoom(),
             ls_map_render_busy() ? "drawing..." : why ? why : "ready");
    foot_line(sf, a, s_feedback[0] ? s_feedback : line);
}

/* The key row names this view's keys: the list's N and F type letters in
   the editor, and F1 there goes HOME from the list. */
static const char *const HINT[] = {
    "N new  F find  ENTER open  P places  J kept  M options",
    "E edit  M map  G go to  T trash  SPACE next item  ESC list",
    "F1 insert  F2 save  F5 F6 page  ESC done",
    "Arrows pan  - + zoom  S save picture  H here  ESC back",
    "N next  ENTER open  - + zoom  ESC list"};
static EXT_RAM_BSS_ATTR char s_hint[64];
static void draw(tui_surface *sf, tui_rect a)
{
    poll_saves();
    if (ls_app_take_page(LS_APP_PAGE_KEPT)) kept_set(true);
    if (ls_tui_is_square()) {
        memset(s_key, 0, sizeof(s_key));
        memset(s_tab, 0, sizeof(s_tab));
        if (s_kept || s_view == V_LIST) {
            const ls_btn_t opt = {"OPTIONS", NULL, 'm', false, false};
            static const char *const PAGE[2] = {"NOTES", "KEPT"};
            sq_tabs(sf, a, PAGE, 2, s_kept, NULL, s_tab);
            ls_btn_bar_raised_slot(sf, tui_rect_make(a.x, a.y, a.w, 0), &opt, 1, -1, LS_BTN_SLOT_QUICK);
            if (s_kept) {
                snprintf(s_hint, sizeof(s_hint), "J notes  M options");
                ls_scr_journal.draw(sf, tui_rect_make(a.x, a.y + SQ_TAB_ROWS, a.w, a.h - SQ_TAB_ROWS));
                return;
            }
            snprintf(s_hint, sizeof(s_hint), "%s", HINT[V_LIST]);
            sq_list(sf, a);
            return;
        }
    }
    if (s_kept || s_view == V_LIST) {
        const ls_btn_t pages[] = {
            {s_kept ? "NOTES" : "KEPT", NULL, 'j', false, false},
            {"OPTIONS", NULL, 'm', false, false},
        };
        if (!ls_dui_desk()) a = ls_btn_page_bar(sf, a, pages);
        else if (s_kept) {            /* a desk window: the journal's own menu is on top, the way back under it */
            ls_btn_page_bar(sf, tui_rect_make(a.x + 1, a.y + a.h - 1, a.w - 2, 1), pages);
            a.h--;
        }
    }
    if (s_kept) {
        snprintf(s_hint, sizeof(s_hint), "J notes  M options  ENTER read");
        ls_scr_journal.draw(sf, a);
        return;
    }
    {   /* each view has its own buttons: a focus left on the last view's BACK made ENTER dead here */
        static int drawn = -1;
        if ((int)s_view != drawn) { button_focus = -1; drawn = (int)s_view; }
        snprintf(s_hint, sizeof(s_hint), "%s", HINT[s_view]);
    }
    if (a.h < 16 || a.w < 30) {
        ls_panel_box(sf, a, NULL, TUI_CYAN);
        tui_put_str(sf, a, a.x + 1, a.y + 1, "Enlarge the pane", LS_ATTR_DIM);
        return;
    }
    if (s_view == V_EDIT && s_tb.dirty && esp_timer_get_time() - s_last_edit_us > AUTOSAVE_US) save_now();
    /* A tick made while the last tick was still saving: save it now. */
    if (s_view == V_READ && s_tb.dirty && s_loaded && !s_save_ticket && !s_trash_ticket &&
        esp_timer_get_time() - s_last_edit_us > 1000000) save_now();   /* a second apart, so a failing card is not hammered */
#if LS_TUI_HAS_COMPACT
    s_desk = false;
#endif
    const bool had_map = s_first_map;
    s_first_map = false;
    switch (s_view) {
    case V_LIST: draw_list(sf, a); break;
    case V_READ: draw_read(sf, a); break;
    case V_EDIT: draw_edit(sf, a); break;
    case V_MAP:  draw_map(sf, a); break;
    case V_PLACES: draw_places(sf, a); break;
    }
    if (had_map && !s_first_map && s_view != V_READ) ls_map_preview_leave();
#if LS_TUI_HAS_COMPACT
    if (s_desk) ls_dui_keys_popup(sf, a, &s_dkeys);
#endif
}

/* ---------------------------------------------------------------- input -- */

static void filter_done(const char *text) { snprintf(s_filter, sizeof(s_filter), "%s", text); ls_notes_search(s_filter); s_sel = s_first = 0; s_free = false; }

static void toggle_check_at(int offset)
{
    if (s_trash_ticket) { say(LS_TEXT(t_scr_notes_moving_note_please_wait, "Moving note; please wait")); return; }
    if (offset < 0 || offset + 5 > s_tb.len || strncmp(s_text + offset, "- [", 3)) return;
    char *mark = s_text + offset + 3;
    if (*mark == ' ') *mark = 'x'; else if (*mark == 'x' || *mark == 'X') *mark = ' '; else return;
    s_tb.dirty = true; s_tb.len = (int)strlen(s_text);
    save_now();
    ls_notes_summarize(s_text, &s_info);
}

static bool page_key(char ch);
static void list_action(int i)
{
    s_feedback[0] = 0;
    if (i == 0) new_note();
    else if (i == 1) {
        if (s_filter[0]) { s_filter[0] = 0; ls_notes_search(""); s_sel = s_first = 0; s_free = false; }
        else ls_keyboard_open("FIND IN EVERY NOTE", "", sizeof(s_filter) - 1, filter_done);
    } else if (i == 2) { int idx = visible_index(s_sel); if (idx >= 0) open_note(idx); }
    else if (i == 3) { if (places()) { ls_note_info_t n; const int idx = visible_index(s_sel); s_view = V_PLACES; if (idx >= 0 && ls_notes_at(idx, &n) && n.has_place) ls_map_center(n.lat, n.lon); else place_step(1); } }
    else if ((i == 4 || i == 5) && ls_tui_compact()) (void)page_key(i == 4 ? 'j' : 'm');
}

static void read_action(int i)
{
    if (s_trash_ticket) { say(LS_TEXT(t_scr_notes_moving_note_please_wait, "Moving note; please wait")); return; }
    s_feedback[0] = 0;
    if (i == 0) edit_note();
    else if (i == 1 && s_info.has_place && can_replace()) { ls_map_center(s_info.lat, s_info.lon); ls_app_open_id("map"); }
    else if (i == 2 && s_info.has_place && can_replace()) {
        char named[LS_NOTE_TITLE + 24];
        ls_compass_set_target(s_info.lat, s_info.lon, sq_title(s_info.title, named, sizeof(named)));
        ls_app_open_id("compass");
    } else if (i == 3 && can_replace()) {
        const int64_t now = esp_timer_get_time();
        if (s_trash_armed_us && now - s_trash_armed_us < 4000000) {
            if (ls_notes_trash_tracked(s_info.stem, &s_trash_ticket)) say(LS_TEXT(t_scr_notes_moving_to_notes_trash, "Moving to notes/trash..."));
            s_trash_armed_us = 0;
        } else s_trash_armed_us = now;
    } else if (i == 4 && can_replace()) { s_view = V_LIST; s_loaded = false; }
}

static void edit_action(int i)
{
    s_feedback[0] = 0;
    if (i == 0) leave_editor();
    else if (i == 1) open_insert();
    else if (i == 2 && !ls_keypad_present()) s_dock = !s_dock;
}

static void map_action(int i)
{
    s_feedback[0] = 0;
    if (s_png_ticket) { say(LS_TEXT(t_scr_notes_picture_saving_please_wait, "Picture saving; please wait")); return; }
    if (i == 0) save_map_picture();
    else if (i == 1) ls_map_zoom_by(-1);
    else if (i == 2) ls_map_zoom_by(1);
    else if (i == 3) { double lat, lon; if (fresh_place(&lat, &lon)) ls_map_center(lat, lon); else say("No GPS fix"); }
    else if (i == 4) { s_view = V_EDIT; ls_map_center(s_map_lat, s_map_lon); }
}

static void action(int i)
{
    switch (s_view) {
    case V_LIST: list_action(i); break;
    case V_READ: read_action(i); break;
    case V_EDIT: edit_action(i); break;
    case V_MAP:  map_action(i); break;
    case V_PLACES: places_action(i); break;
    }
}

static bool edit_key(ls_tk_t k, char ch)
{
    const int w = s_text_area.w > 1 ? s_text_area.w : 40, rows = s_text_area.h > 0 ? s_text_area.h : 10;
    bool edited = false;
    switch (k) {
    case LS_TK_CHAR:      edited = ls_textbuf_insert_char(&s_tb, ch); if (!edited) say("The note is full"); break;
    case LS_TK_ENTER:     edited = ls_textbuf_insert_char(&s_tb, '\n'); break;
    case LS_TK_BACKSPACE: edited = ls_textbuf_backspace(&s_tb); break;
    case LS_TK_TAB:       edited = ls_textbuf_insert(&s_tb, "  "); break;
    case LS_TK_LEFT:      ls_textbuf_move(&s_tb, LS_TB_LEFT, w, rows); break;
    case LS_TK_RIGHT:     ls_textbuf_move(&s_tb, LS_TB_RIGHT, w, rows); break;
    case LS_TK_UP:        ls_textbuf_move(&s_tb, LS_TB_UP, w, rows); break;
    case LS_TK_DOWN:      ls_textbuf_move(&s_tb, LS_TB_DOWN, w, rows); break;
    case LS_TK_F5:        ls_textbuf_move(&s_tb, LS_TB_PAGE_UP, w, rows); break;
    case LS_TK_F6:        ls_textbuf_move(&s_tb, LS_TB_PAGE_DOWN, w, rows); break;
    case LS_TK_F1:        open_insert(); break;
    case LS_TK_F2:        save_now(); break;
    case LS_TK_ESC:       leave_editor(); break;
    default: return false;
    }
    if (edited) { s_done_requested = false; s_last_edit_us = esp_timer_get_time(); s_feedback[0] = 0; }
    return true;
}

static void options_open(void);

static void options_done(int i)
{
    if (i == 0) { ls_app_open_id("compass"); return; }
    kept_set(true);
    ls_notes_kept_options();
    ls_picker_back(options_open);
}

static void options_open(void)
{
    ls_picker_open("OPTIONS", options_done);
    ls_picker_add("COMPASS", "Open the compass"); ls_picker_as(LS_PICK_OPEN);
    ls_picker_add("KEPT ACTIONS", "Record, edit, export"); ls_picker_as(LS_PICK_OPEN);
    if (s_kept) ls_picker_select(1);
}

static bool page_key(char ch)
{
    if (ch == 'j' || ch == 'J') { kept_set(!s_kept); button_focus = -1; return true; }
    if (ch == 'm' || ch == 'M') { options_open(); return true; }
    return false;
}

static bool key(ls_tk_t k, char ch)
{
    if (s_kept && ls_scr_journal.key(k, ch)) return true;
    if (s_kept || s_view == V_LIST) {
        if (k == LS_TK_CHAR && !(ls_tui_input_mods() & (LS_IMOD_CTRL | LS_IMOD_ALT)) &&
            page_key(ch)) return true;
    }
    if (s_kept) {
        if (k == LS_TK_ESC || k == LS_TK_BACKSPACE) { kept_set(false); return true; }
        return false;
    }
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int r = ls_dui_keys_key(&s_dkeys, k, ch);
        if (r >= 0) { action(r); return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    if (s_view == V_EDIT) {
        if (k == LS_TK_CHAR || k == LS_TK_ENTER || k == LS_TK_BACKSPACE || k == LS_TK_TAB ||
            k == LS_TK_LEFT || k == LS_TK_RIGHT || k == LS_TK_UP || k == LS_TK_DOWN ||
            k == LS_TK_ESC || k == LS_TK_F1 || k == LS_TK_F2 || k == LS_TK_F5 || k == LS_TK_F6)
            return edit_key(k, ch);
        return false;
    }
    if (s_view == V_MAP && (k == LS_TK_LEFT || k == LS_TK_RIGHT || k == LS_TK_UP || k == LS_TK_DOWN)) {
        if (!s_png_ticket) ls_map_pan(k == LS_TK_LEFT ? -40 : k == LS_TK_RIGHT ? 40 : 0,
                                    k == LS_TK_UP ? -40 : k == LS_TK_DOWN ? 40 : 0);
        s_feedback[0] = 0; button_focus = -1; return true;
    }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT || k == LS_TK_TAB)
        return ls_btn_navigate(k, &button_slot, &button_focus, false);
    if (s_view == V_READ && k == LS_TK_ENTER && button_focus < 0 && s_check >= 0) {
        toggle_check_at(s_check); return true;
    }
    if (k == LS_TK_ENTER && button_focus >= 0) { if (ls_btn_enabled(0, button_focus)) action(button_focus); return true; }
    if (k == LS_TK_UP || k == LS_TK_DOWN) button_focus = -1;
    if (s_view == V_MAP) {
        if (k == LS_TK_BACKSPACE || k == LS_TK_ESC) { map_action(4); return true; }
        if (k == LS_TK_CHAR) { const char *p = strchr("s-+hx", ch); if (p) { map_action((int)(p - "s-+hx")); return true; } }
        return false;
    }
    if (s_view == V_PLACES) {
        if (k == LS_TK_BACKSPACE || k == LS_TK_ESC) { places_action(4); return true; }
        if (k == LS_TK_UP || k == LS_TK_DOWN) { place_step(k == LS_TK_UP ? -1 : 1); return true; }
        if (k == LS_TK_ENTER) { places_action(0); return true; }
        if (k == LS_TK_CHAR) { const char *p = strchr("on-+b", tolower((unsigned char)ch)); if (p && *p) { places_action((int)(p - "on-+b")); return true; } }
        return false;
    }
    if (s_view == V_READ) {
        if (k == LS_TK_CHAR && ch == ' ') {
            int next = -1;
            for (int i = s_check + 1; i + 5 <= s_tb.len; i++)
                if ((i == 0 || s_text[i - 1] == '\n') && !strncmp(s_text + i, "- [", 3)) { next = i; break; }
            if (next < 0 && s_check >= 0) { s_check = -1; return key(k, ch); }
            s_check = next;
            if (next >= 0) {
                int rows = 0; bool map = false;
                for (const char *line = s_text; line < s_text + next;) {
                    const char *eol = strchr(line, '\n');
                    int n = eol ? (int)(eol - line) : (int)strlen(line);
                    rows += draw_line(NULL, s_read_area, 0, 0, s_read_area.w, line, n);
                    if (!map && !strncmp(line, "> MAP ", 6)) { rows += MAP_ROWS; map = true; }
                    if (!eol) break;
                    line = eol + 1;
                }
                s_read_scroll = rows;
                button_focus = -1;
                say(LS_KEYS(LS_TEXT(t_scr_notes_enter_ticks_selected_item, "ENTER ticks selected item; SPACE selects next"), "Tap an item to tick it"));
            }
            return true;
        }
        if (k == LS_TK_UP) { if (s_read_scroll) s_read_scroll--; return true; }
        if (k == LS_TK_DOWN) { if (s_read_scroll + s_read_area.h < s_read_rows) s_read_scroll++; return true; }
        if (k == LS_TK_BACKSPACE || k == LS_TK_ESC) { read_action(4); return true; }
        if (k == LS_TK_CHAR) { const char *p = strchr("emgtb", tolower((unsigned char)ch)); if (p) { read_action((int)(p - "emgtb")); return true; } }
        return false;
    }
    const int total = visible_count();
    if (k == LS_TK_UP) { s_free = false; if (s_sel) s_sel--; return true; }
    if (k == LS_TK_DOWN) { s_free = false; if (s_sel + 1 < total) s_sel++; return true; }
    if (k == LS_TK_ENTER) { list_action(2); return true; }
    if (k == LS_TK_CHAR) { const char *p = strchr("nfop", tolower((unsigned char)ch)); if (p && *p) { list_action((int)(p - "nfop")); return true; } if (tolower((unsigned char)ch) == 'c') { ls_app_open_id("compass"); return true; } }
    if (k == LS_TK_ESC && (s_filter[0] || s_day)) { if (s_filter[0]) list_action(1); s_day = 0; s_sel = s_first = 0; return true; }
    return false;
}

/* On the square face every tap does the one thing under it. */
static bool sq_touch(int col, int row)
{
    static const char *const DO[] = {"nfoc", "emgtb", "sik", "s-+hx"};
    static const char *const DECK[] = {"fc", "emgtb", "k", ""};
    const int b = ls_btn_hit(col, row);
    char what = b >= 0 && b < (int)strlen(DECK[s_view]) ? DECK[s_view][b] : 0;
    for (int i = 0; i < 4 && !what; i++) if (tui_rect_contains(s_key[i], col, row)) what = s_key_do[i];
    const char *p = what ? strchr(DO[s_view], what) : NULL;
    if (what == 'L' || what == 'G' || what == 'R') { sq_start(what); return true; }
    if (p) { action((int)(p - DO[s_view])); return true; }
    if (row >= LS_DECK_ROW) return false;
    if (s_view == V_LIST) {
        if (ls_open_key_hit(col, row)) { s_free = false; open_note(visible_index(s_sel)); return true; }
        if (tui_rect_contains(s_list_area, col, row)) {
            if (ls_slide_pick_tap_is_lift(&s_drag)) return true;
            const int r = (row - s_list_area.y) / 2;
            if (r >= s_row_count) return true;
            s_sel = s_row_index[r];
            s_free = false;
            open_note(visible_index(s_sel));
        } else if (tui_rect_contains(s_places, col, row)) {      /* the note written nearest there */
            int best = 25;
            ls_note_info_t n;
            for (int i = 0, x, y; i < visible_count(); i++) {
                if (!ls_notes_at(visible_index(i), &n) || !n.has_place || !place_point(n.lat, n.lon, s_places, &x, &y)) continue;
                const int d = abs(x - col) + 2 * abs(y - row);
                if (d < best) { best = d; s_sel = i; s_free = false; }
            }
        }
        return true;
    }
    if (s_view == V_READ) {
        const int r = row - s_read_area.y;
        if (!ls_drag_scroll_tap_is_lift(&s_read_drag) && r >= 0 && r < s_read_area.h && s_read_line_at[r] >= 0)
            toggle_check_at(s_read_line_at[r]);
        return true;
    }
    if (s_view == V_EDIT) {
        ls_tk_t k; char ch;
        if (dock_shown() && ls_keydock_touch(col, row, &k, &ch)) { if (k != LS_TK_NONE) edit_key(k, ch); return true; }
        if (tui_rect_contains(s_text_area, col, row)) {
            s_dock = true;
            s_tb.cursor = ls_textbuf_index_at(&s_tb, s_text_area.w, s_tb.scroll + row - s_text_area.y, col - s_text_area.x);
            s_tb.want_col = -1;
        }
        return true;
    }
    if (!s_png_ticket && tui_rect_contains(s_map_area, col, row))     /* the tapped place goes to the middle */
        ls_map_pan((col - s_map_area.x - s_map_area.w / 2) * 10, (row - s_map_area.y - s_map_area.h / 2) * 17);
    return true;
}

/* Sideways: the other page, the next note, or the map under the finger. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)col; (void)row;
    if (!s_kept && s_view == V_MAP) {
        if (!s_png_ticket) ls_map_pan(-dx * 10, -dy * 17);
        return true;
    }
    if (!dx) return false;
    if (s_kept && ls_scr_journal.swipe(dx, dy, col, row)) return true;
    if (s_kept || s_view == V_LIST) { kept_set(!s_kept); return true; }
    if (s_view != V_READ) return false;
    const int to = s_sel + (dx < 0 ? 1 : -1);
    if (to >= 0 && to < visible_count()) { s_sel = to; s_free = false; open_note(visible_index(to)); }
    return true;
}

static bool touch(int col, int row)
{
    if (ls_tui_is_square()) {
        for (int i = 0; i < 2; i++)
            if (tui_rect_contains(s_tab[i], col, row)) { kept_set(i == 1); return true; }
        if ((s_kept || s_view == V_LIST) && ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK) == 0) { options_open(); return true; }
        if (!s_kept) return sq_touch(col, row);
    }
    if (s_kept || (s_view == V_LIST && !ls_tui_compact())) {
        const int hit = ls_btn_hit_slot(col, row, LS_BTN_SLOT_QUICK);
        if (hit >= 0) return page_key(hit == 0 ? 'j' : 'm');
    }
    if (s_kept) return ls_scr_journal.touch(col, row);
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int r = ls_dui_keys_tap(&s_dkeys, col, row);
        if (r >= 0) { if (r < s_dkeys.n && !s_dkeys.off[r]) action(r); return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    const int b = ls_btn_hit(col, row);
    if (b >= 0) { action(b); return true; }
    if (s_view == V_LIST)
        for (int i = 0; i < 4; i++) if (tui_rect_contains(s_key[i], col, row)) {
            s_feedback[0] = 0;
            if (s_key_do[i] == 'n') list_action(0);
            else sq_start(s_key_do[i]);
            return true;
        }
    if (s_view == V_EDIT) {
        ls_tk_t k; char ch;
        if (dock_shown() && ls_keydock_touch(col, row, &k, &ch)) { if (k != LS_TK_NONE) edit_key(k, ch); return true; }
        if (col >= s_text_area.x && col < s_text_area.x + s_text_area.w &&
            row >= s_text_area.y && row < s_text_area.y + s_text_area.h) {
            s_tb.cursor = ls_textbuf_index_at(&s_tb, s_text_area.w, s_tb.scroll + row - s_text_area.y, col - s_text_area.x);
            s_tb.want_col = -1;
        }
        return true;
    }
    if (s_view == V_MAP && !s_png_ticket) {
        int dx = col - (s_map_area.x + s_map_area.w / 2);
        int dy = row - (s_map_area.y + s_map_area.h / 2);
        if (col >= s_map_area.x && col < s_map_area.x + s_map_area.w &&
            row >= s_map_area.y && row < s_map_area.y + s_map_area.h) {
            if (abs(dx) * s_map_area.h > abs(dy) * s_map_area.w) ls_map_pan(dx < 0 ? -40 : 40, 0);
            else ls_map_pan(0, dy < 0 ? -40 : 40);
            s_feedback[0] = 0;
        }
        return true;
    }
    if (s_view == V_PLACES) { if (tui_rect_contains(s_map_area, col, row)) places_tap(col, row); return true; }
    if (s_view == V_LIST && s_cal.w && tui_rect_contains(s_cal, col, row)) {
        const int d = s_cal_first + (col - s_cal.x) / 2 * 7 + row - s_cal.y;
        s_day = s_day == d ? 0 : d;
        if (!visible_count()) s_day = 0;                /* a day with nothing on it lets go */
        s_sel = s_first = 0;
        return true;
    }
    if (s_view == V_READ) {
        if (ls_drag_scroll_tap_is_lift(&s_read_drag)) return true;   /* the end of a drag */
        const int r = row - s_read_area.y;
        if (r >= 0 && r < (int)(sizeof(s_read_line_at) / sizeof(s_read_line_at[0])) && s_read_line_at[r] >= 0 &&
            col < s_read_area.x + 4)
            toggle_check_at(s_read_line_at[r]);
        else if (r >= 0 && r < s_read_area.h) {
            int step = s_read_area.h > 2 ? s_read_area.h - 2 : 1;
            int max = s_read_rows > s_read_area.h ? s_read_rows - s_read_area.h : 0;
            s_read_scroll += r < s_read_area.h / 2 ? -step : step;
            if (s_read_scroll < 0) s_read_scroll = 0;
            if (s_read_scroll > max) s_read_scroll = max;
        }
        return true;
    }
    if (s_view == V_LIST && col >= s_list_area.x + s_list_area.w && col < s_list_area.x + s_list_area.w + 4 && row >= s_list_area.y && row < s_list_area.y + s_list_area.h) {
        int step = s_row_count > 1 ? s_row_count - 1 : 1;
        s_free = false;
        s_sel += row < s_list_area.y + s_list_area.h / 2 ? -step : step;
        int total = visible_count();
        if (s_sel < 0) s_sel = 0;
        if (s_sel >= total) s_sel = total ? total - 1 : 0;
        return true;
    }
    if (s_view == V_LIST && col >= s_list_area.x && col < s_list_area.x + s_list_area.w && row >= s_list_area.y) {
        if (ls_slide_pick_tap_is_lift(&s_drag)) return true;   /* the end of a drag, not a choice */
        s_free = false;
        const int r = (row - s_list_area.y) / 3;
        if (r >= 0 && r < s_row_count) {
            const int k = s_row_index[r];
            if (k == s_sel) { int idx = visible_index(k); if (idx >= 0) open_note(idx); }
            else s_sel = k;
        }
    }
    return true;
}

static void enter(void)
{
    button_focus = -1; button_slot = 0; s_feedback[0] = 0;
    ls_field_start(); ls_field_watch(true);
    ls_notes_start();
    poll_saves();
    if (s_view == V_MAP) s_view = V_EDIT;
    if (s_view == V_PLACES) s_view = V_LIST;
    s_day = 0;
}

static void leave(void)
{
    kept_set(false);
    if (s_tb.dirty || s_view == V_EDIT || s_view == V_MAP) save_now();
    ls_map_preview_leave();
    ls_field_watch(false);
}

const ls_tui_screen_t ls_scr_notes = {
    .name = "NOTES", .hint = s_hint,
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe,
};
