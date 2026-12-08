/* GPS: where you are, and when it cannot tell you, why. */

#include "../../ls_tui_screen.h"
#include "core/ls_time.h"
#include "../../ls_text.h"

#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

#include "esp_attr.h"
#include "esp_timer.h"

#include "../../ls_map.h"
#include "../../ls_quick.h"
#include "../../ls_tui_ui.h"
#include "../../ls_desk_appbar.h"
#include "../../ls_deskui.h"

#include "ls_gps.h"
#include "ls_track.h"
#include "ls_track_log.h"
#include "ls_mesh.h"
#include "../../ls_skyplot.h"
#include "../../ls_skyview.h"
#include "../../ls_options.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_textpack.h"
#include "ls_tz.h"
static int s_sky_selected, s_sky_count;
static bool s_sky_mode=true, s_sky_drawn;
static tui_rect s_view_hit, s_options_hit;
static atomic_bool s_busy;
static char s_result[100];

#define A(fg, bg) TUI_ATTR((fg), (bg))

#define DIM_FG LS_DIM_FG

static tui_rect s_quick_rect;
static int      s_pulse;
static uint32_t s_seen_sentences;

static const ls_quick_t QUICK[] = {
    { .label = "GPS", .kind = LS_QUICK_TOGGLE, .action = "gps.on",
      .value = "gps.on", .key = 'g' },
    /* TRACK belongs here and not on the console, because the console
       is a PC on a cable and the person who wants to start recording is
       about to walk out of the door with the board in their hand. It starts
       the receiver too, so one tap is the whole gesture. */
    { .label = "TRACK", .kind = LS_QUICK_TOGGLE, .action = "track.rec",
      .value = "track.on", .key = 'r' },
    { .label = "TO MAP", .kind = LS_QUICK_ACTION, .action = "map.here",
      .key = 'm' },
};
#define N_QUICK ((int)(sizeof(QUICK) / sizeof(QUICK[0])))

static void storage_task(void *arg)
{
    if ((intptr_t)arg==2) {
        ls_track_rec_stop();
        snprintf(s_result,sizeof(s_result),"%s",ls_track_rec_requested()?"Could not cancel reboot resume":"Recording stopped; reboot resume cancelled");
    } else if (arg) snprintf(s_result,sizeof(s_result),"%s",ls_track_clear()?"Track cleared":"Clear failed; stop recording first");
    else {
        char path[64] = "";
        int n=ls_track_export(NULL,path,sizeof(path));
        if(n<0) snprintf(s_result,sizeof(s_result),"Export failed: %s",n==LS_TRACK_EXPORT_NO_LOG?"no saved track":"SD write/read error");
        else if(!n) snprintf(s_result,sizeof(s_result),"No points to export");
        else snprintf(s_result,sizeof(s_result),"%d points: %s",n,path);
    }
    s_busy=false;
    vTaskDelete(NULL);
}
static void storage_action(const ls_opt_t *o)
{
    if(s_busy) return;
    snprintf(s_result,sizeof(s_result),"Working on SD card");
    s_busy=true;
    if(xTaskCreatePinnedToCore(storage_task,"gps_export",4096,(void *)(intptr_t)o->arg,3,NULL,tskNO_AFFINITY)!=pdPASS) {
        s_busy=false;
        LS_SNPUTS(t_scr_gps_no_memory_for_sd, s_result, sizeof(s_result), "No memory for SD worker");
    }
}
static const char *storage_blocked(const ls_opt_t *o)
{
    (void)o;
    return s_busy?"SD operation in progress":ls_track_rec_running()?"Stop recording first":NULL;
}
static const char *storage_busy(const ls_opt_t *o)
{
    (void)o;
    return s_busy?"SD operation in progress":NULL;
}
static void storage_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;
    snprintf(out,n,"%s",s_busy?"Working on SD card":s_result);
}
static double rule_value(const ls_opt_t *o)
{
    float move; uint32_t gap;
    ls_track_get_rule(&move,&gap);
    return o->arg?gap:move;
}
static void rule_set(const ls_opt_t *o,double v)
{
    float move; uint32_t gap;
    ls_track_get_rule(&move,&gap);
    ls_track_set_rule(o->arg?move:(float)v,o->arg?(uint32_t)v:gap);
}
static char s_reset_result[48];
static void reset_action(const ls_opt_t *o)
{
    (void)o;
    snprintf(s_reset_result,sizeof(s_reset_result),"%s",ls_gps_factory_reset()
             ?"Sent; set up again in a few seconds":"No receiver to reset");
}
static void reset_show(const ls_opt_t *o,char *out,size_t n)
{
    (void)o;
    snprintf(out,n,"%s",s_reset_result[0]?s_reset_result:"Factory settings, then setup");
}
static const ls_opt_t RESET_OPT[] = {
    {.label="YES, reset the GPS receiver",.kind=LS_OPT_ACTION,.act=reset_action,.show=reset_show},
};
static const ls_opt_ctx_t RESET_CTX={.name="CONFIRM RESET",.job=-1,.radio=LS_RSEL_NONE,.menu_arrows=true,LS_OPT_ROWS(RESET_OPT)};
static const ls_opt_t CLEAR_OPT[] = {
    {.label="YES, clear saved track",.kind=LS_OPT_ACTION,.arg=1,.act=storage_action,.why_not=storage_blocked,.show=storage_show},
};
static const ls_opt_ctx_t CLEAR_CTX={.name="CONFIRM CLEAR",.job=-1,.radio=LS_RSEL_NONE,.menu_arrows=true,LS_OPT_ROWS(CLEAR_OPT)};
static const ls_opt_t GPS_OPT[] = {
    {.label="Export GPX",.kind=LS_OPT_ACTION,.act=storage_action,.why_not=storage_blocked,.show=storage_show},
    {.label="Minimum move, metres",.kind=LS_OPT_LEVEL,.num=rule_value,.set_num=rule_set,.lo=0,.hi=1000,.step=1,.unit="metres; 0 disables"},
    {.label="Maximum gap, seconds",.kind=LS_OPT_LEVEL,.arg=1,.num=rule_value,.set_num=rule_set,.lo=0,.hi=3600,.step=1,.unit="seconds; 0 disables"},
    {.label="Clear saved track",.kind=LS_OPT_MENU,.sub=&CLEAR_CTX,.why_not=storage_blocked},
    {.label="Stop recording / cancel resume",.kind=LS_OPT_ACTION,.arg=2,.act=storage_action,.why_not=storage_busy,.show=storage_show},
    {.label="Reset receiver to factory",.kind=LS_OPT_MENU,.sub=&RESET_CTX},
};
static const ls_opt_ctx_t GPS_CTX={.name="GPS",.job=-1,.radio=LS_RSEL_NONE,.menu_arrows=true,LS_OPT_ROWS(GPS_OPT)};

