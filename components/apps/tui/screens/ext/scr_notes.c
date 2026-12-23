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
#include "../../ls_textbuf.h"
#include "../../ls_keydock.h"
#include "../../ls_keyboard.h"
#include "../../ls_picker.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_field.h"
#include "../../ls_app.h"
#include "../../ls_map.h"
#include "../../ls_compass_live.h"
#include "../../ls_motion.h"
#include "ls_keypad.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "core/ls_time.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "ls_textpack.h"

extern const ls_tui_screen_t ls_scr_journal;
void ls_notes_kept_enter(void);
void ls_notes_kept_options(void);

typedef enum { V_LIST, V_READ, V_EDIT, V_MAP } view_t;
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
static ls_drag_scroll_t s_drag, s_read_drag;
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

static bool matches(const ls_note_info_t *n)
{
    if (!s_filter[0]) return true;
    char a[LS_NOTE_TITLE], b[sizeof(s_filter)];
    size_t i;
    for (i = 0; n->title[i] && i < sizeof(a) - 1; i++) a[i] = (char)tolower((unsigned char)n->title[i]);
    a[i] = 0;
    for (i = 0; s_filter[i] && i < sizeof(b) - 1; i++) b[i] = (char)tolower((unsigned char)s_filter[i]);
    b[i] = 0;
    return strstr(a, b) != NULL;
}

/* Filtered position -> index into ls_notes. */
static int visible_count(void)
{
    int n = 0;
    ls_note_info_t info;
    for (int i = 0; ls_notes_at(i, &info); i++) if (matches(&info)) n++;
    return n;
}

static int visible_index(int k)
{
    ls_note_info_t info;
    for (int i = 0, n = 0; ls_notes_at(i, &info); i++)
        if (matches(&info) && n++ == k) return i;
    return -1;
}

static void stamp_of(const char *stem, char *out, size_t cap)
{
    /* "0012_2026-09-25T14-21-00Z" -> "2026-09-25 14:21" */
    const char *u = strchr(stem, '_');
    out[0] = 0;
    if (!u || strlen(u) < 17 || !isdigit((unsigned char)u[1])) return;
    snprintf(out, cap, "%.10s %.2s:%.2s", u + 1, u + 12, u + 15);
}

