/* The same nine positions on the square and both orientations of the long panel.
   Keep the choice, preview and exit on the glass while browsing the card. */
#include "ls_voice_tray.h"
#include "ls_picker.h"
#include "ls_caption.h"
#include "ls_key_face.h"
#include "ls_tui_touch.h"
#include "audio/speech.h"
#include "audio/audio_out.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int row[] = { 0, 4, -1, 2, 1, 3, 5, 6, 7 };
static const int slot[] = { 0, 1, -1, 2, 3, -1, -1, -1, -1 };

static void advance(voice_tray_t *v, int dir)
{
    const int pages = (v->count + 3) / 4;
    v->at = ((v->at / 4 + pages + dir) % pages) * 4;
}

static void press(voice_tray_t *v, int i, int step)
{
    if (v->list) {
        const int index = v->at / 4 * 4 + slot[i];
        if (i == 2) v->sample(VOICE_TRY_TEXT);
        else if (i == 5) speech_cancel();
        else if (i == 6) advance(v, step < 0 ? -1 : 1);
        else if (i == 7) { speech_cancel(); ls_picker_close(); ls_opt_close(); }
        else if (i == 8) { speech_cancel(); ls_picker_choose(-1); }
        else if (index < v->count) ls_picker_choose(index);
        return;
    }
    if (i == 1) {
        /* Open the choices with STOP beside the sample. */
        if (!speech_available()) return;
        ls_picker_choose(0);
        v->sample(VOICE_TRY_TEXT);
    } else if (i == 2) {
        speech_cancel();
        ls_picker_choose(-1);
    } else if (step && (i == 3 || i == 5)) {
        const ls_opt_t *o = &v->options[row[i]];
        if (!o->why_not || !o->why_not(o)) {
            double n = o->num(o) + step * o->step;
            o->set_num(o, n < o->lo ? o->lo : n > o->hi ? o->hi : n);
        }
    } else ls_picker_choose(row[i]);
}

static const char *const settings[] = {
    "VOICES", "PLAY", "BACK", "", "", "", "ALERTS", "ADS-B", "MESH"
};
static const char *const choices[] = {
    "", "", "PLAY", "", "", "STOP", "PREV", "CLOSE", "BACK"
};

static void draw(voice_tray_t *v, tui_surface *sf, tui_rect a)
{
    const int pages = (v->count + 3) / 4;
    int cw, ch, x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    const uint32_t seq = ls_tui_touch_drags(&x0, &y0, &x1, &y1);
    if (v->list && v->drawn && seq != v->drag && y0 >= a.y*ch &&
        abs(x1-x0) > abs(y1-y0) &&
        (x1-x0 > 5*cw || x0-x1 > 5*cw)) advance(v, x1 < x0 ? 1 : -1);
    v->drag = seq;
    v->drawn = true;
    char name[SPEECH_VOICE_NAME_MAX], title[72], used[SPEECH_VOICE_NAME_MAX];
    speech_voice_used(used, sizeof(used));
    strcpy(name, used);
    bool found = !v->list;
    for (int i = 0; !found && i < v->count; ++i) found = !strcmp(used, v->voice(i));
    for (int i = 0; name[i]; i++) if (name[i] >= 'a' && name[i] <= 'z') name[i] -= 32;
    const bool muted = audio_is_muted();
    const char *status = !speech_available() ? "  NO SPEECH" : !found ? "  MISSING" : muted ? "  MUTED" : "";
    if (v->list)
        snprintf(title, sizeof(title), "VOICE  %s%s  %s %d/%d", name, status,
                 v->at < SPEECH_VOICE_COUNT ? "BUILT IN" : "CARD", v->at/4+1, pages);
    else snprintf(title, sizeof(title), "VOICE  %s%s", name, status);
    ls_ink_unkeep(a);
    tui_fill(sf, a, ' ', TUI_ATTR(TUI_WHITE, TUI_BLACK));
    tui_hline(sf, a, a.x, a.y, a.w, '=', TUI_ATTR(TUI_CYAN, TUI_BLACK));
    ls_caption(sf, a, a.y, title, TUI_ATTR(TUI_BLACK, TUI_CYAN|TUI_BRIGHT));

    /* Three four-row faces and a title fit the shorter square tray.
       The inset of each frame supplies the vertical gap. */
    const int h = (a.h - 1)/3 > 8 ? 8 : (a.h - 1)/3;
    const int gap = (a.h - 1 - 3*h)/4;
    const int top = a.y + 1 + (a.h - 1 - 3*h - 2*gap)/2;
    int sx, sy, x, y;
    const bool down = ls_tui_touch_held(&sx, &sy, &x, &y);
    for (int i = 0; i < 9; ++i) {
        tui_rect r = ls_key_slot(tui_rect_make(a.x, top + i/3*(h+gap), a.w, h), 3, i%3);
        v->hit[i] = r;
        if (v->list && i==6 && pages>1) {
            /* Two half slots share the first column's outside edges.
               Retain one keyboard stop for the left/right shortcut. */
            for (int side=0; side<2; side++) {
                tui_rect half=ls_key_slot(tui_rect_make(a.x,r.y,a.w,h),6,side);
                const bool focus=v->keyboard && v->focus==i;
                const bool held=down && tui_rect_contains(half,sx,sy) && tui_rect_contains(half,x,y);
                ls_key_paint(sf,half,side ? "NEXT" : "PREV",NULL,
                             (focus ? TUI_YELLOW : TUI_CYAN)|TUI_BRIGHT,
                             held || focus,"pager",ls_key_split(a.w,6,side));
            }
            continue;
        }
        char text[24];
        const char *label = v->list ? choices[i] : settings[i];
        bool on = false;
        uint8_t hue = TUI_CYAN | TUI_BRIGHT;
        if (v->list && slot[i] >= 0) {
            const int k = v->at/4*4 + slot[i];
            if (k >= v->count) {
                v->hit[i].w = 0;
                ls_key_paint(sf, r, "-", NULL, TUI_WHITE, false, "tray", ls_key_split(a.w, 3, i%3));
                continue;
            }
            const char *id = v->voice(k);
            on = !strcmp(used, id);
            hue = on ? TUI_GREEN|TUI_BRIGHT : k < SPEECH_VOICE_COUNT ? TUI_WHITE|TUI_BRIGHT : hue;
            const int room=ls_key_room(r,ls_key_split(a.w,3,i%3))-2;
            const int n=(int)strlen(id);
            if (n>room && room>5)
                snprintf(text,sizeof(text),"%d %.*s~%s",slot[i]+1,room-5,id,id+n-4);
            else snprintf(text, sizeof(text), "%d %s", slot[i]+1, id);
            for (int j = 0; text[j]; j++) if (text[j] >= 'a' && text[j] <= 'z') text[j] -= 32;
            label = text;
        } else if (!v->list && i >= 3 && i <= 5) {
            const ls_opt_t *o = &v->options[row[i]];
            hue = TUI_YELLOW | TUI_BRIGHT;
            if (i == 4) {
                const bool fixed = strcmp(used, speech_voice_name(speech_voice_get())) != 0;
                label = fixed ? "ALWAYS CLEAR" : speech_clear_get() ? "CLEAR" : "AS BEFORE";
                if (fixed) hue = TUI_WHITE;
            } else {
                snprintf(text, sizeof(text), "< %s %d%% >", i == 3 ? "TTS" : "VOL", (int)o->num(o));
                label = text;
            }
        } else if (i == (v->list ? 2 : 1)) {
            hue = muted ? TUI_WHITE : TUI_GREEN|TUI_BRIGHT;
            if (muted) label = "MUTED";
        } else if (v->list && i == 5) hue = TUI_RED|TUI_BRIGHT;
        else if (v->list && i == 6 && pages == 1) { label = "1 / 1"; hue = TUI_WHITE; }
        else if (i == (v->list ? 8 : 2) || (v->list && i == 7)) hue = TUI_WHITE;
        else if (!v->list && i == 6) hue = TUI_MAGENTA|TUI_BRIGHT;
        if (!v->list && !speech_available() && (i == 0 || i == 1 || i == 3 || i == 4)) hue = TUI_WHITE;
        const bool pressed = down && tui_rect_contains(r, sx, sy) && tui_rect_contains(r, x, y);
        const bool focus = v->keyboard && i == v->focus;
        ls_key_paint(sf, r, label, NULL, focus ? TUI_YELLOW|TUI_BRIGHT : hue,
                    on || pressed || focus, "tray", ls_key_split(a.w, 3, i%3));
    }
}