/* ---------------------------------------------------------------- parts -- */

/* What the receiver is doing, in the order each rules out the next: the
   reader off, listening with nothing framed yet, talking without a
   position, a fix. */
typedef enum { VIEW_OFF, VIEW_LISTENING, VIEW_NO_FIX, VIEW_FIX } gps_view_t;

static gps_view_t view_of(const ls_gps_state_t *g)
{
    if (!ls_gps_running()) return VIEW_OFF;
    if (!g->alive)         return VIEW_LISTENING;
    return ls_gps_fix_current(g,esp_timer_get_time()) ? VIEW_FIX : VIEW_NO_FIX;
}

/* A start can take this long to hear a module left at the wrong rate: the
   probe at 115200, the try at 9600, and the confirm once it is moved. */
static bool still_starting(const ls_gps_state_t *g)
{
    return esp_timer_get_time() - g->start_us <
           LS_GPS_PROBE_US + LS_GPS_TRY_9600_US + LS_GPS_CONFIRM_US;
}

static const char *state_word(const ls_gps_state_t *g)
{
    static const char *const WORD[] = { "READER OFF", "LISTENING", "NO FIX", "FIX" };
    return WORD[view_of(g)];
}

static uint8_t state_hue(const ls_gps_state_t *g)
{
    switch (view_of(g)) {
    case VIEW_OFF:       return DIM_FG;
    case VIEW_LISTENING: return still_starting(g) ? TUI_CYAN : TUI_RED;
    case VIEW_NO_FIX:    return TUI_YELLOW;
    default:             return TUI_GREEN;
    }
}

/* One line for the header, with the counts where there are any. Tracked
   sits between used and seen because it is between them: seen includes
   satellites the almanac only predicts. */
