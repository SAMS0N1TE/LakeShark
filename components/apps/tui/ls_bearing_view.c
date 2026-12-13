#include "ls_bearing_view.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ls_map_ink.h"
#include "ls_tui.h"
#include "ls_tui_ui.h"

#define INKC(c) TUI_ATTR((c), TUI_BLACK)
#define RAD 0.0174533f

typedef struct { int cx, cy; float R, k, rot; } geo_t;

static void at(const geo_t *g, float r, float brg, int *x, int *y)
{
    const float t = (brg - g->rot) * RAD;
    *x = g->cx + (int)lrintf(r * sinf(t));
    *y = g->cy - (int)lrintf(r * g->k * cosf(t));
}

static void spoke(const geo_t *g, float r0, float r1, float brg, uint8_t attr, uint8_t prio, int dash)
{
    int x0, y0, x1, y1;
    at(g, r0, brg, &x0, &y0);
    at(g, r1, brg, &x1, &y1);
    ls_ink_line(x0, y0, x1, y1, attr, prio, dash);
}

static void text_at(tui_surface *sf, tui_rect in, const geo_t *g, float r, float brg, const char *s, uint8_t attr)
{
    int x, y;
    at(g, r, brg, &x, &y);
    tui_put_str(sf, in, in.x + x / 2 - (int)strlen(s) / 2, in.y + y / 4, s, attr);
}

/* Cold to hot, by how far a level stands between the weakest and the strongest. */
static uint8_t ramp(float f)
{
    return f < 0.25f ? INKC(TUI_BLUE | TUI_BRIGHT) : f < 0.5f ? INKC(TUI_CYAN | TUI_BRIGHT)
         : f < 0.75f ? INKC(TUI_YELLOW | TUI_BRIGHT) : INKC(TUI_RED | TUI_BRIGHT);
}

static uint8_t conf_ink(int c)
{
    return c >= 70 ? INKC(TUI_RED | TUI_BRIGHT) : c >= 40 ? INKC(TUI_YELLOW | TUI_BRIGHT) : INKC(TUI_WHITE);
}