static bool fresh_place(double *lat, double *lon)
{
    ls_field_sample_t p;
    ls_field_sample_snapshot(&p);
    if (!p.gps_valid) return false;
    *lat = p.lat; *lon = p.lon;
    return true;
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
    say(LS_KEYS(LS_TEXT(t_scr_notes_arrows_tap_edges_pan, "Arrows/tap edges pan. TAB buttons."), "Tap the edges to pan."));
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
        const float field = sqrtf(p.imu.mx * p.imu.mx + p.imu.my * p.imu.my + p.imu.mz * p.imu.mz);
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
    ls_picker_add("Time", LS_TEXT(t_scr_notes_now_utc_when_the, "now, UTC when the clock is set"));
    ls_picker_add("GPS position", LS_TEXT(t_scr_notes_fix_altitude_accuracy, "fix, altitude, accuracy"));
    ls_picker_add("Heading", LS_TEXT(t_scr_notes_compass_magnetic_and_true, "compass, magnetic and true"));
    ls_picker_add("Map picture", LS_TEXT(t_scr_notes_saved_beside_the_note, "saved beside the note as PNG"));
    ls_picker_add("Sensors", LS_TEXT(t_scr_notes_motion_magnetic_field_temperature, "motion, magnetic field, temperature"));
    ls_picker_add("Checklist item", LS_TEXT(t_scr_notes_tap_it_in_the, "- [ ] tap it in the reader to tick"));
    ls_picker_add("Heading line", "## a section title");
    ls_picker_add("Divider", "---");
    const char *labels[6];
    s_radio_n = ls_note_radio_groups(s_radio_group, labels, 6);
    for (int k = 0; k < s_radio_n; k++) {
        char label[32]; snprintf(label, sizeof(label), "Radio: %s", labels[k]);
        ls_picker_add(label, LS_TEXT(t_scr_notes_what_that_radio_is, "what that radio is reporting now"));
    }
    if (!s_radio_n) ls_picker_add("Radio", LS_TEXT(t_scr_notes_no_radio_is_reporting, "no radio is reporting yet"));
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
static int draw_line(tui_surface *sf, tui_rect clip, int x, int y, int w, const char *line, int n)
{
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
        if (sf) tui_put_str(sf, clip, x, y, chip, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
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

/* The emblem: a page of the notebook with the pen beside it. The lines are
   lit for the notes on the card, up to three, so the picture is the count;
   the pen walks the lines only while the card is being read or written,
   because that is the one time the notebook is doing something by itself.
   Nothing else here moves. */
static void art(tui_surface *sf, tui_rect a, int x, int y, bool wide, int lines, bool busy)
{
    const uint8_t edge = TUI_ATTR(TUI_CYAN, TUI_BLACK), lit = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t pen = ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    static const char *const RULE[3] = { "~~~~~~~", "~~~~~~~", "~~~~" };
    const int n = wide ? 1 : 3;
    tui_put_str(sf, a, x, y, wide ? ".=========." : ".=========.", edge);
    for (int i = 0; i < n; i++) {
        tui_put_str(sf, a, x, y + 1 + i, "|         |", edge);
        tui_put_str(sf, a, x + 2, y + 1 + i, RULE[i], i < lines ? lit : LS_ATTR_FAINT);
    }
    tui_put_str(sf, a, x, y + 1 + n, "'========='", edge);
    const int at = busy ? ls_motion_phase(n, 900) : (lines ? (lines > n ? n : lines) - 1 : 0);
    tui_put_char(sf, a, x + 13, y + at, '/', pen);
    tui_put_char(sf, a, x + 12, y + 1 + at, '/', pen);
}

/* What the notebook holds and which note is under the cursor, before
   anything is opened. Returns the rows it took. */
static int list_header(tui_surface *sf, tui_rect a, int total)
{
    const bool wide = ls_tui_is_wide();
    const bool busy = ls_notes_scanning() || s_save_ticket || s_png_ticket || s_trash_ticket;
    const int count = ls_notes_count();
    art(sf, a, a.x + 1, a.y, wide, count, busy);
    const int tx = a.x + 16, tw = a.w - 17;
    const tui_rect clip = tui_rect_make(tx, a.y, tw > 0 ? tw : 0, wide ? 3 : 5);
    char s[96];
    if (ls_notes_scanning()) snprintf(s, sizeof(s), "reading the card...");
    else if (s_filter[0]) snprintf(s, sizeof(s), "%d of %d match \"%s\"", total, count, s_filter);
    else snprintf(s, sizeof(s), count == 1 ? "%d on the card" : "%d on the card", count);
    tui_put_str(sf, clip, tx, a.y, s, ls_notes_scanning() ? ls_ink(LS_INK_WARN, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK)) : LS_ATTR_DIM);
    ls_note_info_t n;
    const int idx = total ? visible_index(s_sel) : -1;
    if (idx >= 0 && ls_notes_at(idx, &n)) {
        tui_put_str(sf, clip, tx, a.y + 1, n.title, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        if (!wide) {
            char when[24];
            if (n.when[0]) snprintf(when, sizeof(when), "%s", n.when);
            else stamp_of(n.stem, when, sizeof(when));
            snprintf(s, sizeof(s), "%s%s%s%s", when[0] ? when : n.stem,
                     n.badges & LS_NOTE_HAS_GPS ? "  GPS" : "", n.badges & LS_NOTE_HAS_MAP ? "  MAP" : "",
                     n.badges & LS_NOTE_HAS_RADIO ? "  RADIO" : "");
            tui_put_str(sf, clip, tx, a.y + 2, s, LS_ATTR_DIM);
            tui_put_str(sf, clip, tx, a.y + 3, LS_HINT("OPEN reads it; ENTER too", "OPEN reads it"), LS_ATTR_DIM);
        }
    } else {
        tui_put_str(sf, clip, tx, a.y + 1, "A notebook for the field", TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        if (!wide) {
            tui_put_str(sf, clip, tx, a.y + 2, "NEW starts one. INSERT drops in", LS_ATTR_DIM);
            tui_put_str(sf, clip, tx, a.y + 3, "position, heading, map, radio", LS_ATTR_DIM);
        }
    }
    return wide ? 4 : 6;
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

static void draw_list(tui_surface *sf, tui_rect a)
{
    const int total = visible_count();
    if (s_sel >= total) s_sel = total ? total - 1 : 0;
    char find[48]; snprintf(find, sizeof(find), "%s", s_filter[0] ? s_filter : "ALL");
    /* COMPASS APP was the fourth key here; it is on HOME and still on C. */
    ls_btn_t buttons[] = {{"NEW", "NOTE", 'n', false, false}, {"FIND", find, 'f', s_filter[0] != 0, false},
                          {"OPEN", total ? "READ" : NULL, 'o', false, !total},
                          {"KEPT", NULL, 'j', false, false}, {"OPTIONS", NULL, 'm', false, false}};   /* desk: the page keys too */
    int bar_h = 0;
    if (ls_tui_compact()) {      /* the keys first, under the menu bar */
        const int kh = keys_bar(sf, a, buttons, 5);
        a = tui_rect_make(a.x + 1, a.y + kh, a.w - 2, a.h - kh - 1);
    }
    const int head_h = ls_dui_desk() ? 0 : list_header(sf, a, total);
    a = tui_rect_make(a.x, a.y + head_h, a.w, a.h - head_h);
    if (!ls_tui_compact()) {
    bar_h = ls_btn_raised_height(a, 3);
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, bar_h), buttons, 3, button_focus);
    }
    tui_rect panel = tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h - foot_h());
    char title[40];
    if (ls_dui_desk()) snprintf(title, sizeof(title), "Notes: %d on the card", ls_notes_count());
    else snprintf(title, sizeof(title), "%d SAVED", ls_notes_count());
    panel_frame(sf, panel, title, TUI_CYAN);
    s_list_area = tui_rect_make(panel.x + 2, panel.y + 2, panel.w - 8, panel.h - 3);
    const int per = 3, rows = s_list_area.h / per;
    s_row_count = 0;
    if (!total && ls_dui_desk()) {
#if LS_TUI_HAS_COMPACT
        ls_dui_empty(sf, s_list_area, ls_notes_scanning() ? "Reading the SD card..." : s_filter[0] ? "No note title matches."
                     : "Nothing on the card yet.", s_filter[0] ? NULL : "New starts one. Notes are plain text in /sdcard/notes.");
#endif
    } else if (!total) {
        const char *lines[] = { ls_notes_scanning() ? "Reading the SD card..." : s_filter[0] ? "No note title matches." :
                                "Nothing on the card yet.", "", "Notes are plain text files in",
                                "/sdcard/notes on the card." };
        for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); i++)
            tui_put_str(sf, panel, s_list_area.x, s_list_area.y + 1 + (int)i, lines[i], LS_ATTR_DIM);
    }
    if (rows > 0 && ls_drag_scroll(&s_drag, s_list_area, per, &s_first, total, rows)) s_free = true;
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
        tui_put_str(sf, panel, s_list_area.x + 1, y, n.title, band ? bd : TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
        char sub[120], when[24];
        if (n.when[0]) snprintf(when, sizeof(when), "%s", n.when);
        else stamp_of(n.stem, when, sizeof(when));
        snprintf(sub, sizeof(sub), "%s%s%s%s%s%s", when[0] ? when : n.stem,
                 n.badges & LS_NOTE_HAS_GPS ? "  GPS" : "", n.badges & LS_NOTE_HAS_MAP ? "  MAP" : "",
                 n.badges & LS_NOTE_HAS_RADIO ? "  RADIO" : "", n.badges & LS_NOTE_HAS_BEARING ? "  BEARING" : "",
                 n.badges & LS_NOTE_HAS_SENSORS ? "  SENSORS" : "");
        tui_put_str(sf, panel, s_list_area.x + 1, y + 1, sub, band ? bd : LS_ATTR_DIM);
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
    foot_line(sf, a, s_feedback[0] ? s_feedback : ls_notes_status());
}

static void draw_read(tui_surface *sf, tui_rect a)
{
    const bool armed = s_trash_armed_us && esp_timer_get_time() - s_trash_armed_us < 4000000;
    ls_btn_t buttons[] = {{"EDIT", NULL, 'e', false, false}, {"MAP", "PLACE", 'm', false, !s_info.has_place},
                          {"GO TO", "COMPASS", 'g', false, !s_info.has_place},
                          {armed ? "SURE?" : "TRASH", armed ? "TAP AGAIN" : NULL, 't', armed, false},
                          {"BACK", "LIST", 'b', false, false}};
    const int bar_h = keys_bar(sf, a, buttons, 5);
    if (ls_dui_desk()) a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 1);
    tui_rect panel = tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h - foot_h());
    panel_frame(sf, panel, NULL, TUI_CYAN);
    s_read_area = tui_rect_make(panel.x + 2, panel.y + 1, panel.w - 4, panel.h - 2);
    for (unsigned i = 0; i < sizeof(s_read_line_at) / sizeof(s_read_line_at[0]); i++) s_read_line_at[i] = -1;
    ls_drag_scroll(&s_read_drag, s_read_area, 1, &s_read_scroll, s_read_rows, s_read_area.h);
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
            if (row >= 0 && y0 + MAP_ROWS <= s_read_area.y + s_read_area.h) {
                tui_rect box = tui_rect_make(s_read_area.x, y0, s_read_area.w, MAP_ROWS);
#if LS_TUI_HAS_COMPACT
                if (ls_dui_desk()) ls_dui_art_ground(sf, box);     /* the map keeps its own inks in the well */
#endif
                ls_map_preview(sf, box, lat, lon);
                int px, py;
                if (ls_map_preview_point(lat, lon, box, &px, &py))
                    tui_put_char(sf, box, px, py, '+', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));   /* the map's own ink */
            } else {
                /* Drawn only whole: say what the blank rows are, or a short
                   landscape pane looks as if the note ended at > MAP. */
                const int top = y0 > s_read_area.y ? y0 : s_read_area.y;
                if (top < s_read_area.y + s_read_area.h && top < y0 + MAP_ROWS)
                    tui_put_str(sf, s_read_area, s_read_area.x + 2, top, "[ map picture: scroll to show it whole ]", LS_ATTR_DIM);
            }
            row += MAP_ROWS; total += MAP_ROWS;
        }
        if (!eol) break;
        line = eol + 1;
    }
    s_read_rows = total;
    if (!map_shown) ls_map_preview_leave();
    char foot[160];
    const unsigned done = s_info.checks_done, all = done + s_info.checks_open;
    if (s_feedback[0] || ls_tui_compact()) snprintf(foot, sizeof(foot), "%s", s_feedback[0] ? s_feedback : s_info.title);
    else if (all) snprintf(foot, sizeof(foot), "%u of %u ticked", done, all);
    else foot[0] = 0;
    foot_line(sf, a, foot);
}

