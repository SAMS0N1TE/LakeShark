#include "esp_timer.h"
#include "ls_test.h"
#include "ls_calls.h"
#include "core/ls_tz.h"
#include "call_archive.h"
#include "ls_picker.h"
#include <stdlib.h>
#include <string.h>
#include "ls_music_backend.h"
#include "ls_media_widgets.h"
#include "ls_slide.h"

static bool wide, mixed;
static int protects;
static char protected_path[CALL_PATH_MAX];
static int tracks = 2, deletes, focus;
static int option[CALL_OPTIONS] = {1, 1, 500, 30, 0};
static ls_picker_done_t confirmed;
static char deleted[CALL_PATH_MAX], labels[2][32];
static int added;
static const ls_opt_ctx_t *opened_options;
bool ls_tui_is_wide(void) { return wide; }
bool ls_tui_keyboard_mode(void) { return false; }
bool ls_tui_touch_held(int *sc, int *sr, int *c, int *r) { (void)sc; (void)sr; (void)c; (void)r; return false; }
#ifndef CALLS_RENDER_TEST
int ls_tui_corner_pad(int row) { (void)row; return 0; }
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{ if (cols) *cols = wide ? 100 : 40; if (rows) *rows = wide ? 26 : 65; if (cw) *cw = 8; if (ch) *ch = 16; }
#endif
const char *ls_tui_radio_claimed(void) { return "P25"; }
void call_archive_init(void) {}
void call_archive_refresh(void) {}
void ls_tui_radio_want(const char *mode){(void)mode;}
/* The desk window's status bar: CALLS feeds it in compact mode only. */
void ls_tui_status_set(const char *left, const char *right) { (void)left; (void)right; }
bool call_archive_protect(const char *path,bool protect){(void)protect;protects++;snprintf(protected_path,sizeof(protected_path),"%s",path);return true;}
static bool card_out, card_ok;
void call_archive_storage(call_archive_storage_t *out)
{ *out = (call_archive_storage_t){.total = 8000000000ULL, .free = 900000000ULL,
    .archive = 1200000, .valid = !card_out, .paused = !card_out && !card_ok}; }
bool call_archive_busy(void) { return true; }
unsigned call_archive_peak(void) { return 22000; }
unsigned call_archive_drops(void) { return 13; }
unsigned call_archive_errors(void) { return 0; }
int call_archive_count(void) { return tracks; }
bool call_archive_entry(int index, call_entry_t *entry)
{
    if (index < 0 || index >= tracks) return false;
    memset(entry, 0, sizeof(*entry));
    snprintf(entry->path, sizeof(entry->path), "/sdcard/lakeshark/calls/20261007/12000%d_%d.wav", index, 42 + index);
    entry->meta.time = 1791374400 - index;
    entry->meta.hz = 851000000; entry->meta.talkgroup = 42 + index; entry->duration_ms = 1500;entry->bytes=24044;entry->meta.rate=8000;entry->meta.source=1234567;
    if(mixed) {
        entry->meta.time=(int64_t)time(NULL)-index*86400;
        if(index==1){entry->meta.talkgroup=0;entry->meta.source=0;entry->meta.hz=162550000;entry->meta.rate=16000;}
    }
    return true;
}
bool call_archive_delete(const char *path) { deletes++; snprintf(deleted, sizeof(deleted), "%s", path); return true; }
int call_archive_option(call_option_t o) { return option[o]; }
void call_archive_set_option(call_option_t o, int v) { option[o] = v; }
const char *call_archive_talkgroups(void) { return "42,43"; }
bool call_archive_set_talkgroups(const char *text) { return true; }
void ls_opt_open(const ls_opt_ctx_t *ctx) { opened_options = ctx; }
ls_btn_t ls_opt_button(const ls_opt_ctx_t *ctx) { (void)ctx; return (ls_btn_t){.label = "OPTIONS", .key = 'o'}; }
void ls_picker_open(const char *title, ls_picker_done_t done) { (void)title; confirmed = done; added = 0; }
bool ls_picker_add(const char *label, const char *detail)
{ (void)detail; if (added < 2) snprintf(labels[added++], 32, "%s", label); return true; }
void ls_picker_select(int index) { focus = index; }
void ls_picker_as(ls_pick_kind_t kind) { (void)kind; }
void ls_picker_back(void (*back)(void)){(void)back;}

