#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_radio_panel.h"
#include "../../ls_field.h"
#include "../../ls_motion.h"
#include "../../ls_keyboard.h"
#include "../../ls_picker.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_radio_select.h"
#include "../../ls_app.h"
#include "ls_mesh.h"
#include "../../ls_map.h"
#include "esp_attr.h"
#include "core/ls_time.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"
#include "scr_journal_desk.h"

static int button_focus=-1, button_slot;
EXT_RAM_BSS_ATTR static ls_field_state_t s;
EXT_RAM_BSS_ATTR static ls_journal_entry_t s_entry;
static char s_title[48], s_feedback[80];
static uint32_t s_edit_id;
static int s_selected, s_scroll;
static bool s_detail, s_sensors, s_rec_source, s_in_notes;
void ls_scr_journal_rec_view(void) { s_rec_source=true; s_sensors=true; }
static tui_rect s_list;
static bool s_touch_nav;
static ls_fresh_t newest;
static int s_scroll_max;
/* The first entry on screen: the page that holds the selection, unless a
   finger dragged the list, until a key or a tap moves the selection. */
static int s_first;
static bool s_free;
static ls_drag_scroll_t s_drag, s_text_drag;

static void feedback(bool ok) { snprintf(s_feedback, sizeof(s_feedback), "%s", ok ? "Queued; SD result appears below" : "Request not accepted; try again after pending save"); }
static void save_text(const char *text) { feedback(ls_field_note(s_edit_id, s_title, text)); }
static void title_done(const char *title)
{
    if (!title[0]) return;
    snprintf(s_title, sizeof(s_title), "%s", title);
    ls_keyboard_open("NOTE", "", LS_JOURNAL_TEXT - 1, save_text);
}
/* The radio behind what an entry attaches. The LoRa chip is two sources:
   the mesh's traffic while MeshCore runs, Labs' tuning otherwise. GPS is
   the entry with no radio: position and motion only. */
