/* SYSTEM > UPDATE > C6 FIRMWARE. All file/RPC work belongs to the backend. */
#include "ls_c6_view.h"
#include "ls_slide.h"
#include "ls_deskui.h"
#include "ls_action.h"
#include "esp_attr.h"
#include "ls_options.h"
#include "ls_value.h"
#include "ls_glyph.h"
#include "ls_radio_panel.h"
#include "ls_box.h"
#include "../../../main/ls_c6_core.h"
#include <stdio.h>
#include <string.h>
#include "ls_textpack.h"

EXT_RAM_BSS_ATTR static char s_path[192];
static bool s_force, s_confirm;
static void review(const ls_opt_t *o);
static void inspect(void);
EXT_RAM_BSS_ATTR static char s_notice[80];

static bool blocked(void)
{
    ls_val_t value;
    return !ls_value_read("c6.busy", &value, NULL) || value.i != 0;
}
static const char *why_not(const ls_opt_t *o)
{
    (void)o;
    return blocked() ? "Busy or radios inhibited; see status" : NULL;
}
static const char *path_get(const ls_opt_t *o) { (void)o; return s_path; }
static void path_set(const ls_opt_t *o, const char *path)
{
    (void)o;
    if (blocked()) return;
    snprintf(s_path, sizeof(s_path), "%s", path);
    s_confirm = false;
    inspect();
}
static int force_get(const ls_opt_t *o) { (void)o; return s_force; }
static void force_set(const ls_opt_t *o, int value) { (void)o; s_force = value != 0; }
static void install(const ls_opt_t *o)
{
    (void)o;
    if (!s_confirm || blocked()) { s_confirm = false; return; }
    s_confirm = false;
    ls_args_t args = {.n = 2, .v = {{.kind = LS_VAL_TEXT, .s = s_path},
                                   {.kind = LS_VAL_BOOL, .i = s_force}}};
    ls_val_t out;
    ls_act_status_t rc;
    if (s_force || strcmp(s_path, LS_C6_DEFAULT_PATH)) /* a chosen file or force: exactly that */
        rc = ls_action_call("c6.update", &args, &out, LS_CAP_STORE | LS_CAP_POWER);
    else { /* normal path: SD image if present, else download, then install */
        args.n = 0;
        rc = ls_action_call("c6.auto", &args, &out, LS_CAP_STORE | LS_CAP_POWER);
    }
    s_force = false; /* one request, never a persistent downgrade permission */
    snprintf(s_notice, sizeof(s_notice), "%s", rc == LS_ACT_OK ? "" : ls_act_status_str(rc));
}
static const ls_opt_t IMAGE[] = {
    {.label = "SD image", .kind = LS_OPT_TEXT, .text = path_get, .set_text = path_set,
     .max = 191, .why_not = why_not},
};
static const ls_opt_ctx_t IMAGE_MENU = {.name = "IMAGE", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(IMAGE)};
static const ls_opt_t POLICY[] = {
    {.label = "Force same/older version", .kind = LS_OPT_TOGGLE, .get = force_get,
     .set = force_set, .why_not = why_not},
};
static const ls_opt_ctx_t POLICY_MENU = {.name = "VERSION", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(POLICY)};
static const ls_opt_t OPTIONS[] = {
    {.label = "Image", .kind = LS_OPT_MENU, .sub = &IMAGE_MENU},
    {.label = "Version policy", .kind = LS_OPT_MENU, .sub = &POLICY_MENU},
    {.label = "Review installation", .kind = LS_OPT_ACTION, .act = review, .why_not = why_not, .leaves = true},
};
static const ls_opt_ctx_t MENU = {.name = "C6 FIRMWARE", .job = -1, .radio = LS_RSEL_NONE,
    LS_OPT_ROWS(OPTIONS), .back_to_screen = true, .menu_arrows = true};