static void state_line(char *out, size_t n, const ls_gps_state_t *g)
{
    switch (view_of(g)) {
    case VIEW_OFF:
        LS_SNPUTS(t_scr_gps_reader_off_g_starts, out, n, "READER OFF / G starts the receiver");
        break;
    case VIEW_LISTENING:
        LS_SNPUTS(t_scr_gps_listening_no_sentences_yet, out, n, "LISTENING / no sentences yet");
        break;
    default:
        LS_SNPRINTF(t_scr_gps_s_u_used_u, out, n, "%s / %u used, %u tracked, %u seen", state_word(g),
                 g->sats_used, g->sats_tracked, g->sats_visible);
        break;
    }
}

static const char *diagnosis(const ls_gps_state_t *g)
{
    if (g->alive && g->antenna == LS_GPS_ANT_OPEN) return "ANTENNA OPEN - check antenna connection";
    if (g->alive && g->antenna == LS_GPS_ANT_SHORT) return "ANTENNA SHORT - check antenna feed";
    switch (view_of(g)) {
    case VIEW_FIX:
        return NULL;
    case VIEW_OFF:
        return "the reader is off - G starts it";
    case VIEW_LISTENING:
        if (still_starting(g))
            return "listening - give the receiver a few seconds";
        if (!g->bytes)
            return "nothing on the wire - check power and the two pins";
        return "bytes but no sentences - the baud rate is wrong";
    default:
        if (g->checksum_errors > g->sentences / 4)
            return "sentences arriving corrupt - a marginal wire or rate";
        return "sentences are good, no position yet - antenna or sky";
    }
}

static void field(tui_surface *sf, tui_rect a, int row, const char *label,
                  const char *value, uint8_t vattr)
{
    tui_put_str(sf, a, a.x + 2, a.y + row, label, A(DIM_FG, TUI_BLACK));
    tui_put_str(sf, a, a.x + 13, a.y + row, value, vattr);
}

/* ---------------------------------------------------------------- panels -- */

static void draw_position(tui_surface *sf, tui_rect pos,
                          const ls_gps_state_t *g)
{
    const uint8_t val = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim = A(DIM_FG, TUI_BLACK);
    char buf[48];

    ls_panel_box(sf, pos, "POSITION", TUI_CYAN);

    field(sf,pos,7,"ANTENNA",ls_gps_antenna_name(g->antenna),g->antenna>=LS_GPS_ANT_OPEN?A(TUI_RED,TUI_BLACK):dim);
    if(g->year) {
        LS_SNPRINTF(t_scr_gps_04u_02u_02u_02u, buf,sizeof(buf),"%04u-%02u-%02u %02u:%02u:%02uZ",g->year,g->month,g->day,g->hour,g->minute,g->second);
        field(sf,pos,6,"UTC",buf,dim);
    }
    /* A stopped reader keeps its last fix; it is not a position now. */
    if (view_of(g) != VIEW_FIX) {
        field(sf, pos, 1, "LATITUDE", "--", dim);
        field(sf, pos, 2, "LONGITUDE", "--", dim);
        /* The note is wrapped, because it did not fit. */

        const char *why = diagnosis(g);
        if (why && pos.h > 5) {
            char lines[3][64];
            const int rows = (pos.y + pos.h - 1) - (pos.y + 4);
            const int n = ls_wrap_text(why, pos.w - 4, (char *)lines,
                                       sizeof(lines[0]),
                                       rows < 2 ? rows : 2);
            for (int i = 0; i < n; i++)
                tui_put_str(sf, pos, pos.x + 2, pos.y + 4 + i, lines[i], dim);
        }
        return;
    }

    snprintf(buf, sizeof(buf), "%.5f", g->lat_deg);
    field(sf, pos, 1, "LATITUDE", buf, val);
    snprintf(buf, sizeof(buf), "%.5f", g->lon_deg);
    field(sf, pos, 2, "LONGITUDE", buf, val);
    const bool imp = ls_units_imperial();
    snprintf(buf, sizeof(buf), imp ? "%.0f ft" : "%.0f m", (double)(imp ? g->alt_m * 3.28084f : g->alt_m));
    field(sf, pos, 3, "ALTITUDE", buf, val);
    snprintf(buf, sizeof(buf), imp ? "%.1f mph  %.0f deg" : "%.1f km/h  %.0f deg",
             (double)(g->speed_kts * (imp ? 1.15078f : 1.852f)), (double)g->course_deg);
    field(sf, pos, 4, "SPEED", buf, val);
    snprintf(buf, sizeof(buf), "%.1f", (double)g->hdop);
    field(sf, pos, 5, "HDOP", buf,
          g->hdop > 5.0f ? A(TUI_YELLOW, TUI_BLACK) : val);
}