static bool locate(tui_cell *grid, int w, int h, const char *text, int *x, int *y)
{
    size_t n = strlen(text);
    for (int row = 0; row < h; ++row) for (int col = 0; col <= w - (int)n; ++col) {
        size_t i = 0; while (i < n && grid[row * w + col + i].ch == text[i]) ++i;
        if (i == n && (col+(int)n==w || grid[row*w+col+n].ch==' ' || grid[row*w+col+n].ch=='|')) { *x = col; *y = row; return true; }
    }
    return false;
}
static void exercise(int w, int h)
{
    size_t n = (size_t)w * h;
    tui_cell *back = calloc(n + 2, sizeof(*back)), *front = calloc(n, sizeof(*front));
    LS_CHECK(back && front); if (!back || !front) return;
    back[0].ch = 'A'; back[n + 1].ch = 'Z'; wide = w > h;
    tui_surface sf; tui_surface_setup(&sf, back + 1, front, w, h);
#ifdef CALLS_RENDER_TEST
    LS_CHECK(ls_tui_begin(w * 10, h * 17));
#endif
    ls_calls_open("P25"); tui_frame_begin(&sf); ls_calls_draw(&sf, tui_rect_make(0, 0, w, h));
    const char *buttons[] = {"PLAY", "STOP", "DELETE", "OPTIONS", "BACK"};
    int x, y;
    for (unsigned i = 0; i < 5; ++i) LS_CHECK_MSG(locate(back + 1, w, h, buttons[i], &x, &y), "missing %s at %dx%d", buttons[i], w, h);
    LS_CHECK(locate(back + 1, w, h, "TG 42", &x, &y));
    LS_CHECK(locate(back + 1, w, h, "SPACE GUARD", &x, &y));
    LS_CHECK(locate(back + 1, w, h, "0.90G FREE", &x, &y));
    LS_CHECK(locate(back + 1, w, h, "1.2M ARCHIVE", &x, &y));
    deletes = 0; ls_calls_key(LS_TK_CHAR, 'd');
    LS_EQ_STR(labels[0], "CANCEL"); LS_EQ_STR(labels[1], "DELETE"); LS_EQ_INT(focus, 0);
    confirmed(0); LS_EQ_INT(deletes, 0);
    ls_calls_key(LS_TK_CHAR, 'd');
    /* Selection can change behind the dialog; confirmation still names its call. */
    ls_calls_key(LS_TK_DOWN, 0); confirmed(1); LS_EQ_INT(deletes, 1);
    LS_CHECK(strstr(deleted, "120000_42.wav"));
    opened_options = NULL; ls_calls_key(LS_TK_CHAR, 'o'); LS_CHECK(opened_options == &ls_calls_options);
    if (locate(back + 1, w, h, "BACK", &x, &y)) ls_calls_touch(x, y);
    LS_CHECK(!ls_calls_active());
    LS_EQ_INT(back[0].ch, 'A'); LS_EQ_INT(back[n + 1].ch, 'Z'); free(back); free(front);
#ifdef CALLS_RENDER_TEST
    ls_tui_end();
#endif
}
LS_CASE(portrait_landscape_and_compact_touch_controls)
{
    exercise(40, 65); exercise(52, 70); exercise(100, 26); exercise(65, 20);
}
/* Rows by label: a row added to the menu must not turn a level into a
   text row under a test that calls its set_num. */