static long number(const char *path, long fallback)
{
    ls_val_t v;
    return ls_value_read(path, &v, NULL) && v.kind == LS_VAL_INT ? v.i : fallback;
}
static void text_value(const char *path, char *out, size_t cap)
{
    ls_val_t v;
    snprintf(out, cap, "%s", ls_value_read(path, &v, NULL) &&
             v.kind == LS_VAL_TEXT && v.s && *v.s ? v.s : "not checked");
}
static void inspect(void)
{
    if (blocked()) return;
    ls_args_t args = {.n = 1, .v = {{.kind = LS_VAL_TEXT, .s = s_path}}};
    ls_val_t out;
    ls_act_status_t rc = ls_action_call("c6.inspect", &args, &out, LS_CAP_STORE | LS_CAP_POWER);
    snprintf(s_notice, sizeof(s_notice), "%s", rc == LS_ACT_OK ? "" : ls_act_status_str(rc));
}
void ls_c6_view_enter(void)
{
    s_confirm = false;
    s_force = false;
    s_notice[0] = 0;
    if (!s_path[0]) snprintf(s_path, sizeof(s_path), "%s", LS_C6_DEFAULT_PATH);
    if (number("c6.stage", -1) == -1) inspect();
}
void ls_c6_view_leave(void) { s_confirm = false; s_force = false; }
static void review(const ls_opt_t *o)
{
    (void)o;
    if (!blocked()) s_confirm = true;
}

/* Word wrapping keeps backend refusal messages complete at either aspect. */
static int paragraph(tui_surface *sf, tui_rect in, int y, const char *text, uint8_t hue)
{
    while (*text && y < in.y + in.h && in.w > 2) {
        char line[240];
        size_t count = strlen(text), width = (size_t)(in.w - 2);
        if (width >= sizeof(line)) width = sizeof(line) - 1;
        if (count > width) {
            count = width;
            while (count > 0 && text[count] != ' ') --count;
            if (!count) count = width;
        }
        memcpy(line, text, count); line[count] = 0;
        ls_safe_line(sf, in, y++, line, TUI_ATTR(hue, TUI_BLACK));
        text += count;
        while (*text == ' ') ++text;
    }
    return y;
}
static void figures(tui_surface *sf, tui_rect r, const char *word, uint8_t hue)
{
    int n = (int)strlen(word), w = r.w / (n ? n : 1);
    if (w > 8) w = 8;
    int x = r.x + (r.w - n * w) / 2;
    for (int i = 0; i < n; ++i)
        ls_glyph_draw_line(sf, tui_rect_make(x + i*w, r.y, w, r.h), word[i],
                      TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK));
}
/* Computed pins and shared stroke glyphs: no bitmap/table or frame buffer. */
static void emblem(tui_surface *sf, tui_rect r, uint8_t hue, long sent, long size)
{
    int w = r.w > 30 ? 30 : r.w - 4;
    const bool compact = r.h < 26;
    int x = r.x + (r.w - w)/2, y = r.y + 2;
    int height = compact ? 7 : 10;
    tui_rect chip = tui_rect_make(x, y, w, height);
    ls_radio_bezel(sf, chip, "ESP32 / C6");
    for (int pin = 3; pin < w - 2; pin += 3) {
        tui_put_char(sf, r, x + pin, y - 1, '|', TUI_ATTR(TUI_CYAN, TUI_BLACK));
        tui_put_char(sf, r, x + pin, y + height, '|', TUI_ATTR(TUI_BLUE, TUI_BLACK));
    }
    figures(sf, tui_rect_make(x+2,y+(compact ? 1 : 2),w-4,5), "C6", hue);
    if (!compact) ls_safe_line(sf, chip, y+8, "NETWORK ADAPTER", LS_ATTR_DIM);
    for (int j = 0; j < (compact ? 3 : 4); ++j) {
        tui_put_char(sf,r,x-1,y+2+j*2,'-',TUI_ATTR(TUI_MAGENTA,TUI_BLACK));
        tui_put_char(sf,r,x+w,y+2+j*2,'-',TUI_ATTR(TUI_CYAN,TUI_BLACK));
    }
    /* Slot fill advances only on acknowledged bytes; stopped data is still. */
    int yy = y+height+2, bw = w-4;
    ls_safe_line(sf,r,yy,LS_TEXT(t_ls_c6_view_sd_p4_inactive_slot, "SD  >  P4  >  INACTIVE SLOT"),TUI_ATTR(TUI_CYAN,TUI_BLACK));
    if (yy+2 < r.y+r.h) {
        ls_meter_ascii(sf,r,x+2,yy+2,bw,size>0?(float)sent/size:0,hue);
        tui_put_str(sf,r,x+2,yy+1,"0",LS_ATTR_DIM);
        tui_put_str(sf,r,x+2+bw/2-1,yy+1,"50",LS_ATTR_DIM);
        tui_put_str(sf,r,x+2+bw-4,yy+1,"100%",LS_ATTR_DIM);
    }
}
/* In a desk window the C6 page is a dialog like UPDATE's: a menu bar, the
   versions and the image as form rows, the steps with a progress bar and
   the percent on a VFD, the checks and the way back in a well of words,
   and the buttons at the bottom right; Install... asks first, as the
   handheld's REVIEW does. The chip art and the big word are the handheld's. */