void ls_brg_draw(tui_surface *sf, tui_rect in, const ls_brg_view_t *v)
{
    if (!sf || !v || in.w < 12 || in.h < 6) return;
    const ls_brg_head_t *h = v->head;
    const bool usable = h && LS_BRG_HEAD_USABLE(h->state) && isfinite(h->deg);
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    geo_t g = { .cx = in.w, .cy = in.h * 2, .k = cw > 0 && ch > 0 ? (cw / 2.0f) / (ch / 4.0f) : 1.18f };
    g.rot = v->heading_up && usable ? h->deg : 0;
    g.R = (float)(in.w - 6);
    if (g.R * g.k > g.cy - 6) g.R = (g.cy - 6) / g.k;
    if (g.R < 6) return;
    const float R = g.R;
    const ls_brg_map_t *m = v->map;
    const ls_brg_fix_t *f = v->fix;
    if (!ls_ink_begin_braille(in)) return;
    ls_ink_set_tint(0);

    /* The rose: rim, two inner rings, a tick every 30 degrees, north red. */
    ls_ink_ellipse(g.cx, g.cy, (int)R, (int)(R * g.k), INKC(TUI_CYAN), 1, 0);
    ls_ink_ellipse(g.cx, g.cy, (int)(R * 2 / 3), (int)(R * g.k * 2 / 3), LS_ATTR_FAINT, 1, -4);
    ls_ink_ellipse(g.cx, g.cy, (int)(R / 3), (int)(R * g.k / 3), LS_ATTR_FAINT, 1, -4);
    for (int d = 0; d < 360; d += 30)
        spoke(&g, R + 1, R + (d % 90 ? 2 : 4), (float)d, d ? (d % 90 ? LS_ATTR_DIM : INKC(TUI_WHITE)) : INKC(TUI_RED | TUI_BRIGHT), 3, 0);

    if (m) {
        /* The directions heard: a tick inside the rim each, bright while fresh. */
        for (int i = 0; i < LS_DF_BINS; i++) {
            if (!m->sw.count[i]) continue;
            const bool fresh = v->frozen || v->now_us - m->sw.seen_us[i] < 5000000;
            spoke(&g, R - 2, R - 1, i * 5.0f, fresh ? INKC(TUI_GREEN | TUI_BRIGHT) : INKC(TUI_GREEN), 2, 0);
        }
        /* The lobe: what each direction typically hears, cold blue to hot red. */
        const float lo = m->sw.floor, span = m->sw.top - m->sw.floor > 6 ? m->sw.top - m->sw.floor : 6;
        int px = 0, py = 0;
        bool prev = false;
        for (int i = 0; i <= LS_DF_BINS; i++) {
            const float lv = ls_df_typical(&m->sw, i % LS_DF_BINS);
            if (!isfinite(lv)) { prev = false; continue; }
            float q = (lv - lo) / span;
            q = q < 0 ? 0 : q > 1 ? 1 : q;
            int x, y;
            at(&g, R * (0.15f + 0.78f * q), (i % LS_DF_BINS) * 5.0f, &x, &y);
            if (prev) ls_ink_line(px, py, x, y, ramp(q), 4, 0);
            else ls_ink_dot(x, y, ramp(q), 4);
            px = x; py = y; prev = true;
        }
    }

    /* Hits where they were heard, nearer the rim the stronger. */
    for (int b = 0; v->blips && b < v->blip_count && b < LS_COMPASS_BLIPS; b++) {
        const ls_compass_blip_t *e = &v->blips[b];
        if (!isfinite(e->bearing)) continue;
        int x, y;
        at(&g, R * (0.15f + 0.8f * fmaxf(0, fminf(1, e->strength))), e->bearing, &x, &y);
        const uint8_t ink = e->age < 0.4f ? INKC(TUI_MAGENTA | TUI_BRIGHT) : INKC(TUI_MAGENTA);
        for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) if (!dx || !dy) ls_ink_dot(x + dx, y + dy, ink, 6);
    }

    /* The answer: its spread on the rim, the line in the colour of its
       confidence, dashed when a second lobe could be it. */
    if (f && f->valid) {
        const uint8_t ink = conf_ink(f->confidence);
        for (float d = -f->spread; d <= f->spread; d += 2) {
            int x, y;
            at(&g, R - 3, f->bearing + d, &x, &y);
            ls_ink_dot(x, y, ink, 5);
        }
        spoke(&g, 2, R + 3, f->bearing, ink, 7, f->ambiguous ? 2 : 0);
        if (f->ambiguous && isfinite(f->alt)) spoke(&g, R * 0.5f, R, f->alt, INKC(TUI_MAGENTA), 6, 2);
    }

    /* Where the board points: only with a heading worth drawing. */
    if (usable) {
        const uint8_t ink = h->state == LS_BRG_HEAD_SIM ? INKC(TUI_MAGENTA | TUI_BRIGHT)
                          : h->state == LS_BRG_HEAD_ROUGH ? INKC(TUI_YELLOW | TUI_BRIGHT) : INKC(TUI_WHITE | TUI_BRIGHT);
        spoke(&g, 3, R * 0.92f, h->deg, ink, 8, h->state == LS_BRG_HEAD_ROUGH ? 3 : 0);
    }

    /* The bubble: a ring in the middle and the bubble off centre by the tilt,
       a full ring radius at 30 degrees. */
    if (v->bubble) {
        const float r0 = fmaxf(3.0f, R * 0.16f);
        const float tx = fmaxf(-1, fminf(1, v->roll / 30.0f)), ty = fmaxf(-1, fminf(1, v->pitch / 30.0f));
        const float tilt = sqrtf(v->roll * v->roll + v->pitch * v->pitch);
        const uint8_t ink = tilt < 5 ? INKC(TUI_GREEN | TUI_BRIGHT) : tilt < 15 ? INKC(TUI_YELLOW | TUI_BRIGHT) : INKC(TUI_RED | TUI_BRIGHT);
        ls_ink_ellipse(g.cx, g.cy, (int)r0, (int)(r0 * g.k), LS_ATTR_DIM, 2, -2);
        const int bx = g.cx - (int)lrintf(tx * r0), by = g.cy - (int)lrintf(ty * r0 * g.k);
        ls_ink_ellipse(bx, by, 1, 1, ink, 9, 0);
        ls_ink_dot(bx, by, ink, 9);
    }
    ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));

    /* Letters on the rim, the answer's number, and why there is no needle. */
    static const char *const CARD[4] = { "N", "E", "S", "W" };
    for (int c = 0; c < 4; c++)
        text_at(sf, in, &g, R + 5, c * 90.0f, CARD[c], c ? INKC(TUI_WHITE) : INKC(TUI_RED | TUI_BRIGHT));
    if (!v->bubble) text_at(sf, in, &g, 0, 0, "+", INKC(TUI_WHITE | TUI_BRIGHT));
    if (f && f->valid) {
        char t[8];
        snprintf(t, sizeof(t), "%03.0f", fmodf(f->bearing + 360.0f, 360.0f));
        const float side = fmodf(f->bearing - g.rot + 720.0f, 360.0f);
        text_at(sf, in, &g, R * 0.62f, f->bearing + (side > 90 && side < 270 ? -16 : 16), t,
                TUI_ATTR(TUI_BLACK, (f->confidence >= 70 ? TUI_RED : f->confidence >= 40 ? TUI_YELLOW : TUI_WHITE) | TUI_BRIGHT));
    }
    if (!usable && h) {
        char t[32];
        snprintf(t, sizeof(t), " %s: NO ARROW ", h->why);
        tui_put_str(sf, in, in.x + (in.w - (int)strlen(t)) / 2, in.y + in.h - 1, t,
                    TUI_ATTR(TUI_BLACK, (h->state == LS_BRG_HEAD_BENT ? TUI_RED : TUI_YELLOW) | TUI_BRIGHT));
    }
    tui_put_str(sf, in, in.x, in.y, v->heading_up && usable ? "TOP UP" : "N UP", LS_ATTR_DIM);
    if (v->frozen) tui_put_str(sf, in, in.x + in.w - 6, in.y, " HELD ", TUI_ATTR(TUI_BLACK, TUI_MAGENTA | TUI_BRIGHT));
}