static const ls_opt_t *calls_opt(const char *label)
{
    for (int i = 0; i < ls_calls_options.n; i++)
        if (!strcmp(ls_calls_options.opt[i].label, label)) return &ls_calls_options.opt[i];
    LS_CHECK_MSG(false, "no CALLS option \"%s\"", label);
    return NULL;
}
LS_CASE(options_use_shared_toggles_and_both_way_levels)
{
    const ls_opt_t *utc = calls_opt("Local UTC offset"), *p25 = calls_opt("Record P25"),
                   *fm = calls_opt("Record FM"), *dmr = calls_opt("Record DMR"),
                   *min = calls_opt("Minimum call (ms)"), *days = calls_opt("Keep newest days");
    if (!utc || !p25 || !fm || !dmr || !min || !days) return;
    LS_EQ_INT(utc->kind,LS_OPT_LEVEL);utc->set_num(utc,-4);LS_NEAR(utc->num(utc),-4,0.001);utc->set_num(utc,0);
    LS_EQ_INT(p25->kind, LS_OPT_TOGGLE); LS_EQ_INT(fm->kind, LS_OPT_TOGGLE);
    LS_EQ_INT(dmr->kind, LS_OPT_TOGGLE); LS_EQ_INT((int)dmr->arg, (int)CALL_OPT_DMR);
    LS_EQ_INT(min->kind, LS_OPT_LEVEL); LS_EQ_INT(days->kind, LS_OPT_LEVEL);
    LS_CHECK(min->step > 0 && days->step > 0);
    min->set_num(min, 1000); LS_EQ_INT(min->num(min), 1000);
    min->set_num(min, 900); LS_EQ_INT(min->num(min), 900);
}
LS_CASE(empty_archive_cannot_delete_a_stale_selection)
{
    tracks = 0; ls_calls_open("FM");
    tui_cell back[40 * 20], front[40 * 20]; tui_surface sf;
    tui_surface_setup(&sf, back, front, 40, 20); tui_frame_begin(&sf);
    ls_calls_draw(&sf, tui_rect_make(0, 0, 40, 20));
    confirmed = NULL; ls_calls_key(LS_TK_CHAR, 'd'); LS_CHECK(!confirmed);
    ls_calls_leave(); tracks = 2;
}

/* RECORD is lit only while a call would be kept, and with none recorded the
   live call stands over that. */
static int live_rows(int w) { (void)w; return 6; }
static void live_draw(tui_surface *sf, tui_rect r) { tui_put_str(sf, r, r.x, r.y + 1, "FIRE DISP", TUI_ATTR(TUI_WHITE, TUI_BLACK)); }
LS_CASE(square_record_says_what_is_true_and_the_live_call_is_first)
{
    static tui_cell back[45 * 26], front[45 * 26]; tui_surface sf;
    const tui_rect all = tui_rect_make(0, 0, 45, 26);
    static const ls_calls_live_t live = { .hue = TUI_CYAN, .card_rows = live_rows, .card_draw = live_draw };
    static const char *const SAYS[4] = { "card full", "no card", "on", "off" };
    tui_cell edge[4];
    int x, y, ry, ly;
    wide = false; option[CALL_OPT_P25] = 1; tracks = 0;
    ls_btn_deck_set(true);
    ls_calls_set_live("P25", &live);
    ls_calls_open("P25");
    tui_surface_setup(&sf, back, front, 45, 26);
    for (int i = 0; i < 4; i++) {
        card_out = i == 1; card_ok = i > 1; option[CALL_OPT_P25] = i < 3;
        tui_frame_begin(&sf); ls_calls_draw(&sf, all);
        LS_CHECK(locate(back, 45, 26, "RECORD", &x, &ry));
        LS_CHECK_MSG(locate(back, 45, 26, SAYS[i], &x, &y), "%s", SAYS[i]);
        edge[i] = back[(ry - 1) * 45 + 10];
    }
    /* Its edge is the double one only when it records. */
    LS_CHECK(!memcmp(&edge[0], &edge[1], sizeof(edge[0])) && !memcmp(&edge[0], &edge[3], sizeof(edge[0])));
    LS_CHECK(memcmp(&edge[0], &edge[2], sizeof(edge[0])));
    LS_CHECK(locate(back, 45, 26, "FIRE DISP", &x, &ly));
    LS_CHECK(locate(back, 45, 26, "none recorded", &x, &y));
    LS_CHECK(ly < y);
    LS_CHECK(!locate(back, 45, 26, "none yet", &x, &y));
    ls_calls_set_live("P25", NULL); ls_calls_leave();
    card_out = card_ok = false; tracks = 2; option[CALL_OPT_P25] = 1;
    ls_btn_deck_set(false);
}