#if LS_TUI_HAS_COMPACT
enum { C6C_BACK = 1, C6C_OPTIONS, C6C_CHECK, C6C_INSTALL };
static EXT_RAM_BSS_ATTR ls_dui_hits_t s_hits;
static EXT_RAM_BSS_ATTR ls_dui_appbar_t s_bar;
static bool s_desk;

static void c6_menu(ls_dui_menu_t *m, int which)
{
    (void)which;
    const int off = blocked() ? LS_DUI_OFF : 0;
    if (s_confirm) {
        ls_dui_menu_item(m, "Confirm the install", "Y", C6C_INSTALL, off);
        ls_dui_menu_item(m, "Cancel", "Esc", C6C_BACK, 0);
        return;
    }
    ls_dui_menu_item(m, "Install...", "I", C6C_INSTALL, off);
    ls_dui_menu_item(m, "Check the SD image", "R", C6C_CHECK, off);
    ls_dui_menu_item(m, "Options...", "O", C6C_OPTIONS, off);
    ls_dui_menu_rule(m);
    ls_dui_menu_item(m, "Back to UPDATE", "Esc", C6C_BACK, 0);
}

/* Check, prepare, write, verify, boot: done ticked, the one under way
   pointed at, a failure crossed at the step it stopped. */
static void c6_steps(tui_surface *sf, tui_rect clip, int x, int y, long stage, long sent)
{
    static const char *const NAME[] = { "Check", "Prepare", "Write", "Verify", "Boot" };
    int at = -1;
    switch (stage) {
    case LS_C6_VALIDATE: at = 0; break;
    case LS_C6_STOP: case LS_C6_BEGIN: at = 1; break;
    case LS_C6_WRITE: at = 2; break;
    case LS_C6_END: at = 3; break;
    case LS_C6_ACTIVATE: case LS_C6_WAIT: at = 4; break;
    case LS_C6_DONE: at = 5; break;
    default: break;
    }
    const int failed = stage == LS_C6_FAILED ? (sent > 0 ? 2 : 0) : -1;
    const uint8_t dim = ls_ink(LS_INK_DIM, LS_ATTR_DIM);
    for (int i = 0; i < 5; i++) {
        if (i) { tui_put_str(sf, clip, x, y, " > ", dim); x += 3; }
        int cp = LS_SHAPE_DOT;
        uint8_t mark = dim, word = dim;
        if (i == failed) { cp = LS_SHAPE_TIMES; mark = word = ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK)); }
        else if (i == at) { cp = LS_SHAPE_RIGHT; mark = word = ls_ink(LS_INK_ACCENT, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)); }
        else if (i < at || (failed >= 0 && i < failed)) {
            cp = LS_SHAPE_CHECK;
            mark = ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
            word = ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
        ls_box_put(sf, clip, x, y, cp, mark);
        tui_put_str(sf, clip, x + 2, y, NAME[i], word);
        x += 2 + (int)strlen(NAME[i]);
    }
}