int ls_brg_readout(tui_surface *sf, tui_rect clip, int x, int y, int w,
                   const ls_brg_fix_t *f, const ls_brg_live_t *l, const char *unit)
{
    if (!sf || !f || !l || w < 16) return 0;
    char t[80];
    /* 1: the answer, or what it still needs */
    if (f->valid) {
        snprintf(t, sizeof(t), "BRG %03.0f %-3s  conf %d%%%s", fmodf(f->bearing + 360.0f, 360.0f),
                 ls_brg_point(f->bearing), f->confidence, f->ambiguous ? "  2 LOBES" : "");
        tui_put_str(sf, clip, x, y, t, conf_ink(f->confidence));
    } else {
        snprintf(t, sizeof(t), f->samples ? "TURN SLOWLY: %d of 360 heard" : "TURN SLOWLY ONCE ROUND", f->coverage);
        tui_put_str(sf, clip, x, y, t, LS_ATTR_DIM);
    }
    /* 2: hotter or colder, on a bar from cold to hot */
    const char *word = f->trend > 0 ? "HOTTER" : f->trend < 0 ? "COLDER" : "SAME  ";
    const uint8_t wink = f->trend > 0 ? INKC(TUI_RED | TUI_BRIGHT) : f->trend < 0 ? INKC(TUI_CYAN | TUI_BRIGHT) : INKC(TUI_WHITE);
    if (isfinite(f->level)) snprintf(t, sizeof(t), "%s %4.0f %s", word, f->level, unit ? unit : "dB");
    else snprintf(t, sizeof(t), "%s  ----", word);
    tui_put_str(sf, clip, x, y + 1, t, wink);
    const int bx = x + (int)strlen(t) + 1, bw = w - (bx - x) - 1;
    if (bw >= 9) {
        const int mid = bx + bw / 2;
        tui_put_char(sf, clip, bx, y + 1, '[', LS_ATTR_FAINT);
        tui_put_char(sf, clip, bx + bw - 1, y + 1, ']', LS_ATTR_FAINT);
        for (int c = bx + 1; c < bx + bw - 1; c++) tui_put_char(sf, clip, c, y + 1, c == mid ? '|' : '.', LS_ATTR_FAINT);
        /* hotter to the right, colder to the left: a full half is 10 dB */
        const float q = fmaxf(-1.0f, fminf(1.0f, f->heat / 10.0f));
        const int steps = (int)lrintf(q * (float)(bw / 2 - 1));
        for (int k = 1; k <= (steps < 0 ? -steps : steps); k++)
            tui_put_char(sf, clip, mid + (steps < 0 ? -k : k), y + 1, steps < 0 ? '-' : '=', wink);
    }
    /* 3: the heading and how the board moves */
    const ls_brg_head_t *h = &l->head;
    const bool ok = LS_BRG_HEAD_USABLE(h->state);
    if (isfinite(h->deg)) snprintf(t, sizeof(t), "HDG %03.0f %-3s %s%s  %s", h->deg, ls_brg_point(h->deg), ok && !h->why[0] ? "" : "| ",
                                   h->why, ls_brg_motion_name(l->motion));
    else snprintf(t, sizeof(t), "HDG ---  %s  %s", h->why, ls_brg_motion_name(l->motion));
    tui_put_str(sf, clip, x, y + 2, t, h->state == LS_BRG_HEAD_OK ? INKC(TUI_GREEN | TUI_BRIGHT) : h->state == LS_BRG_HEAD_SIM ? INKC(TUI_MAGENTA | TUI_BRIGHT)
                : ok ? INKC(TUI_YELLOW | TUI_BRIGHT) : INKC(TUI_RED | TUI_BRIGHT));
    return 3;
}