static void draw_sky(tui_surface *sf, tui_rect sky, const ls_gps_state_t *g)
{
    const uint8_t val = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim = A(DIM_FG, TUI_BLACK);
    char buf[48];

    ls_panel_box(sf, sky, "SKY", TUI_CYAN);
    LS_SNPRINTF(t_scr_gps_u_used_u_tracked, buf, sizeof(buf), "%u used, %u tracked, %u seen",
             g->sats_used, g->sats_tracked, g->sats_visible);
    field(sf, sky, 1, "SATELLITES", buf, val);
    char systems[100] = "";
    size_t at=0;
    for(int i=0;i<LS_GPS_SYS_COUNT;i++) {
        if(!g->tracked_by_sys[i]) continue;
        at+=(size_t)snprintf(systems+at,sizeof(systems)-at,"%s%s %u",at?", ":"",ls_gps_sys_name(i),g->tracked_by_sys[i]);
    }
    char lines[2][64];
    int n=ls_wrap_text(at?systems:"No constellation tracked",sky.w-4,(char *)lines,sizeof(lines[0]),2);
    for(int i=0;i<n;i++) tui_put_str(sf,sky,sky.x+2,sky.y+2+i,lines[i],dim);
    LS_SNPRINTF(t_scr_gps_c_n0_best_u, buf,sizeof(buf),"C/N0 best %u, top-4 %u dB-Hz",g->cn0_best,g->cn0_top4);
    tui_put_str(sf,sky,sky.x+2,sky.y+4,buf,val);
}

/* The sky, as a picture of the sky. */

static void draw_skyview(tui_surface *sf,tui_rect r,const ls_gps_state_t *g)
{
    s_sky_drawn=true;
    s_sky_count=g->sat_count<LS_GPS_MAX_SATS?g->sat_count:LS_GPS_MAX_SATS;
    if(s_sky_selected>=s_sky_count) s_sky_selected=0;
    ls_skyview_draw(sf,r,g,s_sky_selected);
}

static void draw_track(tui_surface *sf, tui_rect r)
{
    const uint8_t val = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim = A(DIM_FG, TUI_BLACK);
    char buf[48];

    const bool on = ls_track_rec_running();
    const bool failed = ls_track_rec_error()!=ESP_OK;
    ls_panel_box(sf, r, "TRACK", on ? TUI_GREEN : TUI_CYAN);

    snprintf(buf, sizeof(buf), "%s", failed?"FAILED":on ? "RECORDING" : "stopped");
    field(sf, r, 1, "STATE", buf,
          failed?A(TUI_RED,TUI_BLACK):on ? A(TUI_GREEN | TUI_BRIGHT, TUI_BLACK) : dim);

    const int pts = ls_track_points();
    snprintf(buf, sizeof(buf), "%d of %d", pts, LS_TRACK_CAPACITY);
    field(sf, r, 2, "POINTS", buf, pts ? val : dim);

    const int nodes = ls_mesh_sightings();
    snprintf(buf, sizeof(buf), "%d", nodes);
    field(sf, r, 3, "NODES MET", buf, nodes ? val : dim);
}

/* The counters, which are what separate a wiring fault from a sky problem and
   are worth having on screen even with a fix. */
static void draw_wire(tui_surface *sf, tui_rect wire, const ls_gps_state_t *g)
{
    const uint8_t val = A(TUI_WHITE | TUI_BRIGHT, TUI_BLACK);
    const uint8_t dim = A(DIM_FG, TUI_BLACK);
    char buf[48];

    ls_panel_box(sf, wire, "WIRE", TUI_CYAN);
    if(g->first_fix_us) snprintf(buf,sizeof(buf),"first fix %lld s",(long long)((g->first_fix_us-g->start_us)/1000000));
    else snprintf(buf,sizeof(buf),"waiting %lld s",(long long)((esp_timer_get_time()-g->start_us)/1000000));
    field(sf,wire,4,"FIX TIME",buf,dim);
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)g->bytes);
    field(sf, wire, 1, "BYTES", buf, g->bytes ? val : A(TUI_RED, TUI_BLACK));
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)g->sentences);
    field(sf, wire, 2, "SENTENCES", buf,
          g->sentences ? val : A(TUI_RED, TUI_BLACK));
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)g->checksum_errors);
    field(sf, wire, 3, "BAD CKSUM", buf,
          g->checksum_errors ? A(TUI_YELLOW, TUI_BLACK) : dim);
}