static void c6_desk(tui_surface *sf, tui_rect a, long stage, long sent, long size, long boot, bool off,
                    bool unavailable, bool failed, bool done)
{
    s_desk = true;
    s_hits.n = 0;
    tui_fill(sf, a, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    static const char *const TITLES[] = { "C6 firmware" };
    ls_dui_appbar_draw(sf, tui_rect_make(a.x, a.y, a.w, 1), &s_bar, TITLES, 1, TUI_CYAN, c6_menu);
    const uint8_t text = ls_ink(LS_INK_TEXT, TUI_ATTR(TUI_WHITE, TUI_BLACK));
    const uint8_t strong = ls_ink(LS_INK_STRONG, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK));
    const tui_rect in = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, a.h - 1);
    int y = in.y;
    char old[32], image[32], current[32], status[240], line[240];
    text_value("c6.old", old, sizeof(old));
    text_value("c6.image", image, sizeof(image));
    text_value("c6.new", current, sizeof(current));
    text_value("c6.state", status, sizeof(status));
    if (unavailable) LS_SNPUTS(t_ls_c6_view_c6_updater_unavailable_in, status, sizeof(status), "C6 updater unavailable in this build.");
    ls_tui_status_set(status, NULL);

    /* The versions and the image. */
    const tui_rect vg = ls_dui_group(sf, tui_rect_make(in.x, y, in.w, 6), "C6 radio firmware");
    const int lw = 15;
    ls_dui_prop(sf, vg, vg.x + 1, vg.y, lw, "Running", old, 0, strong);
    ls_dui_prop(sf, vg, vg.x + 1, vg.y + 1, lw, done ? "Now running" : "SD image", done ? current : image, 0,
                ls_ink(LS_INK_ACCENT, TUI_ATTR(TUI_MAGENTA | TUI_BRIGHT, TUI_BLACK)));
    ls_dui_prop(sf, vg, vg.x + 1, vg.y + 2, lw, "Image file", s_path, 0, text);
    const char *word = s_confirm ? "Waiting for your approval" : unavailable ? "Not in this build" : failed ? "Stopped"
                     : done ? "Done, version verified" : stage == LS_C6_IDLE || stage < 0 ? "Ready" : "Installing";
    ls_dui_prop(sf, vg, vg.x + 1, vg.y + 3, lw, "State", word, 0,
                failed ? ls_ink(LS_INK_BAD, TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK))
                       : done ? ls_ink(LS_INK_GOOD, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK)) : strong);
    y += 6;

    /* The steps, the bar and the figures. */
    const tui_rect pg = ls_dui_group(sf, tui_rect_make(in.x, y, in.w, 5), "Progress");
    const int vfd_w = pg.w >= 60 ? 14 : 0;
    const int bw = pg.w - 2 - (vfd_w ? vfd_w + 2 : 0);
    c6_steps(sf, pg, pg.x + 1, pg.y, stage, sent);
    const int pm = size > 0 && (stage >= LS_C6_WRITE || failed) ? (int)((int64_t)sent * 1000 / size)
                 : done ? 1000 : -1;
    ls_dui_progress(sf, pg, pg.x + 1, pg.y + 1, bw, pm, NULL);
    LS_SNPRINTF(t_ls_c6_view_ld_ld_bytes_acknowledged, line, sizeof(line), "%ld / %ld bytes acknowledged", sent, size);
    ls_safe_line(sf, tui_rect_make(pg.x + 1, pg.y + 2, bw, 1), pg.y + 2, line, text);
    if (vfd_w) {
        char fig[16] = "";
        if (pm >= 0) snprintf(fig, sizeof(fig), "%3d", pm / 10);
        ls_dui_vfd(sf, tui_rect_make(pg.x + pg.w - vfd_w - 1, pg.y, vfd_w, 3), fig, LS_DUI_VFD_GREEN);
    }
    y += 5;

    /* What the checks are and what to do next, in words. */
    const int by = in.y + in.h - 2;
    const tui_rect w = ls_dui_well(sf, tui_rect_make(in.x, y, in.w, by - 1 - y), "Notes");
    if (w.h > 0) {
        const tui_rect t = tui_rect_make(w.x + 1, w.y, w.w - 1, w.h);
        int ty = t.y;
        ty = paragraph(sf, t, ty, status, failed ? TUI_RED | TUI_BRIGHT : TUI_WHITE);
        if (s_notice[0]) ty = paragraph(sf, t, ty, s_notice, TUI_RED | TUI_BRIGHT);
        if (s_confirm) {
            ty = paragraph(sf, t, ty, LS_TEXT(t_ls_c6_view_recheck_sd_sha_256, "Use the SD image, or download it (Wi-Fi) and check it; stop Wi-Fi/BLE; write the C6 spare slot; verify the new version. KEEP POWER ON."), TUI_WHITE);
            ty = paragraph(sf, t, ty, LS_TEXT(t_ls_c6_view_wi_fi_ble_stay, "The board restarts by itself when done."), TUI_YELLOW | TUI_BRIGHT);
            ty = paragraph(sf, t, ty, s_force ? "FORCE ON: same/older version permitted once." : "Only a newer version is allowed.", TUI_YELLOW);
        } else {
            ty = paragraph(sf, t, ty, unavailable ? "Return to UPDATE; no C6 action is available." : failed ? (boot ? "Boot not verified. Inspect C6 before retrying." : "Old C6 image remains selected.") :
                           "C6 target + SHA-256 + power + version are checked before writing.", TUI_WHITE);
            ty = paragraph(sf, t, ty, done ? "Reboot P4 to use Wi-Fi/BLE again." : "Provisioned two-slot layout required. Keep power connected.", TUI_YELLOW);
        }
        paragraph(sf, t, ty, LS_TEXT(t_ls_c6_view_if_c6_fails_to, "Cable recovery is only for a C6 that no longer boots."), TUI_YELLOW);
    }

    /* The buttons. */
    if (s_confirm) {
        const char *const labels[] = { "Cancel", "&Confirm install" };
        ls_dui_buttons(sf, tui_rect_make(in.x, by, in.w, 1), labels, 2, 1, off ? 2u : 0u, 12, LS_DUI_B_FRAME, C6C_BACK, &s_hits);
        for (int i = 0; i < s_hits.n; i++) if (s_hits.cmd[i] == C6C_BACK + 1) s_hits.cmd[i] = C6C_INSTALL;
    } else {
        const char *const labels[] = { "&Back", "&Options...", "Check &SD", "&Install..." };
        ls_dui_buttons(sf, tui_rect_make(in.x, by, in.w, 1), labels, 4, 3, off ? 14u : 0u, 12, LS_DUI_B_FRAME, C6C_BACK, &s_hits);
    }
    ls_dui_appbar_popup(sf, a, &s_bar);
}
#endif /* LS_TUI_HAS_COMPACT */

