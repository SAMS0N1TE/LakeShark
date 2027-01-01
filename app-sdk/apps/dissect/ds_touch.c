/* DISSECT lists under a finger, page keys, the actions tray. See ds_touch.h. */
#include "ds_touch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool picking, scrolling;
static uint32_t picked_ms;

bool ui_picking(void) { return picking || (picked_ms && lap_millis() - picked_ms < 150u); }
bool ui_list_moving(void) { return ui_picking() || scrolling; }

void ui_list_stop(ds_drag_t *d)
{
    lap_scroll_stop(&d->scroll);
    d->seen = 0;
    d->slide.mode = d->slide.was ? DS_SLIDE_LET : DS_SLIDE_NONE;    /* this touch is over for it */
}

bool ui_list_follow(ds_drag_t *d, int32_t pick, bool moving)
{
    if (moving || d->seen == pick + 1) return false;
    d->seen = pick + 1;
    return true;
}

int ui_list_finger(ds_drag_t *d, const ds_box_t *rows, int total, int *top, bool across, bool *moving)
{
    lap_touch_t t;
    int cw = 1, ch = 1;
    lap_cell_px(&cw, &ch);
    if (cw <= 0) cw = 1;
    if (ch <= 0) ch = 1;
    memset(&t, 0, sizeof(t));
    const bool down = lap_touch(&t) && t.down;
    const bool was = d->slide.mode == DS_SLIDE_PICK;
    const ds_finger_t f = { down, t.x0, t.y0, t.x, t.y };
    const ds_rows_t r = { rows->x * cw, rows->y * ch, rows->w * cw, ch, rows->h, total, across };
    const int row = ds_slide(&d->slide, &f, &r, top, lap_millis());
    const bool now = d->slide.mode == DS_SLIDE_PICK;
    if (now || was) {
        if (now && !was) lap_scroll_stop(&d->scroll);
        picking = now;
        picked_ms = lap_millis();
        scrolling = false;
        *moving = false;
        return row;
    }
    /* beside these rows, or where a drag marks: no scrolling either */
    if (across || (down && (t.x0 / cw < rows->x || t.x0 / cw >= rows->x + rows->w))) { *moving = false; return -1; }
    const int smax = total > rows->h ? total - rows->h : 0;
    *moving = lap_scroll_follow(&d->scroll, top, smax, rows->y, rows->y + rows->h);
    if (*moving || !down) scrolling = *moving && down;
    return -1;
}

bool ui_finger_over(ds_drag_t *d, const ds_box_t *b, int *col, int *row)
{
    lap_touch_t t;
    int cw = 1, ch = 1;
    lap_cell_px(&cw, &ch);
    if (cw <= 0) cw = 1;
    if (ch <= 0) ch = 1;
    memset(&t, 0, sizeof(t));
    const bool down = lap_touch(&t) && t.down;
    if (!down) { if (d->slide.mode == DS_SLIDE_PICK) { picking = false; picked_ms = lap_millis(); } d->slide.mode = DS_SLIDE_NONE; d->slide.was = false; return false; }
    if (!d->slide.was) {
        d->slide.was = true;
        d->slide.down_ms = lap_millis();
        d->slide.mode = ds_in(b, t.x0 / cw, t.y0 / ch) ? DS_SLIDE_WAIT : DS_SLIDE_LET;
    }
    if (d->slide.mode == DS_SLIDE_WAIT && (abs(t.x - t.x0) >= ch * 2 / 3 || abs(t.y - t.y0) >= ch * 2 / 3 || lap_millis() - d->slide.down_ms >= 250u))
        d->slide.mode = DS_SLIDE_PICK;
    if (d->slide.mode != DS_SLIDE_PICK) return false;
    picking = true;
    picked_ms = lap_millis();
    *col = t.x / cw;
    *row = t.y / ch;
    return true;
}

/* ---- page keys ------------------------------------------------------------- */

int ui_strip(ui_strip_t *S, int x, int y, int w, int h, int cols, uint8_t hue, const ui_face_t *f, int n)
{
    if (n > UI_STRIP_MAX) n = UI_STRIP_MAX;
    const int rows = (n + cols - 1) / cols;
    S->box = (ds_box_t){ x, y, w, rows * h };
    S->cols = cols;
    S->n = n;
    for (int i = 0; i < n; i++) {
        S->key[i] = f[i].off ? ' ' : f[i].key;
        lap_ui_face(x, y + i / cols * h, w, h, cols, i % cols, f[i].name, h >= 4 ? f[i].value : NULL,
                    f[i].off ? LAP_BLACK | LAP_BRIGHT : hue, f[i].on && !f[i].off);
    }
    return rows * h;
}

char ui_strip_hit(const ui_strip_t *S, int col, int row)
{
    if (S->n <= 0 || !ds_in(&S->box, col, row)) return 0;
    const int rows = (S->n + S->cols - 1) / S->cols, h = S->box.h / rows;
    const int i = (row - S->box.y) / h * S->cols + (col - S->box.x) * S->cols / S->box.w;
    return i < S->n ? S->key[i] : ' ';
}

/* ---- the tray --------------------------------------------------------------- */

static struct {
    bool up;
    char title[40];
    int (*faces)(ui_face_t *f);
    void (*act)(char key);
    ds_box_t box;
    ui_strip_t keys;
} tray;

void ui_tray_open(const char *title, int (*faces)(ui_face_t *f), void (*act)(char key))
{
    snprintf(tray.title, sizeof(tray.title), "%s", title);
    tray.faces = faces;
    tray.act = act;
    tray.keys.n = 0;
    tray.up = true;
}

bool ui_tray_up(void) { return tray.up; }
void ui_tray_close(void) { tray.up = false; }

void ui_tray_draw(int x, int w, int bottom, uint8_t hue)
{
    if (!tray.up) return;
    static ui_face_t f[UI_STRIP_MAX];
    int n = tray.faces(f);
    if (n > UI_STRIP_MAX - 1) n = UI_STRIP_MAX - 1;
    f[n++] = (ui_face_t){ "BACK", NULL, 'b', false, false };
    const int rows = (n + 3) / 4, h = rows * 4 + 2;
    tray.box = (ds_box_t){ x, bottom - h, w, h };
    lap_fill(x, bottom - h, w, h, ' ', DS_TEXT);
    lap_box(x, bottom - h, w, h, tray.title, DS_A(hue | LAP_BRIGHT));
    ui_strip(&tray.keys, x + 2, bottom - h + 1, w - 4, 4, 4, hue, f, n);
}

static bool tray_do(char k)
{
    if (k == ' ' || !k) return true;
    tray.up = false;
    if (k != 'b') tray.act(k);
    return true;
}

bool ui_tray_key(lap_key_t key, char ch)
{
    if (!tray.up) return false;
    if (key == LAP_KEY_BACK || key == LAP_KEY_ENTER) { tray.up = false; return true; }
    if (key != LAP_KEY_CHAR) return true;
    for (int i = 0; i < tray.keys.n; i++) if (tray.keys.key[i] == ch && ch != ' ') return tray_do(ch);
    return true;
}

bool ui_tray_touch(int col, int row)
{
    if (!tray.up) return false;
    const char k = ui_strip_hit(&tray.keys, col, row);
    if (k) return tray_do(k);
    if (!ds_in(&tray.box, col, row)) tray.up = false;      /* beside it: put away */
    return true;
}