static void draw_edit(tui_surface *sf, tui_rect a)
{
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
    const int w = s_text_area.w, rows = s_text_area.h;
    if (w < 4 || rows < 1) return;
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
    if (dock_h) ls_keydock_draw(sf, s_dock_area);
    char foot[100];
    snprintf(foot, sizeof(foot), "%s  %d/%d bytes", s_feedback[0] ? s_feedback : (s_tb.dirty ? "unsaved changes" : ls_notes_status()),
             s_tb.len, LS_NOTE_TEXT_MAX - 1);
    foot_line(sf, a, foot);
}

static void draw_map(tui_surface *sf, tui_rect a)
{
    ls_btn_t buttons[] = {{"SAVE", "PICTURE", 's', false, ls_map_render_busy()}, {"ZOOM", "-", '-', false, false},
                          {"ZOOM", "+", '+', false, false}, {"HERE", "GPS", 'h', false, false},
                          {"CANCEL", NULL, 'x', false, false}};
    const int bar_h = keys_bar(sf, a, buttons, 5);
    if (ls_dui_desk()) a = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 1);
    tui_rect box = tui_rect_make(a.x + 1, a.y + bar_h + 1, a.w - 2, a.h - bar_h - 3);
    if (ls_tui_compact()) box = ls_dui_glass(sf, tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h));
    s_map_area = box;
    double lat, lon; ls_map_get_center(&lat, &lon);
    ls_map_preview(sf, box, lat, lon);
    int px, py;
    if (ls_map_preview_point(lat, lon, box, &px, &py))
        tui_put_char(sf, box, px, py, '+', TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));   /* the map's own ink */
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
    "N new  F find  ENTER open  J kept  M options",
    "E edit  M map  G go to  T trash  SPACE next item  ESC list",
    "F1 insert  F2 save  F5 F6 page  ESC done",
    "Arrows pan  - + zoom  S save picture  H here  ESC back"};