#if LS_HAS_SLIDES
/* The square glass: the versions, the state in large, the bytes, what to
   know, and one row of keys. Same facts and same order of keys as below. */
static void square(tui_surface *sf, tui_rect a, long stage, long sent, long size, long boot, bool off,
                   bool unavailable, bool failed, bool done, uint8_t hue, const char *label)
{
    char v[32], status[240], line[96];
    int y = a.y + 1;
    const char *const id[2] = { "c6.old", "c6.image" }, *const what[2] = { "Wi-Fi chip runs", "Image to install" };
    for (int i = 0; i < 2; i++, y++) {
        text_value(i == 0 && done ? "c6.new" : id[i], v, sizeof(v));
        tui_put_str(sf, a, a.x + 2, y, what[i], LS_ATTR_DIM);
        tui_put_str(sf, a, a.x + 20, y, v, TUI_ATTR((i ? TUI_MAGENTA : TUI_WHITE) | TUI_BRIGHT, TUI_BLACK));
    }
    char num[32];
    text_value("c6.state", status, sizeof(status));
    const bool nofile = failed && !unavailable && strstr(status, "Cannot open SD image") != NULL;
    if (nofile) { label = "READY"; hue = TUI_CYAN; }
    if (stage == LS_C6_WRITE) { snprintf(num, sizeof(num), "%ld", size > 0 ? sent * 100 / size : 0); label = num; }
    figures(sf, tui_rect_make(a.x + 1, y + 1, a.w - 2, 5), label, hue);
    y += 7;
    if (size > 0) {
        ls_meter_ascii(sf, a, a.x + 2, y++, a.w - 4, (float)sent / size, hue);
        snprintf(line, sizeof(line), "%ld of %ld bytes written", sent, size);
        tui_put_str(sf, a, a.x + 2, y++, line, TUI_ATTR(TUI_CYAN, TUI_BLACK));
    }
    if (unavailable) snprintf(status, sizeof(status), "This build cannot update the Wi-Fi chip.");
    if (nofile) snprintf(status, sizeof(status), "No Wi-Fi chip file on the card. Nothing was written.");
    const tui_rect t = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 5);
    y = paragraph(sf, t, y + 1, status, nofile ? TUI_YELLOW | TUI_BRIGHT : failed ? TUI_RED | TUI_BRIGHT : TUI_WHITE);
    if (s_notice[0]) y = paragraph(sf, t, y, s_notice, TUI_RED | TUI_BRIGHT);
    if (s_confirm) {
        y = paragraph(sf, t, y + 1, "Wi-Fi and Bluetooth stop while it writes. The board restarts by itself when done.", TUI_YELLOW | TUI_BRIGHT);
        paragraph(sf, t, y, s_force ? "The same or an older version is allowed, once." : "Only a newer version is allowed.", TUI_CYAN);
    } else if (failed && !unavailable && !nofile)
        paragraph(sf, t, y + 1, boot ? "The new image was not confirmed running." : "The Wi-Fi chip still runs its old image.", TUI_YELLOW);
    else if (!done && !unavailable)
        paragraph(sf, t, y + 1, "The chip, the file, the power and the version are checked before anything is written.", TUI_CYAN);
    const ls_btn_t k[] = {
        { .label = s_confirm ? "CANCEL" : "BACK" },
        { .label = s_confirm ? "INSTALL" : "UPDATE", .key = s_confirm ? 'y' : 'i', .on = s_confirm, .dim = off },
        { .label = "CHECK SD", .key = 'r', .dim = off || s_confirm },
        { .label = "OPTIONS", .key = 'o', .dim = off || s_confirm } };
    ls_btn_bar_square(sf, tui_rect_make(a.x + 1, a.y + a.h - 4, a.w - 2, 4), k, 4, -1, LS_BTN_SLOT_SCREEN);
}
#endif