/* ----------------------------------------------------------------- draw -- */

#if LS_TUI_HAS_COMPACT
/* The desk window: GPS and View menus over one toolbar of the receiver's
   keys; each is the key the handheld has. */
static bool key(ls_tk_t k, char ch);
static const char *const DESK_MENUS[] = { "GPS", "View" };
static void desk_fill(int menu, ls_dui_menu_t *m)
{
    if (menu == 0) {
        const char *on = ls_quick_state(&QUICK[0]), *rec = ls_quick_state(&QUICK[1]);
        ls_dui_menu_item(m, "Receiver on", "G", LS_DAB_CH('g'), on && !strcmp(on, "ON") ? LS_DUI_CHECK : 0);
        ls_dui_menu_item(m, "Record the track", "R", LS_DAB_CH('r'), (rec && !strcmp(rec, "ON") ? LS_DUI_CHECK : 0) | (s_busy ? LS_DUI_OFF : 0));
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Here on MAP", "M", LS_DAB_CH('m'), 0);
        ls_dui_menu_item(m, "Options...", "O", LS_DAB_CH('o'), 0);
    } else {
        ls_dui_menu_item(m, "Satellite sky", "V", LS_DAB_CH('v'), s_sky_mode ? LS_DUI_CHECK : 0);
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Previous satellite", "K", LS_DAB_CH('k'), s_sky_count ? 0 : LS_DUI_OFF);
        ls_dui_menu_item(m, "Next satellite", "J", LS_DAB_CH('j'), s_sky_count ? 0 : LS_DUI_OFF);
    }
}
static const ls_dab_t DAB = { DESK_MENUS, 2, desk_fill, key, NULL, TUI_GREEN };
#endif

static void draw_body(tui_surface *sf, tui_rect area);
static void draw(tui_surface *sf, tui_rect area)
{
    draw_body(sf, area);
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact()) ls_dab_end(sf, area, &DAB);
#endif
}