/* The square glass: one tap on a call opens it, a swipe walks, ALL goes back. */
LS_CASE(square_lists_calls_and_opens_one_on_a_tap)
{
    static tui_cell back[45 * 26], front[45 * 26]; tui_surface sf;
    const tui_rect all = tui_rect_make(0, 0, 45, 26);
    int x, y;
    wide = false; mixed = true;
    option[CALL_OPT_P25] = 1;
    ls_btn_deck_set(true);
    LS_CHECK(ls_tui_is_square());
    ls_calls_open("P25");
    tui_surface_setup(&sf, back, front, 45, 26); tui_frame_begin(&sf); ls_calls_draw(&sf, all);
    LS_CHECK(locate(back, 45, 26, "2 calls", &x, &y));
    LS_CHECK(locate(back, 45, 26, "RECORD", &x, &y));
    ls_calls_touch(x, y); LS_EQ_INT(option[CALL_OPT_P25], 0);
    ls_calls_touch(x, y); LS_EQ_INT(option[CALL_OPT_P25], 1);
    LS_CHECK(locate(back, 45, 26, "FM 162.550", &x, &y));
    ls_calls_touch(x, y);
    tui_frame_begin(&sf); ls_calls_draw(&sf, all);
    LS_CHECK(locate(back, 45, 26, "162.5500 MHz", &x, &y));
    LS_CHECK(locate(back, 45, 26, "2 of 2", &x, &y));
    LS_CHECK(ls_calls_swipe(9));
    tui_frame_begin(&sf); ls_calls_draw(&sf, all);
    LS_CHECK(locate(back, 45, 26, "1 of 2", &x, &y));
    ls_calls_touch(x, y);
    tui_frame_begin(&sf); ls_calls_draw(&sf, all);
    LS_CHECK(ls_calls_active());
    LS_CHECK(locate(back, 45, 26, "2 calls", &x, &y));
    LS_CHECK(ls_calls_swipe(-9));                  /* ALL to P25 */
    tui_frame_begin(&sf); ls_calls_draw(&sf, all);
    LS_CHECK(locate(back, 45, 26, "1 P25 call", &x, &y));
    ls_calls_leave();
    ls_btn_deck_set(false); mixed = false;
}

#ifdef CALLS_RENDER_TEST
#include "ls_panel.h"
static uint16_t pixels[568 * 1232];
bool ls_panel_fb(ls_panel_fb_t *out)
{
    memset(out, 0, sizeof(*out)); out->pixels = pixels; out->width = 568; out->height = 1232; return true;
}
void ls_panel_fb_present(void) {}
void ls_panel_fb_present_rows(int y0, int y1) { (void)y0; (void)y1; }
LS_CASE(render_calls_with_production_font_palette_and_blitter)
{
    for (int landscape = 0; landscape < 2; ++landscape) {
        int w = landscape ? 1232 : 568, h = landscape ? 568 : 1232;
        wide = landscape; LS_CHECK(ls_tui_begin(w, h));
        int cols, rows; ls_tui_geometry(&cols, &rows, NULL, NULL);
        ls_calls_open("P25"); tui_surface *sf = ls_tui_surface(); tui_frame_begin(sf);
        ls_calls_draw(sf, tui_rect_make(0, 0, cols, rows)); LS_CHECK(ls_tui_present() > 0);
        const char *directory = getenv("LS_CALLS_RENDER_DIR");
        char path[256]; snprintf(path, sizeof(path), "%s/calls-%s.ppm", directory ? directory : ".", landscape ? "landscape" : "portrait");
        FILE *f = directory ? fopen(path, "wb") : NULL;
        if (directory) LS_CHECK(f);
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                uint16_t p = landscape ? pixels[(1231 - x) * 568 + y] : pixels[y * 568 + x];
                uint8_t rgb[3] = {(uint8_t)(((p >> 11) & 31) * 255 / 31),
                    (uint8_t)(((p >> 5) & 63) * 255 / 63), (uint8_t)((p & 31) * 255 / 31)};
                fwrite(rgb, 1, 3, f);
            }
            fclose(f);
        }
        ls_calls_leave(); ls_tui_end();
    }
}
#endif