bool ls_voice_tray(voice_tray_t *v, tui_surface *sf, tui_rect a, ls_tk_t key, char ch, int x, int y)
{
    if (sf) {
        if (a.h < 13 || a.w < 47) return false;
        if (v->list) ls_picker_keep_open();
        draw(v, sf, a);
        return true;
    }
    if (x >= 0) {
        for (int i = 0; i < 9; ++i) {
            const tui_rect r = v->hit[i];
            if (!tui_rect_contains(r, x, y)) continue;
            v->keyboard = false;
            v->focus = i;
            if (v->list && i == 6) {
                if (r.w%2==0 || x!=r.x+r.w/2)
                    advance(v, x < r.x+r.w/2 ? -1 : 1);
                break;
            }
            press(v, i, x < r.x+r.w/3 ? -1 : x >= r.x+r.w-r.w/3 ? 1 : 0);
            break;
        }
        return true;
    }
    if (key == LS_TK_ESC || key == LS_TK_BACKSPACE) {
        if (v->list) speech_cancel();
        ls_picker_choose(-1);
    }
    else if (key == LS_TK_ENTER) press(v, v->focus, 0);
    else if (key == LS_TK_PGUP || key == LS_TK_PGDN) { if (v->list) advance(v, key==LS_TK_PGUP ? -1 : 1); }
    else if (key == LS_TK_UP || key == LS_TK_DOWN || key == LS_TK_LEFT || key == LS_TK_RIGHT) {
        int dir = key == LS_TK_UP ? -3 : key == LS_TK_DOWN ? 3 : key == LS_TK_LEFT ? -1 : 1;
        v->keyboard = true;
        if ((dir == 1 || dir == -1) && (v->list ? v->focus == 6 : v->focus == 3 || v->focus == 5)) {
            press(v, v->focus, dir);
        } else {
            do v->focus = (v->focus + 9 + dir) % 9;
            while (!v->hit[v->focus].w && v->drawn);
        }
    } else if (key == LS_TK_CHAR && ch) {
        if (v->list && (ch == '<' || ch == '>')) { advance(v, ch == '<' ? -1 : 1); return true; }
        const char *keys = v->list ? "12p34s>xb" : "vpblrcadm";
        const char *p = strchr(keys, ch >= 'A' && ch <= 'Z' ? ch + 32 : ch);
        if (p) press(v, (int)(p-keys), 0);
        else if (ch == 's') speech_cancel();
    }
    return true;
}