void ls_c6_view_draw(tui_surface *sf, tui_rect a)
{
    const bool off = blocked();
    long stage = number("c6.stage", -2), sent = number("c6.sent",0), size = number("c6.size",0);
    long boot = number("c6.boot",0);
    const bool unavailable = stage == -2;
    const bool failed = unavailable || stage == LS_C6_FAILED, done = stage == LS_C6_DONE;
    const uint8_t hue = failed ? TUI_RED : done ? TUI_GREEN : s_confirm ? TUI_MAGENTA :
                        stage >= LS_C6_STOP ? TUI_YELLOW : TUI_CYAN;
    const char *label = s_confirm ? "REVIEW" : unavailable ? "OFFLINE" : failed ? "STOP" : done ? "DONE" :
        stage == LS_C6_VALIDATE ? "CHECK" : stage == LS_C6_STOP ? "QUIET" :
        stage == LS_C6_BEGIN ? "PREP" : stage == LS_C6_END ? "VERIFY" :
        stage == LS_C6_ACTIVATE ? "BOOT" : stage == LS_C6_WAIT ? "LINK" : "READY";
#if LS_TUI_HAS_COMPACT
    s_desk = false;
    if (ls_dui_desk()) { c6_desk(sf, a, stage, sent, size, boot, off, unavailable, failed, done); return; }
#endif
#if LS_HAS_SLIDES
    if (ls_tui_is_square()) {
        square(sf, a, stage, sent, size, boot, off, unavailable, failed, done, hue, label);
        return;
    }
#endif
    ls_btn_t buttons[] = {{s_confirm ? "CANCEL" : "BACK", "ESC", 0, false, false, false},
        {s_confirm ? "CONFIRM" : "UPDATE", s_confirm ? "Y" : "I", s_confirm ? 'y' : 'i', s_confirm, off, false},
        {"CHECK SD", "R", 'r', false, off || s_confirm, false},
        {"OPTIONS", "O", 'o', false, off || s_confirm, false}};
    /* One-row keys in a window; the body takes the rows the raised bar would. */
    const bool desk = ls_tui_compact();
    const int bh = desk ? 1 : 5;
    ls_btn_bar_raised_row(sf,tui_rect_make(a.x,a.y,a.w,bh == 2 ? 1 : bh),buttons,4,-1);
    tui_rect body = tui_rect_make(a.x,a.y+bh,a.w,a.h-bh);
    if (desk) tui_fill(sf,body,' ',TUI_ATTR(TUI_WHITE,TUI_BLACK));
    ls_panel_box(sf,body,s_confirm ? "CONFIRM C6 INSTALL" : "C6 FIRMWARE / SD UPDATE",hue);
    tui_rect in = tui_rect_make(body.x+2,body.y+1,body.w-4,body.h-2);
    /* Side by side also when the page is short: stacked, the text would
       start below a small window's last row. */
    const bool wide = in.w >= 80 || (in.h < 44 && in.w >= 66);
    tui_rect art = in, detail = in;
    if (wide) {
        art.w = 38;
        detail.x += 40; detail.w -= 40;
        /* Only the detail pane skirts the landscape camera, not the screen. */
        tui_rect hole;
        if (ls_tui_cutout(&hole) && hole.x > detail.x && hole.x < detail.x+detail.w)
            detail.w = hole.x-detail.x-2;
    } else {
        art.h = 26;
        detail.y += 27; detail.h -= 27;
    }
    if (desk && wide) {
        /* A desk window: the chip on black glass, the words in a white well. */
        const tui_rect g = ls_dui_glass(sf,tui_rect_make(in.x-1,in.y,40,in.h));
        art = tui_rect_make(g.x,g.y+1,g.w,g.h-1);
        const tui_rect w = ls_dui_well(sf,tui_rect_make(in.x+40,in.y,in.w-39,in.h),NULL);
        detail = tui_rect_make(w.x+1,w.y,w.w-1,w.h);
    }
    int x = art.x+1;
    x = ls_radio_chip(sf,art,x,art.y,"SD",size>0,TUI_CYAN);
    x = ls_radio_chip(sf,art,x,art.y,"WRITE",stage==LS_C6_WRITE,TUI_YELLOW);
    ls_radio_chip(sf,art,x,art.y,"BOOT",done,TUI_GREEN);
    emblem(sf,art,hue,sent,size);
    char num[32];
    if (stage == LS_C6_WRITE) {
        snprintf(num,sizeof(num),"%ld",size>0 ? sent*100/size : 0);
        label = num;
    }
    if (art.y + (wide ? 19 : 23) <= in.y + in.h)                   /* the big word only where it fits */
        figures(sf,tui_rect_make(art.x,art.y+(wide ? 14 : 18),art.w,5),label,hue);
    ls_safe_line(sf,art,art.y+(wide ? 19 : 24),stage==LS_C6_WRITE ? "PERCENT / ACKNOWLEDGED BY C6" :
                 done ? "NEW BOOT + VERSION VERIFIED" : failed ? "NO AUTOMATIC RETRY" :
                 s_confirm ? "YOUR APPROVAL IS REQUIRED" : "KEEP POWER CONNECTED",TUI_ATTR(hue,TUI_BLACK));
    char old[32], image[32], current[32], line[240], status[240];
    text_value("c6.old",old,sizeof(old)); text_value("c6.image",image,sizeof(image));
    text_value("c6.new",current,sizeof(current)); text_value("c6.state",status,sizeof(status));
    if (unavailable) LS_SNPUTS(t_ls_c6_view_c6_updater_unavailable_in, status, sizeof(status), "C6 updater unavailable in this build.");
    if (desk) ls_tui_status_set(status,NULL);
    int y = detail.y;
    y=paragraph(sf,detail,y,done ? "VERIFIED VERSION CHANGE" : "VERSION / PREFLIGHT",TUI_CYAN|TUI_BRIGHT);
    snprintf(line,sizeof(line),done ? "%s -> %s" : "Running C6   %s",old,current);
    y=paragraph(sf,detail,y,line,TUI_WHITE|TUI_BRIGHT);
    snprintf(line,sizeof(line),"SD image     %s",image);
    y=paragraph(sf,detail,y,line,TUI_MAGENTA|TUI_BRIGHT);
    LS_SNPRINTF(t_ls_c6_view_ld_ld_bytes_acknowledged, line,sizeof(line),"%ld / %ld bytes acknowledged",sent,size);
    y=paragraph(sf,detail,y+1,line,TUI_CYAN);
    y=paragraph(sf,detail,y,status,failed ? TUI_RED|TUI_BRIGHT : TUI_WHITE);
    if(s_notice[0]) y=paragraph(sf,detail,y,s_notice,TUI_RED|TUI_BRIGHT);
    if (s_confirm) {
        y=paragraph(sf,detail,y+1,"INSTALL PLAN",TUI_MAGENTA|TUI_BRIGHT);
        y=paragraph(sf,detail,y,LS_TEXT(t_ls_c6_view_recheck_sd_sha_256, "Use the SD image, or download it (Wi-Fi) and check it; stop Wi-Fi/BLE; write the C6 spare slot; verify the new version. KEEP POWER ON."),TUI_WHITE);
        y=paragraph(sf,detail,y+1,LS_TEXT(t_ls_c6_view_wi_fi_ble_stay, "The board restarts by itself when done."),TUI_YELLOW|TUI_BRIGHT);
        y=paragraph(sf,detail,y,s_force ? "FORCE ON: same/older version permitted once." : "Only a newer version is allowed.",TUI_YELLOW);
    } else {
        y=paragraph(sf,detail,y+1,failed ? "RECOVERY / NEXT STEP" : "CHECKS / SAFETY",hue|TUI_BRIGHT);
        y=paragraph(sf,detail,y,unavailable ? "Return to UPDATE; no C6 action is available." : failed ? (boot ? "Boot not verified. Inspect C6 before retrying." : "Old C6 image remains selected.") :
                    "C6 target + SHA-256 + power + version are checked before writing.",TUI_WHITE);
        y=paragraph(sf,detail,y,done ? "Reboot P4 to use Wi-Fi/BLE again." :
                    "Provisioned two-slot layout required. Keep power connected.",TUI_YELLOW);
    }
    y=paragraph(sf,detail,y+1,LS_TEXT(t_ls_c6_view_if_c6_fails_to, "Cable recovery is only for a C6 that no longer boots."),TUI_YELLOW);
    if (y+3 < detail.y+detail.h) {
        y=paragraph(sf,detail,y+1,"IMAGE ON SD",TUI_CYAN|TUI_BRIGHT);
        y=paragraph(sf,detail,y,s_path,TUI_WHITE);
    }
    if (!off && y+2 < detail.y+detail.h)
        paragraph(sf,detail,y+1,s_confirm ? LS_KEYS("Tap CONFIRM [Y] to start / CANCEL [ESC] to keep current firmware.", "Tap CONFIRM to start / CANCEL to keep current firmware.") :
                  LS_KEYS("Tap UPDATE [I] to review / CHECK SD [R] to refresh / OPTIONS [O].", "Tap UPDATE to review / CHECK SD to refresh."),TUI_CYAN);
}
static bool s_back;
bool ls_c6_view_wants_back(void) { const bool b = s_back; s_back = false; return b; }