static EXT_RAM_BSS_ATTR char s_hint[64];
static void draw(tui_surface *sf, tui_rect a)
{
    poll_saves();
    if (ls_app_take_page(LS_APP_PAGE_KEPT)) kept_set(true);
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
    switch (s_view) {
    case V_LIST: draw_list(sf, a); break;
    case V_READ: draw_read(sf, a); break;
    case V_EDIT: draw_edit(sf, a); break;
    case V_MAP:  draw_map(sf, a); break;
    }
#if LS_TUI_HAS_COMPACT
    if (s_desk) ls_dui_keys_popup(sf, a, &s_dkeys);
#endif
}

/* ---------------------------------------------------------------- input -- */

static void filter_done(const char *text) { snprintf(s_filter, sizeof(s_filter), "%s", text); s_sel = s_first = 0; s_free = false; }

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
        if (s_filter[0]) { s_filter[0] = 0; s_sel = s_first = 0; s_free = false; }
        else ls_keyboard_open("FIND BY TITLE", "", sizeof(s_filter) - 1, filter_done);
    } else if (i == 2) { int idx = visible_index(s_sel); if (idx >= 0) open_note(idx); }
    else if ((i == 3 || i == 4) && ls_tui_compact()) (void)page_key(i == 3 ? 'j' : 'm');
    else if (i == 3) ls_app_open_id("compass");
}