static ls_rsel_radio_t radio_of(ls_field_source_t f)
{
    switch (f) {
    case LS_FIELD_MESH: case LS_FIELD_LORA: return LS_RSEL_LORA;
    case LS_FIELD_RTL:    return LS_RSEL_SDR_RTL;
    case LS_FIELD_HACKRF: return LS_RSEL_SDR_HACKRF;
    case LS_FIELD_CC1101: return LS_RSEL_CC1101;
    case LS_FIELD_NRF24:  return LS_RSEL_NRF24;
    case LS_FIELD_NFC:    return LS_RSEL_NFC;
    case LS_FIELD_WIFI:   return LS_RSEL_WIFI;
    case LS_FIELD_BLE:    return LS_RSEL_BLE;
    default:              return LS_RSEL_GPS;
    }
}
static ls_field_source_t field_of(ls_rsel_radio_t r)
{
    switch (r) {
    case LS_RSEL_LORA: { ls_mesh_stats_t st; ls_mesh_get_stats(&st);
                         return st.running ? LS_FIELD_MESH : LS_FIELD_LORA; }
    case LS_RSEL_SDR_RTL:    return LS_FIELD_RTL;
    case LS_RSEL_SDR_HACKRF: return LS_FIELD_HACKRF;
    case LS_RSEL_CC1101:     return LS_FIELD_CC1101;
    case LS_RSEL_NRF24:      return LS_FIELD_NRF24;
    case LS_RSEL_NFC:        return LS_FIELD_NFC;
    case LS_RSEL_WIFI:       return LS_FIELD_WIFI;
    case LS_RSEL_BLE:        return LS_FIELD_BLE;
    default:                 return LS_FIELD_NONE;
    }
}
/* What is attached now is the field worker's, so it is the button's too. */
static ls_rsel_radio_t attached(void) { return radio_of(s.sample.source); }
static void source_done(ls_rsel_radio_t r)
{
    const bool ok = ls_field_source(field_of(r));
    if (!ok) ls_rsel_set(LS_RSEL_JOURNAL, attached());
    feedback(ok);
}
static void pick_source(void)
{
    if(s_rec_source) { LS_SNPUTS(t_scr_journal_rec_s_radio_above, s_feedback, sizeof(s_feedback), "REC's RADIO above changes the radio"); return; }
    ls_rsel_open(LS_RSEL_JOURNAL, source_done);
}
static void action(int i)
{
    s_feedback[0] = 0;
    if (i == 0) { s_edit_id = 0; ls_keyboard_open("NOTE TITLE", "", 47, title_done); }
    else if (i == 1) pick_source();
    else if (i == 2) feedback(ls_field_record(!s.recording));
    else if (i == 3) { s_sensors = !s_sensors; }
    else if (i == 4 && ls_field_entry(s_selected, &s_entry)) {
        s_edit_id = s_entry.id; snprintf(s_title, sizeof(s_title), "%s", s_entry.title);
        ls_keyboard_open("EDIT NOTE", s_entry.text, LS_JOURNAL_TEXT - 1, save_text);
    } else if (i == 5 && ls_field_entry(s_selected, &s_entry) && s_entry.sample.gps_valid) {
        ls_map_center(s_entry.sample.lat, s_entry.sample.lon);
        ls_app_open_id("map");
    }
}
static void sensors(tui_surface *sf, tui_rect a, const ls_field_sample_t *p)
{
    char line[100];
    snprintf(line, sizeof(line), "%s | %s", ls_field_source_name(p->source), p->radio_valid ? "data attached" : "no radio data");
    ls_kv(sf, a, 1, "RADIO", line, LS_ATTR_DIM);
    if(p->radio_valid && p->frequency) {
        snprintf(line,sizeof(line),"%.4f MHz",p->frequency/1e6);
        ls_kv(sf,a,2,"FREQ",line,LS_ATTR_DIM);
    }
    if (p->gps_valid) snprintf(line, sizeof(line), "%.6f %.6f", p->lat, p->lon);
    else snprintf(line, sizeof(line), "No fresh fix");
    ls_kv(sf, a, 3, "GPS", line, LS_ATTR_DIM);
    if(p->utc[0]) snprintf(line,sizeof(line),"%s",p->utc);
    else snprintf(line,sizeof(line),"uptime %.1f s",p->time_us/1e6);
    ls_kv(sf, a, 4, "TIME", line, LS_ATTR_DIM);
    snprintf(line, sizeof(line), "%s", p->imu_valid ? "9 axis sample attached" : "unavailable");
    ls_kv(sf, a, 6, "MOTION", line, LS_ATTR_DIM);
    if (p->imu_valid) {
        snprintf(line, sizeof(line), "%+.2f %+.2f %+.2f g", p->imu.ax, p->imu.ay, p->imu.az); ls_kv(sf, a, 7, "ACCEL", line, LS_ATTR_DIM);
        LS_SNPRINTF(t_scr_journal_1f_1f_1f_d, line, sizeof(line), "%+.1f %+.1f %+.1f d/s", p->imu.gx, p->imu.gy, p->imu.gz); ls_kv(sf, a, 8, "GYRO", line, LS_ATTR_DIM);
        LS_SNPRINTF(t_scr_journal_1f_1f_1f_ut, line, sizeof(line), "%+.1f %+.1f %+.1f uT", p->imu.mx, p->imu.my, p->imu.mz); ls_kv(sf, a, 9, "MAG", line, LS_ATTR_DIM);
        if (p->imu.mag_valid && isfinite(p->heading)) snprintf(line, sizeof(line), "%.0f magnetic", p->heading); else snprintf(line, sizeof(line), "not available");
        ls_kv(sf, a, 10, "HEADING", line, LS_ATTR_DIM);
        float length = sqrtf(p->imu.ax*p->imu.ax + p->imu.ay*p->imu.ay + p->imu.az*p->imu.az);
        if (a.h > 15) ls_bar(sf, a, 13, 2, a.w - 4, length / 2);
    }
    if (p->signal_valid) {
        if (p->frequency) snprintf(line, sizeof(line), "%.4f MHz  %.1f dBm", p->frequency / 1e6, p->rssi);
        else LS_SNPRINTF(t_scr_journal_1f_dbm_no_fixed, line, sizeof(line), "%.1f dBm; no fixed channel", p->rssi);
        ls_kv(sf, a, a.h - 3, "SIGNAL", line, LS_ATTR_DIM);
    }
}
static void text_rows(tui_surface *sf, tui_rect a, const char *text)
{
    int row = 0, col = 0, width = a.w;
    if (width < 1) return;
    int lines=1,used=0;
    for(const char *p=text;*p;p++){if(*p=='\n'||used>=width){lines++;used=0;if(*p=='\n')continue;}used++;}
    s_scroll_max=lines>a.h?lines-a.h:0;
    if(s_scroll>s_scroll_max)s_scroll=s_scroll_max;
    ls_drag_scroll(&s_text_drag,a,1,&s_scroll,lines,a.h);
    for (const char *p = text; *p; p++) {
        if (*p == '\n' || col >= width) { row++; col = 0; if (*p == '\n') continue; }
        if (row >= s_scroll && row < s_scroll + a.h)
            tui_put_char(sf, a, a.x + col, a.y + row - s_scroll, *p, LS_ATTR_DIM);
        col++;
    }
}
#if LS_TUI_HAS_COMPACT
/* In a desk window JOURNAL is laid out as a desktop program
   (scr_journal_desk.c), except while the live attachments are up or the
   handheld layout was asked for. */