static void draw_body(tui_surface *sf, tui_rect area)
{
    /* Static and in PSRAM: the snapshot carries both satellite tables, and
       this runs on the TUI task's internal-RAM stack. */
    EXT_RAM_BSS_ATTR static ls_gps_state_t g;
    ls_gps_get(&g);
    s_sky_drawn=false;

    /* One pulse per sentence that arrived since the last frame, so the
       indicator moves at the rate the receiver is actually talking rather
       than at the frame rate. A blinker that runs with nothing on the wire
       is worse than no blinker: it says the thing is alive. */
    if (g.sentences != s_seen_sentences) {
        s_seen_sentences = g.sentences;
        s_pulse++;
    }

    const bool desk = ls_tui_compact();
    const int want = ls_quick_rows(QUICK, N_QUICK, area.w, ls_tui_is_wide());
    const int ctl_h = desk ? 0 : (area.h > want + 12) ? want : 0;
    tui_rect body = tui_rect_make(area.x, area.y, area.w, area.h - ctl_h);
    s_quick_rect = ctl_h
        ? tui_rect_make(area.x, area.y + body.h, area.w, ctl_h)
        : tui_rect_make(0, -1, 0, 0);
    if (desk) {
        /* A desk window: the receiver keys, VIEW and OPTIONS on one toolbar;
           the receiver and the track log in group boxes; the state line in
           the window's status bar. */
        tui_fill(sf, area, ' ', A(TUI_WHITE, TUI_BLACK));
#if LS_TUI_HAS_COMPACT
        char qv[N_QUICK][16];
        ls_btn_t tb[N_QUICK + 2];
        for (int i = 0; i < N_QUICK; i++) {
            const char *v = ls_quick_state(&QUICK[i]);
            snprintf(qv[i], sizeof(qv[i]), "%s", v ? v : "");
            for (char *c = qv[i]; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
            tb[i] = (ls_btn_t){ QUICK[i].key == 'm' ? "Map" : QUICK[i].label, qv[i][0] ? qv[i] : NULL, QUICK[i].key, false, s_busy && QUICK[i].key == 'r', false };
        }
        tb[N_QUICK] = (ls_btn_t){ "View", s_sky_mode ? "sky" : "details", 'v', s_sky_mode, false, false };
        tb[N_QUICK + 1] = (ls_btn_t){ "Options", NULL, 'o', false, false, false };
        s_quick_rect = s_view_hit = s_options_hit = tui_rect_make(0, -1, 0, 0);
        body = ls_dab_frame(sf, area, &DAB, tb, N_QUICK + 2, ls_gps_fix_current(&g, esp_timer_get_time()) ? "fix" : "no fix");
        body = tui_rect_make(body.x + 1, body.y, body.w - 2, body.h);
#endif
        char state[60], health[80];
        state_line(state, sizeof(state), &g);
        ls_tui_status_set(state, NULL);
        const int half = body.w / 2;
        const tui_rect rg = ls_dui_group(sf, tui_rect_make(body.x, body.y, half - 1, 4), "Receiver");
        tui_put_str(sf, rg, rg.x + 1, rg.y, state, A(state_hue(&g), TUI_BLACK));
        const char *dx = diagnosis(&g);
        tui_put_str(sf, rg, rg.x + 1, rg.y + 1, dx ? dx : "position good", LS_ATTR_DIM);
        const tui_rect tg = ls_dui_group(sf, tui_rect_make(body.x + half, body.y, body.w - half, 4), "Track log");
        const esp_err_t te = ls_track_rec_error();
        if (te != ESP_OK)
            LS_SNPRINTF(t_scr_gps_track_failed_s_resume, health, sizeof(health), "TRACK FAILED: %s / resume %s", te == ESP_ERR_NOT_FOUND ? "no SD card" : esp_err_to_name(te), ls_track_rec_requested() ? "ON" : "OFF");
        else LS_SNPRINTF(t_scr_gps_track_s_d_points, health, sizeof(health), "TRACK %s / %d points", ls_track_rec_running() ? (ls_gps_fix_current(&g, esp_timer_get_time()) ? "RECORDING" : "WAIT FIX") : "STOPPED", ls_track_points());
        tui_put_str(sf, tg, tg.x + 1, tg.y, health, A(ls_track_rec_running() ? TUI_GREEN : TUI_YELLOW, TUI_BLACK));
        tui_put_str(sf, tg, tg.x + 1, tg.y + 1, s_busy ? "Working on SD card" : s_result[0] ? s_result : "", LS_ATTR_DIM);
        body.y += 4;
        body.h -= 4;
        if (s_sky_mode) { draw_skyview(sf, body, &g); return; }
    } else {
    const bool framed=ls_tui_is_wide() && body.w>=85 && body.h>=22;
    tui_rect summary=body;
    if(framed) {
        s_view_hit=tui_rect_make(body.x,body.y,body.w/2-1,5);
        ls_panel_box(sf,s_view_hit,"VIEW",TUI_CYAN);
        summary=tui_rect_make(body.x+body.w/2,body.y,body.w-body.w/2,5);
        ls_panel_box(sf,summary,"TRACK LOG",TUI_CYAN);
    } else {
        /* Unframed, the receiver's state takes the row under the toggle and
           the track lines move down one. */
        s_view_hit=tui_rect_make(body.x,body.y,body.w,2);
        summary=tui_rect_make(body.x,body.y+1,body.w,body.h-1);
    }
    tui_put_str(sf,framed?s_view_hit:body,body.x+2,body.y+(framed?1:0),ls_tui_keyboard_mode()?(s_sky_mode?"[V] SKY / switch to receiver details":"[V] DETAILS / switch to satellite sky"):(s_sky_mode?"[ SKY ]  Tap for receiver details":"[ DETAILS ]  Tap for satellite sky"),A(TUI_CYAN|TUI_BRIGHT,TUI_BLACK));
    char health[80];
    const esp_err_t track_error=ls_track_rec_error();
    if(track_error!=ESP_OK)
        LS_SNPRINTF(t_scr_gps_track_failed_s_resume, health,sizeof(health),"TRACK FAILED: %s / resume %s",track_error==ESP_ERR_NOT_FOUND?"no SD card":esp_err_to_name(track_error),ls_track_rec_requested()?"ON":"OFF");
    else LS_SNPRINTF(t_scr_gps_track_s_d_points, health,sizeof(health),"TRACK %s / %d points",ls_track_rec_running()?(ls_gps_fix_current(&g,esp_timer_get_time())?"RECORDING":"WAIT FIX"):"STOPPED",ls_track_points());
    tui_put_str(sf,summary,summary.x+2,summary.y+1,health,A(ls_track_rec_running()?TUI_GREEN:TUI_YELLOW,TUI_BLACK));
    uint32_t seconds=0;bool epoch=false;
    char stamp[LS_TIME_STAMP_MAX];
    if(ls_track_last_time(&seconds,&epoch)) {
        if(epoch) {
            /* Stored track epochs also cover historical dates before 2024. */
            const time_t t=(time_t)seconds;
            struct tm utc;
#ifdef _WIN32
            gmtime_s(&utc,&t);
#else
            gmtime_r(&t,&utc);
#endif
            strftime(stamp,sizeof(stamp),"%Y-%m-%dT%H:%M:%SZ",&utc);
        } else ls_time_render_stamp_at(stamp,sizeof(stamp),0,(int64_t)seconds*1000000);
        snprintf(health,sizeof(health),"LAST POINT %s",stamp);
    } else LS_SNPUTS(t_scr_gps_last_point_none_saved, health, sizeof(health), "LAST POINT -- / none saved");
    tui_put_str(sf,summary,summary.x+2,summary.y+2,s_busy?"Working on SD card":s_result[0]?s_result:health,LS_ATTR_DIM);
    /* The whole row opens OPTIONS, not just the eleven cells of its key. */
    s_options_hit=tui_rect_make(summary.x+2,summary.y+3,summary.w-4,1);
    tui_put_str(sf,summary,s_options_hit.x,s_options_hit.y,"[ OPTIONS ]",A(TUI_CYAN,TUI_BLACK));
    {
        char state[60];state_line(state,sizeof(state),&g);
        if(framed) tui_put_str(sf,s_view_hit,s_view_hit.x+2,s_view_hit.y+2,state,A(state_hue(&g),TUI_BLACK));
        else tui_put_str(sf,body,body.x+2,body.y+1,state,A(state_hue(&g),TUI_BLACK));
    }
    const int header_h=5;
    body.y+=header_h;body.h-=header_h;
    if(s_sky_mode) {
        draw_skyview(sf,body,&g);
        if(ctl_h)ls_quick_draw_posture(sf,s_quick_rect,ls_tui_is_wide(),QUICK,N_QUICK);
        return;
    }
    }

    /* State, as the biggest thing on the screen. */
    {
        char w[32];
        if (view_of(&g) == VIEW_NO_FIX)
            snprintf(w, sizeof(w), "NO FIX (%u tracked)", g.sats_tracked);
        else
            snprintf(w, sizeof(w), "%s", state_word(&g));
        tui_rect band = tui_rect_make(body.x, body.y, body.w, 3);
        if (desk) {    /* a desk window: the state lit on a VFD */
            const uint8_t h = state_hue(&g) & 7;
            ls_dui_vfd(sf, band, w, LS_DUI_VFD_SMALL | (h == TUI_GREEN ? LS_DUI_VFD_GREEN : h == TUI_CYAN ? LS_DUI_VFD_CYAN : LS_DUI_VFD_AMBER));
        } else {
        tui_fill(sf, band, LS_TUI_SHADE_25, A(state_hue(&g), TUI_BLACK));
        tui_put_str(sf, body, body.x + (body.w - (int)strlen(w)) / 2,
                    body.y + 1, w, A(state_hue(&g) | TUI_BRIGHT, TUI_BLACK));
        if (g.alive)
            tui_put_char(sf, body, body.x + body.w - 3, body.y + 1,
                         (char)(LS_TUI_SHADE_25 + (s_pulse & 3)),
                         A(state_hue(&g) | TUI_BRIGHT, TUI_BLACK));
        }
    }

    tui_rect rest = tui_rect_make(body.x, body.y + 4, body.w, body.h - 4);
    if (rest.h < 4) {
        if (ctl_h) ls_quick_draw_posture(sf, s_quick_rect, ls_tui_is_wide(), QUICK, N_QUICK);
        return;
    }

    /* Portrait stacks the three panels; landscape puts SKY and WIRE beside
       the position.

       A 27 row grid minus the chrome is twenty rows and the three stacked
       want twenty-six, so stacking them anyway dropped SKY and WIRE off the
       bottom - and WIRE is the counters, which is to say the whole basis of
       the diagnosis line in POSITION. A screen that keeps the conclusion and
       discards the evidence is worse than one that shows neither. */
    if (ls_tui_is_wide()) {
        tui_rect left, right;
        ls_tui_split(rest, &left, &right);
        draw_position(sf, tui_rect_make(left.x, left.y, left.w - 1, 9), &g);
        if (left.h >= 16)
            draw_track(sf, tui_rect_make(left.x, left.y + 10, left.w - 1, left.h - 10));
        draw_sky(sf, tui_rect_make(right.x, right.y, right.w, 6), &g);
        if (right.h > 8)
            draw_wire(sf, tui_rect_make(right.x, right.y + 7, right.w, 6), &g);
    } else {

        int y = rest.y;
        draw_position(sf, tui_rect_make(rest.x, y, rest.w, 9), &g);
        y += 10;
        if (y + 6 <= rest.y + rest.h) {
            draw_sky(sf, tui_rect_make(rest.x, y, rest.w, 6), &g);
            y += 7;
        }
        /* The plot wants to be as round and as big as the room allows. Its
           height drives its width through the cell aspect, so it is sized in
           rows and the box follows. */
        {
            int h = rest.y + rest.h - y - 7;      /* leave room for TRACK */
            if (h > 17) h = 17;
            if (h >= 9) {
                draw_skyview(sf, tui_rect_make(rest.x, y, rest.w, h), &g);
                y += h + 1;
            }
        }
        if (y + 6 <= rest.y + rest.h) {
            draw_track(sf, tui_rect_make(rest.x, y, rest.w, 6));
            y += 7;
        }
        if (y + 6 <= rest.y + rest.h)
            draw_wire(sf, tui_rect_make(rest.x, y, rest.w, 6), &g);
    }

    if (ctl_h) ls_quick_draw_posture(sf, s_quick_rect, ls_tui_is_wide(), QUICK, N_QUICK);
}

/* Started on the way in, as the FIELD apps start it: a screen about the
   receiver should not open on a receiver nobody has started. Left running
   on the way out, as they leave it. */
static void enter(void)
{
    if (!ls_gps_running()) (void)ls_gps_start();
}

/* ---------------------------------------------------------------- input -- */

static bool key(ls_tk_t k, char ch)
{
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && ls_dab_key(&DAB, k, ch)) return true;
#endif
    if(k==LS_TK_CHAR && ls_opt_key(&GPS_CTX,ch)) return true;
    if(s_busy && k==LS_TK_CHAR && (ch=='r'||ch=='R')) return true;
    if(k==LS_TK_CHAR && (ch=='v'||ch=='V')) {s_sky_mode=!s_sky_mode;return true;}
    if(k==LS_TK_DOWN || k==LS_TK_RIGHT || k==LS_TK_UP || k==LS_TK_LEFT ||
       (k==LS_TK_CHAR && (ch=='j'||ch=='J'||ch=='k'||ch=='K'))) {
        if(s_sky_count) s_sky_selected=(s_sky_selected+(k==LS_TK_DOWN||k==LS_TK_RIGHT||ch=='j'||ch=='J'?1:s_sky_count-1))%s_sky_count;
        return true;
    }
    if (k == LS_TK_CHAR)
        return ls_quick_key(ch, QUICK, N_QUICK, ls_quick_grant_builtin(), NULL);
    return false;
}