static void paint_calls(tui_surface *sf,int w,int h) {tui_frame_begin(sf);ls_calls_draw(sf,tui_rect_make(0,0,w,h));}
static void tap_calls(tui_surface *sf,tui_cell *grid,int w,int h,const char *label) {
    int x=-1,y=-1,n=(int)strlen(label);paint_calls(sf,w,h);
    for(int row=0;row<h;row++)for(int col=1;col+n<w;col++) {
        int j=0;while(j<n&&grid[row*w+col+j].ch==label[j])j++;
        if(j!=n)continue;
        int left=col-1,right=col+n;
        while(left>=0&&grid[row*w+left].ch==' ')left--;
        while(right<w&&grid[row*w+right].ch==' ')right++;
        if(left>=0&&right<w&&grid[row*w+left].ch=='|'&&grid[row*w+right].ch=='|'){x=col;y=row;}
    }
    LS_CHECK_MSG(x>=0,"missing touch button %s",label);
    if(x>=0)ls_calls_touch(x+n/2,y);
}
/* The volume's +, at the right end of its travel. */
static void louder(tui_surface *sf,tui_cell *grid,int w,int h) {
    int x,y;paint_calls(sf,w,h);LS_CHECK(locate(grid,w,h,"VOLUME",&x,&y));
    for(int yy=y;yy<y+2;yy++)for(int xx=x;xx<w;xx++)if(grid[yy*w+xx].ch=='+'){ls_calls_touch(xx,yy);return;}
    LS_CHECK_MSG(false,"no volume +");
}
LS_CASE(embedded_player_touch_pause_seek_volume_stop_and_back) {
    tui_cell back[52*70],front[52*70];tui_surface sf;wide=false;
    tui_surface_setup(&sf,back,front,52,70);ls_calls_open("P25");
    int initial=ls_music_volume();tap_calls(&sf,back,52,70,"PLAY");
    LS_EQ_INT(ls_music_state(),LS_MUSIC_PLAYING);LS_CHECK(ls_calls_active());LS_EQ_INT(ls_music_volume(),initial);
    ls_calls_key(LS_TK_DOWN,0);
    tap_calls(&sf,back,52,70,"PAUSE");LS_EQ_INT(ls_music_state(),LS_MUSIC_PAUSED);
    ls_calls_key(LS_TK_CHAR,']');LS_EQ_INT(ls_music_position_ms(),5000);LS_EQ_INT(ls_music_state(),LS_MUSIC_PAUSED);
    ls_calls_key(LS_TK_CHAR,'[');LS_EQ_INT(ls_music_position_ms(),0);
    paint_calls(&sf,52,70);int px,py;LS_CHECK(locate(back,52,70,"00:00 / 00:08",&px,&py));
    ls_calls_touch(26,py+1);LS_EQ_INT(ls_music_position_ms(),4000);LS_EQ_INT(ls_music_state(),LS_MUSIC_PAUSED);
    louder(&sf,back,52,70);LS_EQ_INT(ls_music_volume(),45);
    tap_calls(&sf,back,52,70,"MUTE");LS_EQ_INT(ls_music_volume(),0);
    tap_calls(&sf,back,52,70,"UNMUTE");LS_EQ_INT(ls_music_volume(),45);
    tap_calls(&sf,back,52,70,"NEXT");LS_EQ_INT(ls_music_state(),LS_MUSIC_PLAYING);
    protects=0;tap_calls(&sf,back,52,70,"KEEP");LS_EQ_INT(protects,1);LS_CHECK(strstr(protected_path,"120001_43.wav"));
    tap_calls(&sf,back,52,70,"STOP");LS_EQ_INT(ls_music_state(),LS_MUSIC_STOPPED);LS_CHECK(ls_calls_active());
    tap_calls(&sf,back,52,70,"BACK");LS_CHECK(!ls_calls_active());ls_music_volume_step(initial-ls_music_volume());
}
LS_CASE(filters_and_sort_preserve_recording_identity) {
    tui_cell back[100*26],front[100*26];tui_surface sf;wide=true;mixed=true;
    tui_surface_setup(&sf,back,front,100,26);ls_calls_open("P25");paint_calls(&sf,100,26);
    tap_calls(&sf,back,100,26,"FM");paint_calls(&sf,100,26);
    ls_calls_key(LS_TK_CHAR,'d');confirmed(1);LS_CHECK(strstr(deleted,"120001_43.wav"));
    tap_calls(&sf,back,100,26,"ALL");ls_calls_key(LS_TK_UP,0);paint_calls(&sf,100,26);
    ls_calls_key(LS_TK_CHAR,'t');paint_calls(&sf,100,26);
    ls_calls_key(LS_TK_CHAR,'d');confirmed(1);LS_CHECK(strstr(deleted,"120000_42.wav"));
    tap_calls(&sf,back,100,26,"TODAY");paint_calls(&sf,100,26);
    ls_calls_key(LS_TK_DOWN,0);ls_calls_key(LS_TK_CHAR,'d');confirmed(1);LS_CHECK(strstr(deleted,"120000_42.wav"));
    tap_calls(&sf,back,100,26,"TG");paint_calls(&sf,100,26);int x,y;LS_CHECK(locate(back,100,26,"TG 42",&x,&y));
    ls_calls_key(LS_TK_CHAR,'1');ls_calls_leave();mixed=false;
}
static int integer_cmp(const void *a,const void *b){int x=*(const int*)a,y=*(const int*)b;return (x>y)-(x<y);}
LS_CASE(shared_bounded_sort_columns_and_viewport) {
    int rows[3],count=0;const int input[]={9,3,7,1,2};
    for(unsigned i=0;i<5;i++)ls_media_insert(rows,&count,3,sizeof(int),&input[i],integer_cmp);
    LS_EQ_INT(count,3);LS_EQ_INT(rows[0],1);LS_EQ_INT(rows[1],2);LS_EQ_INT(rows[2],3);
    LS_EQ_INT(ls_media_top(9,10,3,0),7);LS_EQ_INT(ls_media_top(0,0,3,7),0);
    tui_cell back[20*4],front[20*4];tui_surface sf;tui_surface_setup(&sf,back,front,20,4);tui_frame_begin(&sf);
    const char *cols[]={"Very long source","65535","12.0"};int widths[]={5,5,4};
    ls_media_row(&sf,tui_rect_make(1,1,17,2),cols,widths,3,true);
    LS_EQ_INT(back[1*20+6].ch,' ');LS_EQ_INT(back[1*20+7].ch,'6');LS_EQ_INT(back[1*20+13].ch,'1');
    LS_EQ_INT(back[2*20+1].attr,TUI_ATTR(TUI_BLACK,TUI_CYAN));
}