static bool desk_layout(void) { return ls_tui_compact() && !ls_journal_desk_classic() && !s_sensors; }
int  ls_scr_journal_selected(void) { return s_selected; }
void ls_scr_journal_select(int index) { s_selected = index; }
void ls_scr_journal_action(int i) { action(i); }
const char *ls_scr_journal_feedback(void) { return s_feedback; }
const char *ls_scr_journal_radio(void)
{
    const ls_btn_t b = ls_rsel_button(LS_RSEL_JOURNAL);
    return b.value ? b.value : "";
}
#endif

static void draw(tui_surface *sf, tui_rect a)
{
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) {
        ls_field_snapshot(&s);
        s_detail = false;
        button_focus = -1;
        ls_journal_desk_draw(sf, a, &s);
        return;
    }
#endif
    if (a.h < 14 || a.w < 24) {
        ls_panel_box(sf, a, NULL, TUI_CYAN);
        tui_put_str(sf, a, a.x + 1, a.y + 1, "Enlarge the pane", LS_ATTR_DIM);
        return;
    }
    ls_field_snapshot(&s);
    s_touch_nav=a.w<90 && a.h>35;
    if(s_touch_nav){
        ls_btn_t nav[]={{"UP",s_detail?"SCROLL":"ENTRY",0,false,s_sensors || (s_detail?s_scroll==0:s_selected==0)},{"DOWN",s_detail?"SCROLL":"ENTRY",0,false,s_sensors || (s_detail?s_scroll>=s_scroll_max:s_selected+1>=s.journal_count)},{"BACK","LIST",0,false,!s_detail && !s_sensors}};
        ls_btn_bar_raised_slot(sf,tui_rect_make(a.x,a.y+a.h-5,a.w,5),nav,3,-1,LS_BTN_SLOT_WATERFALL);
        a.h-=5;
    }
    if (s_selected >= s.journal_count) s_selected = s.journal_count ? s.journal_count - 1 : 0;
    ls_btn_t buttons[] = {{"NEW", "NOTE", 'n', false, false}, ls_rsel_button(LS_RSEL_JOURNAL),
        {"RECORD", s.recording ? "ON" : "OFF", 'c', s.recording, false}, {"SENSORS", s_detail ? "ENTRY" : "LIVE", 'v', s_sensors, false},
        {"EDIT", NULL, 'e', false, !s.journal_count}, {"MAP", "ENTRY", 'g', false, !s.journal_count}};
    const int bar_h = s_in_notes ? 0 : ls_btn_raised_height(a, 6);
    if (!s_in_notes)
        ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, bar_h), buttons, 6, button_focus);
    tui_rect panel = tui_rect_make(a.x, a.y + bar_h, a.w, a.h - bar_h - 3);
    ls_panel_box(sf, panel, s_sensors ? (s_detail ? "ENTRY ATTACHMENTS" : "LIVE ATTACHMENTS") : s_in_notes ? "KEPT" : "JOURNAL", s.recording ? TUI_GREEN : TUI_CYAN);
    ls_motion_busy(sf,panel,s.recording);
    if (!s_sensors && !s_detail) {
        /* A rail of chips over the list: what is recording, what is
           attached, and how many entries there are - the state at a glance
           rather than three dim lines at the foot. */
        char chip[24];
        const tui_rect inner = tui_rect_make(panel.x + 1, panel.y, panel.w - 2, panel.h);   /* inside the frame */
        int cx = panel.x + 2;
        const int cy = panel.y + 1;
        cx = ls_radio_chip(sf, inner, cx, cy, s.record_errors ? "WRITE FAILED" : s.recording ? "RECORDING" : "IDLE",
                           s.recording || s.record_errors, s.record_errors ? TUI_RED : TUI_GREEN) + 1;
        snprintf(chip, sizeof(chip), "%d %s", s.journal_count, s.journal_count == 1 ? "ENTRY" : "ENTRIES");
        cx = ls_radio_chip(sf, inner, cx, cy, chip, s.journal_count > 0, TUI_CYAN) + 1;
        cx = ls_radio_chip(sf, inner, cx, cy, "GPS", s.sample.gps_valid, TUI_YELLOW) + 1;
        cx = ls_radio_chip(sf, inner, cx, cy, "IMU", s.sample.imu_valid, TUI_YELLOW) + 1;
        const char *src = ls_field_source_name(s.sample.source);
        if (src && src[0]) cx = ls_radio_chip(sf, inner, cx, cy, src, true, TUI_MAGENTA) + 1;
        (void)cx;
    }
    if (s_sensors) {
        if(!s_detail) sensors(sf,panel,&s.sample);
        else if(ls_field_entry(s_selected,&s_entry)) sensors(sf,panel,&s_entry.sample);
    }
    else if (s_detail && ls_field_entry(s_selected, &s_entry)) {
        tui_put_str(sf, panel, panel.x + 2, panel.y + 1, s_entry.title, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK));
        char stamp[LS_TIME_STAMP_MAX];
        if(s_entry.sample.utc[0]) snprintf(stamp,sizeof(stamp),"%s",s_entry.sample.utc);
        else ls_time_render_stamp_at(stamp,sizeof(stamp),0,s_entry.sample.time_us);
        tui_put_str(sf,panel,panel.x+2,panel.y+2,stamp,LS_ATTR_DIM);
        text_rows(sf, tui_rect_make(panel.x + 2, panel.y + 3, panel.w - 4, panel.h - 5), s_entry.text);
    } else {
        s_list = tui_rect_make(panel.x + 2, panel.y + 2, panel.w - 4, panel.h - 3);
        if (panel.h > 38) s_list.h = panel.h - 23;
        int rows = s_list.h / 3; if (rows < 1) rows = 1;
        /* A last page that is not full stays where it is under a drag. */
        const int page_first = s_selected / rows * rows;
        const int span = s.journal_count > page_first + rows ? s.journal_count : page_first + rows;
        if (ls_drag_scroll(&s_drag, s_list, 3, &s_first, span, rows)) s_free = true;
        if (!s_free && (s_selected < s_first || s_selected >= s_first + rows)) s_first = page_first;
        if (s_first > span - rows) s_first = span - rows;
        if (s_first < 0) s_first = 0;
        const int first = s_first;
        if (!s.journal_count) {
            tui_put_str(sf, panel, panel.x + 2, panel.y + 3, LS_TEXT(t_scr_journal_a_notebook_for_the, "A notebook for the field."), LS_ATTR_DIM);
            tui_put_str(sf, panel, panel.x + 2, panel.y + 5, LS_TEXT(t_scr_journal_write_a_note_mark, "Write a note, mark a place,"), LS_ATTR_DIM);
            tui_put_str(sf, panel, panel.x + 2, panel.y + 6, LS_TEXT(t_scr_journal_or_record_a_walk, "or record a walk with sensors."), LS_ATTR_DIM);
            tui_put_str(sf, panel, panel.x + 2, panel.y + 8, LS_TEXT(t_scr_journal_radio_attachments_are_optional, "Radio attachments are optional."), LS_ATTR_DIM);
        }
        for (int i = 0; i < rows && ls_field_entry(first + i, &s_entry); i++) {
            int y = s_list.y + i * 3;
            bool selected = first + i == s_selected;
            if (selected) ls_fill_dither(sf, tui_rect_make(s_list.x, y, s_list.w, 2), LS_DITHER_LIGHT, TUI_CYAN);
            uint8_t fresh=first+i==0?ls_fresh(&newest,s_entry.id*2u+s_entry.saved,650):0;
            tui_put_str(sf, panel, s_list.x + 1, y, s_entry.title, ls_fresh_attr(fresh,TUI_GREEN|TUI_BRIGHT,TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
            char sub[90]; snprintf(sub, sizeof(sub), "%s  %s%s%s", s_entry.saved ? "SD" : "RAM", ls_field_source_name(s_entry.sample.source),
                s_entry.sample.gps_valid ? " + GPS" : "", s_entry.sample.imu_valid ? " + IMU" : "");
            tui_put_str(sf, panel, s_list.x + 1, y + 1, sub, LS_ATTR_DIM);
            if(s_entry.sample.utc[0]) snprintf(sub,sizeof(sub),"%s",s_entry.sample.utc);
            else ls_time_render_stamp_at(sub,sizeof(sub),0,s_entry.sample.time_us);
            tui_put_str(sf,panel,s_list.x+1,y+2,sub,LS_ATTR_DIM);
        }
        if (panel.h > 38) {
            tui_rect live = tui_rect_make(panel.x + 1, panel.y + panel.h - 20, panel.w - 2, 19);
            ls_panel_box(sf, live, "LIVE ATTACHMENTS", TUI_CYAN);
            sensors(sf, live, &s.sample);
        }
    }
    char stamp[LS_TIME_STAMP_MAX];
    if(!s.record_rows) snprintf(stamp,sizeof(stamp),"--");
    else if(s.record_saved_utc[0]) snprintf(stamp,sizeof(stamp),"%s",s.record_saved_utc);
    else ls_time_render_stamp_at(stamp,sizeof(stamp),0,s.record_saved_us);
    char status[100];LS_SNPRINTF(t_scr_journal_csv_s_lu_rows, status,sizeof(status),"CSV %s | %lu rows / %lu errors",
        s.record_errors?"WRITE FAILED":s.recording?(s.record_saved_us?"SAVING":"WAIT WRITE"):"STOPPED",
        (unsigned long)s.record_rows,(unsigned long)s.record_errors);
    ls_safe_line(sf, a, a.y + a.h - 3, status, LS_ATTR_DIM);
    snprintf(status,sizeof(status),"LAST SAVED %s",stamp);
    ls_safe_line(sf,a,a.y+a.h-2,status,LS_ATTR_DIM);
    ls_safe_line(sf, a, a.y + a.h - 1, s_feedback[0] ? s_feedback : ls_tui_keyboard_mode()?"ENTER read  ARROWS browse  BS back":s.storage, LS_ATTR_DIM);
}
static void enter(void) { button_focus=-1;button_slot=0; ls_field_start(); ls_field_watch(true); s_detail = false; s_sensors = s_rec_source; s_scroll = 0;
                          ls_field_snapshot(&s); ls_rsel_track(LS_RSEL_JOURNAL, attached);
#if LS_TUI_HAS_COMPACT
                          ls_journal_desk_enter();
#endif
                          }
void ls_notes_kept_enter(void)
{
    enter();
    s_in_notes = true;
}

static void leave(void)
{
    s_rec_source = s_in_notes = false;
    ls_field_watch(false);
}
static bool key(ls_tk_t k, char ch)
{
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) { if (ls_journal_desk_key(k, ch)) return true; }
    else if (ls_tui_compact()) {
        if (ls_journal_desk_classic_key(k, ch)) return true;
        /* Esc is the way back on the desk, as Backspace is on the handheld. */
        if (k == LS_TK_ESC && (s_detail || s_sensors)) { s_detail = s_sensors = false; return true; }
    }
#endif
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (!s_in_notes && (k == LS_TK_LEFT || k == LS_TK_RIGHT || k == LS_TK_TAB))
        return ls_btn_navigate(k, &button_slot, &button_focus, false);
    if(k==LS_TK_ENTER && button_focus>=0){if(ls_btn_enabled(0,button_focus))action(button_focus);return true;}
    if(k==LS_TK_UP || k==LS_TK_DOWN || k==LS_TK_BACKSPACE)button_focus=-1;
    if((k==LS_TK_UP || k==LS_TK_DOWN) && !s_detail)s_free=false;
    if (k == LS_TK_BACKSPACE) {
        if (!s_detail && !s_sensors && s_in_notes) return false;
        s_detail = s_sensors = false;
        return true;
    }
    if (k == LS_TK_UP) { if (s_detail) { if (s_scroll) s_scroll--; } else if (s_selected) s_selected--; return true; }
    if (k == LS_TK_DOWN) { if (s_detail) { if (s_scroll < s_scroll_max) s_scroll++; } else if (s_selected + 1 < s.journal_count) s_selected++; return true; }
    if (k == LS_TK_ENTER) { s_detail = true; s_sensors = false; s_scroll = 0; return true; }
    if (k != LS_TK_CHAR) return false;
    static const char shortcuts[] = "nrcveg";
    const char *p = ch ? strchr(shortcuts, ch) : NULL;
    if (!p) return false;
    action((int)(p - shortcuts));
    return true;
}
static bool touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (desk_layout()) return ls_journal_desk_touch(col, row);
#endif
    if(s_touch_nav){int i=ls_btn_hit_slot(col,row,LS_BTN_SLOT_WATERFALL);if(i>=0)return key(i==0?LS_TK_UP:i==1?LS_TK_DOWN:LS_TK_BACKSPACE,0);}
    if (!s_in_notes) {
        const int button = ls_btn_hit(col, row);
        if (button >= 0) { action(button); return true; }
    }
    if (s_detail) { if(s_touch_nav || ls_drag_scroll_tap_is_lift(&s_text_drag))return true; if(s_sensors)s_sensors=false;else s_detail=false; return true; }
    if (s_sensors || col < s_list.x || col >= s_list.x + s_list.w || row < s_list.y || row >= s_list.y + s_list.h) return true;
    if (ls_drag_scroll_tap_is_lift(&s_drag)) return true;   /* the end of a drag, not a choice */
    s_free = false;
    int index = s_first + (row - s_list.y) / 3;
    if (index < s.journal_count) { if (index == s_selected) { s_detail = true; s_scroll = 0; } s_selected = index; }
    return true;
}
#ifdef ESP_PLATFORM
static void return_kept(void) { ls_app_open_id("journal"); }
#endif

static void kept_option(int i)
{
    if (i < 6) { action(i); return; }
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact()) { ls_journal_desk_export(); return; }
#endif
    const char *path = "/sdcard/journal/notes.md";
#ifdef ESP_PLATFORM
    extern bool ls_scr_files_show_path(const char *, void (*)(void));
    if (ls_scr_files_show_path(path, return_kept)) return;
#endif
    snprintf(s_feedback, sizeof(s_feedback), "Markdown export: %s", path);
}

void ls_notes_kept_options(void)
{
    ls_picker_open("KEPT ACTIONS", kept_option);
    ls_picker_add("NEW OBSERVATION", "Title and note");
    ls_picker_add("RADIO", "Attach live readings");
    ls_picker_add("RECORD", s.recording ? "ON" : "OFF");
    ls_picker_add("SENSORS", s_sensors ? "ON" : "OFF");
    ls_picker_add("EDIT", "Selected observation");
    ls_picker_add("MAP", "Selected position");
    ls_picker_add("EXPORT", "Kept observations");
}

const ls_tui_screen_t ls_scr_journal = {.name="JOURNAL", .hint="N new  R radio  C record  V sensors", .enter=enter, .leave=leave, .draw=draw, .key=key, .touch=touch};