static bool touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && ls_dab_touch(&DAB, col, row)) return true;
#endif
    if(tui_rect_contains(s_options_hit,col,row)) {ls_opt_open(&GPS_CTX);return true;}
    if(s_sky_drawn) {
        int i=ls_skyview_touch(col,row);
        if(i>=0) {s_sky_selected=i;return true;}
        if((i==-2 || i==-3) && s_sky_count) {
            s_sky_selected=(s_sky_selected+(i==-3?1:s_sky_count-1))%s_sky_count;
            return true;
        }
    }
    if(s_busy && tui_rect_contains(s_quick_rect,col,row)) return true;
    if(tui_rect_contains(s_view_hit,col,row)) {s_sky_mode=!s_sky_mode;return true;}
    if (s_quick_rect.h > 0 && row >= s_quick_rect.y &&
        row < s_quick_rect.y + s_quick_rect.h)
        return ls_quick_touch(col, row, QUICK, N_QUICK,
                              ls_quick_grant_builtin(), NULL);
    return false;
}

const ls_tui_screen_t ls_scr_gps = {
    .name = "GPS",
    .hint = "V sky/details  G receiver  R track  M map  Arrows/J/K satellite  O options",
    .enter = enter,
    .leave = NULL,
    .draw = draw,
    .key = key,
    .touch = touch,
};