LS_CASE(local_offset_is_explicit_and_applies_to_dates) {
    tui_cell back[52*70],front[52*70];tui_surface sf;wide=false;mixed=false;
    tui_surface_setup(&sf,back,front,52,70);ls_calls_open("P25");
    const ls_opt_t *utc=calls_opt("Local UTC offset");if(!utc){ls_calls_leave();return;}
    utc->set_num(utc,-4);paint_calls(&sf,52,70);
    int x,y;LS_CHECK(locate(back,52,70,"2026-10-07 08:00:00 local",&x,&y));
    utc->set_num(utc,5.75);paint_calls(&sf,52,70);
    LS_CHECK(locate(back,52,70,"2026-10-07 17:45:00 local",&x,&y));
    /* Nothing saved here: the zone in SETTINGS, on the summer side of its rule. */
    utc->set_num(utc,0);
    int zone=0;while(zone<ls_tz_count() && strcmp(ls_tz_name(zone),"US Eastern"))zone++;
    LS_CHECK(zone<ls_tz_count());ls_tz_set_choice(zone);ls_tz_apply();
    paint_calls(&sf,52,70);
    LS_CHECK(locate(back,52,70,"2026-10-07 08:00:00 local",&x,&y));
    char says[32];utc->show(utc,says,sizeof(says));LS_CHECK(!strcmp(says,"US Eastern"));
    ls_tz_set_choice(LS_TZ_AUTO);ls_tz_apply();ls_calls_leave();
}

/* What FREQS shows: recordings of one channel, the newest, and the hours they
   were made in. Channels do not mix, and 0 is every channel. */
LS_CASE(recordings_are_counted_by_channel_and_hour) {
    const int was = tracks; const bool mix = mixed;
    tracks = 3; mixed = true; ls_calls_look();
    ls_shim_time_advance(5000000);                       /* the last look has aged */
    int64_t newest = 0; bool more = true; uint8_t hour[24]; int sum = 0;
    LS_EQ_INT(ls_calls_heard(851000000, &newest, &more), 2);
    LS_CHECK(!more); LS_CHECK(llabs(newest - (int64_t)time(NULL)) < 5);
    LS_EQ_INT(ls_calls_heard(162550000, &newest, NULL), 1);
    LS_EQ_INT(ls_calls_heard(121500000, &newest, NULL), 0); LS_EQ_INT(newest, 0);
    LS_EQ_INT(ls_calls_hours(162550000, hour), 1);
    LS_EQ_INT(ls_calls_hours(0, hour), 3);
    for (int i = 0; i < 24; i++) sum += hour[i];
    LS_EQ_INT(sum, 3);
    LS_EQ_INT(ls_calls_hours(121500000, hour), 0);
    tracks = was; mixed = mix; ls_shim_time_advance(5000000);
}