#if LS_TUI_HAS_COMPACT
/* A desk command; true when it leaves the page. */
static bool c6_run(int c)
{
    switch (c) {
    case C6C_BACK:
        if (s_confirm) { s_confirm = false; return false; }
        return true;
    case C6C_INSTALL: if (s_confirm) install(NULL); else review(NULL); return false;
    case C6C_CHECK: if (!s_confirm) inspect(); return false;
    case C6C_OPTIONS: if (!s_confirm && !blocked()) ls_opt_open(&MENU); return false;
    default: return false;
    }
}
#endif

bool ls_c6_view_key(ls_tk_t key, char ch)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        const int r = ls_dui_appbar_key(&s_bar, key, ch);
        if (r >= 0) { if (c6_run(r)) s_back = true; return true; }
        if (r == LS_DUI_NONE) return true;
    }
#endif
    if (s_confirm) {
        if (key == LS_TK_ESC) { s_confirm = false; return true; }
        if (ch == 'y' || ch == 'Y') install(NULL);
        return true;
    }
    if (ch == 'r' || ch == 'R') { inspect(); return true; }
    if (!blocked() && ls_opt_key(&MENU, ch)) return true;
    if (key == LS_TK_ENTER || ch == 'i' || ch == 'I') { review(NULL); return true; }
    return false;
}
bool ls_c6_view_touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (s_desk) {
        int r = ls_dui_appbar_tap(&s_bar, col, row);
        if (r == LS_DUI_PASS) r = ls_dui_hits_at(&s_hits, col, row);
        if (r >= 0 && c6_run(r)) { ls_c6_view_leave(); return true; }
        return false;
    }
#endif
    int button = ls_btn_hit(col,row);
    if (button == 0) {
        if (s_confirm) { s_confirm=false; return false; }
        ls_c6_view_leave(); return true;
    }
    if (button == 1) { if (s_confirm) install(NULL); else review(NULL); }
    if (button == 2 && !s_confirm) inspect();
    if (button == 3 && !s_confirm && !blocked()) ls_opt_open(&MENU);
    return false;
}

const char *ls_c6_view_hint(void)
{
    if (s_confirm) return "Y confirm install  ESC cancel  TAP filled keys";
    if (blocked()) return "ESC update  TAP BACK  Keep power connected";
    return "I review  R check SD  O options  ESC update  TAP filled keys";
}