static void read_action(int i)
{
    if (s_trash_ticket) { say(LS_TEXT(t_scr_notes_moving_note_please_wait, "Moving note; please wait")); return; }
    s_feedback[0] = 0;
    if (i == 0) edit_note();
    else if (i == 1 && s_info.has_place && can_replace()) { ls_map_center(s_info.lat, s_info.lon); ls_app_open_id("map"); }
    else if (i == 2 && s_info.has_place && can_replace()) {
        ls_compass_set_target(s_info.lat, s_info.lon, s_info.title);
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
    if (i == 0) { list_action(3); return; }
    kept_set(true);
    ls_notes_kept_options();
    ls_picker_back(options_open);
}

static void options_open(void)
{
    ls_picker_open("OPTIONS", options_done);
    ls_picker_add("COMPASS", "Open the compass");
    ls_picker_add("KEPT ACTIONS", "Record, edit, export");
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
    if (k == LS_TK_CHAR) { const char *p = strchr("nfoc", tolower((unsigned char)ch)); if (p) { list_action((int)(p - "nfoc")); return true; } }
    return false;
}

static bool touch(int col, int row)
{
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
        if (ls_drag_scroll_tap_is_lift(&s_drag)) return true;   /* the end of a drag, not a choice */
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
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch,
};
