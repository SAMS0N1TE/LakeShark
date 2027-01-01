#include "ls_talk_view.h"
#include "ls_drag_scroll.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "call_archive.h"
#include "dmr_app.h"
#include "dmr_listen.h"
#include "dmr_voice.h"
#include "dmr_watch.h"
#include "esp_attr.h"
#include "ls_braille.h"
#include "ls_calls.h"
#include "ls_motion.h"
#include "ls_radio_panel.h"
#include "p25_health.h"
#include "p25_state.h"

enum { BY_TG, BY_RADIO, BY_PLACE, N_BY };
static const uint32_t SPAN_MIN[] = {5, 15, 60};
static uint8_t s_by, s_span = 1;
static uint32_t s_pick;          /* the lane picked, 0 none            */
static uint8_t s_pick_by;
static int s_top, s_log_top;
static unsigned s_sys;

#define HUE(c) ls_ink_hue(TUI_ATTR((c), TUI_BLACK))
#define INK(c) HUE((c) | TUI_BRIGHT)

typedef struct {
    uint32_t id, ms, last, hz;
    uint16_t n;
    uint8_t slot;
    bool live, enc;
    char name[14];
} lane_t;
#define LANES 24
EXT_RAM_BSS_ATTR static lane_t s_lane[LANES];
static int s_lanes;
typedef struct { tui_rect r; uint32_t id; } hit_t;
EXT_RAM_BSS_ATTR static hit_t s_hit[LANES + 24];
static int s_hits;
static ls_slide_pick_t s_slide;
static tui_rect s_lanes_at, s_log_at, s_keys_at;

static uint32_t id_of(const ls_talk_t *t, int by)
{
    return by == BY_RADIO ? t->unit : by == BY_TG ? t->tg : t->slot ? t->slot : t->hz;
}
/* A colour is a talkgroup, in the lanes, the list and the boxes; radios are white. */
static bool picked(const ls_talk_t *t) { return !s_pick || id_of(t, s_pick_by) == s_pick; }
uint32_t ls_talk_picked(void) { return s_pick && s_pick_by == BY_TG ? s_pick : 0; }

static void span_text(char *out, size_t n, uint32_t ms)
{
    if (ms < 60000u) snprintf(out, n, "%u.%us", (unsigned)(ms / 1000u), (unsigned)(ms % 1000u / 100u));
    else if (ms < 3600000u) snprintf(out, n, "%um%02u", (unsigned)(ms / 60000u), (unsigned)(ms / 1000u % 60u));
    else snprintf(out, n, "%uh%02u", (unsigned)(ms / 3600000u), (unsigned)(ms / 60000u % 60u));
}
static void ago_text(char *out, size_t n, uint32_t ms)
{
    if (ms < 100000u) snprintf(out, n, "%us", (unsigned)(ms / 1000u));
    else if (ms < 6000000u) snprintf(out, n, "%um", (unsigned)(ms / 60000u));
    else snprintf(out, n, "%uh", (unsigned)(ms / 3600000u));
}
static int right(tui_surface *sf, tui_rect r, int y, const char *s, uint8_t at)
{
    const int x = r.x + r.w - (int)strlen(s);
    tui_put_str(sf, r, x, y, s, at);
    return x;
}

/* ---------------------------------------------------------------- lanes -- */

static void gather(unsigned sys, uint32_t now, uint32_t span)
{
    s_lanes = 0;
    for (int i = 0; i < ls_talk_count(); i++) {
        const ls_talk_t *t = ls_talk_at(i);
        if (t->sys != sys || now - t->last_ms > span) continue;
        const uint32_t id = id_of(t, s_by);
        if (!id) continue;
        int k = 0;
        while (k < s_lanes && s_lane[k].id != id) k++;
        if (k == LANES) continue;
        lane_t *l = &s_lane[k];
        if (k == s_lanes) {
            memset(l, 0, sizeof(*l));
            l->id = id; l->last = t->last_ms; l->hz = t->hz; l->slot = t->slot;
            s_lanes++;
        }
        l->n++;
        l->ms += t->last_ms - t->start_ms;
        l->live |= ls_talk_live(t, now);
        l->enc |= (t->flags & LS_TALK_ENC) != 0;
        if (s_by == BY_RADIO && t->name[0] && !l->name[0]) memcpy(l->name, t->name, sizeof(l->name));
    }
    /* Channels in their order on the band, the rest with most air time first. */
    for (int i = 1; i < s_lanes; i++) {
        const lane_t l = s_lane[i];
        int k = i;
        for (; k > 0; k--) {
            const lane_t *p = &s_lane[k - 1];
            if (s_by == BY_PLACE ? p->id <= l.id : p->ms > l.ms || (p->ms == l.ms && p->n >= l.n)) break;
            s_lane[k] = *p;
        }
        s_lane[k] = l;
    }
}

/* The share of a DMR slot's speech read in the second round `back` ms ago: a
   burst every 60 ms is all of it. Only quarters that lie wholly in the call
   count, and not the newest one, whose bursts are not all published yet; -1
   when there is none. */
static int slot_share(unsigned slot, uint32_t back, uint32_t from, uint32_t to)
{
    unsigned got = 0, n = 0;
    const uint32_t mid = back / 250u;
    for (uint32_t b = mid < 3 ? 1 : mid - 2; b <= mid + 2; b++) {
        if (b * 250u < to || (b + 1) * 250u > from) continue;
        const ls_talk_air_t *q = ls_talk_air_at(LS_TALK_DMR, (int)b, NULL);
        if (!q) break;
        got += q->voice[slot - 1];
        n++;
    }
    if (!n) return -1;
    const unsigned pc = got * 24u / n;
    return pc > 100u ? 100 : (int)pc;
}

/* One lane: dots full for speech in the clear, half of them for encrypted. DMR
   stands as high as the share of it that was read, from second to second in a
   slot's own lane and by the call elsewhere. */
static void lane_row(tui_surface *sf, tui_rect r, unsigned sys, int by, uint32_t id, uint32_t now, uint32_t span)
{
    if (r.w < 4 || r.w > 160) return;
    uint8_t dots[320], hue[160];        /* the share read, 0x80 encrypted */
    memset(dots, 0, (size_t)r.w * 2);
    memset(hue, 0, (size_t)r.w);
    const int W = r.w * 2;
    for (int i = ls_talk_count() - 1; i >= 0; i--) {
        const ls_talk_t *t = ls_talk_at(i);
        if (t->sys != sys || now - t->last_ms > span || id_of(t, by) != id) continue;
        const uint32_t back = now - t->start_ms > span ? span : now - t->start_ms;
        int a = W - 1 - (int)((uint64_t)back * (W - 1) / span), b = W - 1 - (int)((uint64_t)(now - t->last_ms) * (W - 1) / span);
        if (ls_talk_live(t, now)) b = W - 1;
        const bool dmr = sys == LS_TALK_DMR && (r.h > 1 || (by == BY_PLACE && span <= 60000u));
        const int whole = dmr && t->quality <= 100 ? t->quality : 100;
        for (int x = a; x <= b; x++) {
            int pc = -1;
            if (dmr && by == BY_PLACE && span <= 60000u)
                pc = slot_share(t->slot, (uint32_t)(W - 1 - x) * span / (uint32_t)W, now - t->start_ms, ls_talk_live(t, now) ? 0 : now - t->last_ms);
            if (pc < 0) pc = whole;
            dots[x] = (uint8_t)((pc ? pc : 1) | (t->flags & LS_TALK_ENC ? 0x80 : 0));
            hue[x / 2] = t->flags & LS_TALK_EMERGENCY ? TUI_RED : ls_calls_tg_hue(t->tg);
        }
    }
    ls_ink_keep(r);
    for (int x = 0; x < r.w; x++)
        for (int y = 0; y < r.h; y++) {
            uint8_t bits = 0;
            for (int k = 0; k < 2; k++) {
                const uint8_t d = dots[x * 2 + k];
                if (!d) continue;
                const int all = ((d & 0x7f) * r.h * 4 + 50) / 100, up = (all ? all : 1) - (r.h - 1 - y) * 4;
                const uint8_t col = ls_braille_column(up > 4 ? 4 : up < 0 ? 0 : up, k);
                bits |= d & 0x80 ? (uint8_t)(col & (ls_braille_dot((unsigned)k, k) | ls_braille_dot((unsigned)k + 2u, k))) : col;
            }
            const bool floor = !bits && y == r.h - 1;
            if (floor) bits = (uint8_t)(ls_braille_dot(0, 0));
            if (bits) ls_braille_put(sf, r, r.x + x, r.y + y, (int16_t)(0x2800 | bits), floor ? LS_ATTR_FAINT : INK(hue[x]));
        }
}
void ls_talk_lane(tui_surface *sf, tui_rect r, unsigned sys, int slot, uint32_t span_ms)
{
    const uint32_t now = ls_talk_now();
    if (slot) { lane_row(sf, r, sys, BY_PLACE, (uint32_t)slot, now, span_ms); return; }
    if (ls_talk_count()) lane_row(sf, r, sys, BY_PLACE, ls_talk_at(0)->hz, now, span_ms);
}

/* The clock over the lanes: how long ago, at quarters. */
static void axis(tui_surface *sf, tui_rect r, uint32_t span)
{
    ls_ink_keep(r);
    for (int x = 0; x < r.w; x++) tui_put_char(sf, r, r.x + x, r.y, '-', LS_ATTR_FAINT);
    const unsigned min = (unsigned)(span / 60000u);
    if (min < 2u) {         /* a minute or less: seconds */
        for (int q = 0; q < 4; q++) {
            char t[8];
            snprintf(t, sizeof(t), "|%us", (unsigned)(span / 1000u * (4u - (unsigned)q) / 4u));
            tui_put_str(sf, r, r.x + r.w * q / 4, r.y, t, HUE(TUI_CYAN));
        }
        right(sf, r, r.y, "now", INK(TUI_CYAN));
        return;
    }
    for (int q = 0; q < 4; q++) {
        if (q && r.w < 40 && q != 2) continue;
        char t[16];
        const unsigned s = (4u - (unsigned)q) * min * 15u;
        if (s % 60u) snprintf(t, sizeof(t), "|%um%02u", s / 60u, s % 60u);
        else snprintf(t, sizeof(t), "|%um", s / 60u);
        tui_put_str(sf, r, r.x + r.w * q / 4, r.y, t, HUE(TUI_CYAN));
    }
    right(sf, r, r.y, "now", INK(TUI_CYAN));
}

static void lane_label(const lane_t *l, const ls_talk_ask_t *ask, int by, char *id, size_t n, const char **name)
{
    *name = NULL;
    if (by == BY_PLACE && l->slot) snprintf(id, n, "SLOT %u", l->slot);
    else if (by == BY_PLACE) snprintf(id, n, "%u.%04u", (unsigned)(l->hz / 1000000u), (unsigned)(l->hz % 1000000u / 100u));
    else snprintf(id, n, "%u", (unsigned)l->id);
    if (by == BY_TG && ask->name) *name = ask->name(l->id);
    else if (by == BY_RADIO && l->name[0]) *name = l->name;
    else if (by == BY_PLACE && ask->control_hz && l->hz == ask->control_hz) *name = "CONTROL";
}

static void hit(tui_rect r, uint32_t id)
{
    if (s_hits < (int)(sizeof(s_hit) / sizeof(s_hit[0]))) s_hit[s_hits++] = (hit_t){r, id};
}

/* No calls yet: the channel as the receiver has it, a minute of its level with
   a mark under every moment a frame start was found in it. */
static void draw_air(tui_surface *sf, tui_rect r, unsigned sys)
{
    uint32_t hz = 0;
    const ls_talk_air_t *a = ls_talk_air_at(sys, 0, &hz);
    if (!a || r.h < 2 || r.w > 160) return;
    unsigned syncs = 0;
    int n = 0;
    for (const ls_talk_air_t *q; (q = ls_talk_air_at(sys, n, NULL)); n++) syncs += q->syncs;
    char t[64];
    snprintf(t, sizeof(t), "%u.%04u MHz", (unsigned)(hz / 1000000u), (unsigned)(hz % 1000000u / 100u));
    tui_put_str(sf, r, r.x, r.y, t, INK(TUI_YELLOW));
    snprintf(t, sizeof(t), "LEVEL %u%%", a->level);
    tui_put_str(sf, r, r.x + 15, r.y, t, INK(TUI_CYAN));
    snprintf(t, sizeof(t), "%u FRAMES / %us", syncs, (unsigned)(n + 3) / 4u);
    right(sf, r, r.y, t, syncs ? INK(TUI_GREEN) : LS_ATTR_DIM);
    int h = r.h - 2;
    if (h > 8) h = 8;
    ls_ink_keep(tui_rect_make(r.x, r.y + 1, r.w, h + 1));
    for (int x = 0; x < r.w; x++) {
        int lv[2] = {-1, -1};
        bool hit = false;
        for (int k = 0; k < 2; k++) {
            const int from = (r.w * 2 - 1 - (x * 2 + k)) * LS_TALK_AIR / (r.w * 2), to = (r.w * 2 - (x * 2 + k)) * LS_TALK_AIR / (r.w * 2);
            for (int b = from; b <= from || b < to; b++) {
                const ls_talk_air_t *q = ls_talk_air_at(sys, b, NULL);
                if (!q) continue;
                if (q->level > lv[k]) lv[k] = q->level;
                hit |= q->syncs != 0;
            }
        }
        for (int y = 0; y < h; y++) {
            const int base = (h - 1 - y) * 4;
            uint8_t bits = 0;
            for (int k = 0; k < 2; k++) {
                const int up = lv[k] < 0 ? 0 : 1 + lv[k] * (h * 4 - 1) / 100;
                if (up > base) bits |= ls_braille_column(up - base > 4 ? 4 : up - base, k);
            }
            const int pct = (base + 2) * 100 / (h * 4);
            if (bits) ls_braille_put(sf, r, r.x + x, r.y + 1 + y, (int16_t)(0x2800 | bits), INK(pct > 75 ? TUI_YELLOW : pct > 40 ? TUI_GREEN : TUI_CYAN));
        }
        tui_put_char(sf, r, r.x + x, r.y + 1 + h, hit ? '|' : '.', hit ? INK(TUI_GREEN) : LS_ATTR_FAINT);
    }
}

static void draw_lanes(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask, uint32_t now, uint32_t span)
{
    s_lanes_at = r;
    const int lw = r.w >= 70 ? 22 : r.w >= 48 ? 16 : 13, rw = r.w >= 48 ? 11 : 6;
    const tui_rect lane = tui_rect_make(r.x + lw, r.y, r.w - lw - rw, 1);
    axis(sf, lane, span);
    static const char *const HEAD[N_BY] = {"TALKGROUP", "RADIO", "CHANNEL"};
    tui_put_str(sf, r, r.x, r.y, s_by == BY_PLACE && ask->sys == LS_TALK_DMR ? "SLOT" : HEAD[s_by], INK(TUI_CYAN));
    right(sf, r, r.y, rw > 6 ? "TIME   N" : "TIME", INK(TUI_CYAN));
    /* Two rows a lane while they fit: a thumb needs them, and the name gets its own. */
    const int room = r.h - 1, each = s_lanes * 2 <= room ? room / (s_lanes ? s_lanes : 1) < 5 ? room / (s_lanes ? s_lanes : 1) : 5 : room >= 8 && s_lanes > room ? 2 : s_lanes <= room ? 1 : 1;
    const int fit = room / each;
    int at = -1;
    if (each < 3) {
        for (int i = 0; i < s_lanes; i++) if (s_pick && s_pick_by == s_by && s_lane[i].id == s_pick) at = i;
        if (fit > 0 && ls_slide_list(&s_slide, tui_rect_make(r.x, r.y + 1, r.w, fit * each), each, &s_top, s_lanes, fit, &at) && at >= 0 && s_lane[at].id != s_pick) {
            s_pick = s_lane[at].id;
            s_pick_by = s_by;
            s_log_top = 0;
        }
    }
    if (s_top > s_lanes - fit) s_top = s_lanes - fit;
    if (s_top < 0) s_top = 0;
    for (int i = 0; i < fit && s_top + i < s_lanes; i++) {
        const lane_t *l = &s_lane[s_top + i];
        const int y = r.y + 1 + i * each;
        const tui_rect row = tui_rect_make(r.x, y, r.w, each);
        const bool on = s_pick == l->id && s_pick_by == s_by;
        char id[16], t[16], line[24];
        const char *name;
        lane_label(l, ask, s_by, id, sizeof(id), &name);
        const uint8_t hue = s_by == BY_TG ? ls_calls_tg_hue(l->id) : TUI_WHITE;
        const tui_rect lab = tui_rect_make(r.x, y, lw - 1, each);
        if (on) {
            for (int k = 0; k < each; k++) tui_hline(sf, row, r.x, y + k, lw - 1, ' ', TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLUE));
        }
        const uint8_t bg = on ? TUI_BLUE : TUI_BLACK;
        tui_put_char(sf, lab, r.x, y, l->live ? '>' : ' ', TUI_ATTR(TUI_GREEN | TUI_BRIGHT, bg));
        tui_put_str(sf, lab, r.x + 1, y, id, on ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg) : INK(hue));
        if (name) tui_put_str(sf, lab, each > 1 ? r.x + 1 : r.x + 2 + (int)strlen(id), each > 1 ? y + 1 : y, name,
                              on ? TUI_ATTR(TUI_WHITE, bg) : LS_ATTR_DIM);
        lane_row(sf, tui_rect_make(lane.x, y, lane.w, each > 2 ? each - 1 : each), ask->sys, s_by, l->id, now, span);
        if (each >= 4) {
            /* The one who spoke last on it, or what a radio was on. */
            for (int k = 0; k < ls_talk_count(); k++) {
                const ls_talk_t *q = ls_talk_at(k);
                if (q->sys != ask->sys || id_of(q, s_by) != l->id) continue;
                const char *nm = s_by == BY_TG ? q->name : ask->name ? ask->name(q->tg) : NULL;
                if (nm && nm[0]) snprintf(line, sizeof(line), "%.20s", nm);
                else snprintf(line, sizeof(line), "%s%u", s_by == BY_TG ? "FROM " : "TG ", (unsigned)(s_by == BY_TG ? q->unit : q->tg));
                tui_put_str(sf, lab, r.x + 1, y + (name ? 2 : 1), line, on ? TUI_ATTR(TUI_WHITE, bg) : LS_ATTR_DIM);
                break;
            }
        }
        span_text(t, sizeof(t), l->ms);
        if (rw > 6) snprintf(line, sizeof(line), "%6s%4u", t, l->n);
        else snprintf(line, sizeof(line), "%5s", t);
        right(sf, r, y, line, l->live ? INK(TUI_GREEN) : LS_ATTR_DIM);
        if (each > 1) {
            char a[8];
            if (l->live) snprintf(a, sizeof(a), "ON AIR");
            else ago_text(a, sizeof(a), now - l->last);
            right(sf, r, y + 1, a, l->live ? INK(TUI_GREEN) : LS_ATTR_FAINT);
        }
        if (ask->held && s_by == BY_TG && ask->held == l->id && each > 1)
            tui_put_str(sf, lab, r.x + lw - 6, y, "HELD", INK(TUI_YELLOW));
        hit(row, l->id);
    }
    if (!s_lanes) draw_air(sf, tui_rect_make(r.x, r.y + 1, r.w, r.h - 1), ask->sys);
}

/* ------------------------------------------------- the transmissions -- */

/* Nobody has talked since the board started: the calls the card kept, as the
   archive has them. A recording knows its channel, not which receiver made it,
   so the channel stands with it. */
typedef struct { int64_t time; uint32_t ms, hz, tg, unit; } saved_t;
#define SAVED 32
EXT_RAM_BSS_ATTR static saved_t s_saved[SAVED];
static int s_saved_n;
static void read_saved(uint32_t now)
{
    static uint32_t due;
    static bool asked;
    EXT_RAM_BSS_ATTR static call_entry_t e;
    if (asked && (int32_t)(now - due) < 0) return;
    if (!asked) { asked = true; ls_calls_look(); }
    due = now + 2000u;
    s_saved_n = 0;
    for (int i = 0; s_saved_n < SAVED && i < call_archive_count() && call_archive_entry(i, &e); i++)
        if (e.meta.talkgroup)
            s_saved[s_saved_n++] = (saved_t){e.meta.time, e.duration_ms, e.meta.hz, e.meta.talkgroup, e.meta.source};
}
static void draw_saved(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask)
{
    char line[48], t[16];
    snprintf(line, sizeof(line), " ON THE CARD ");
    tui_put_str(sf, r, r.x + 1, r.y, line, INK(TUI_CYAN));
    uint32_t longest = 4000u, total = 0;
    for (int i = 0; i < s_saved_n; i++) { total += s_saved[i].ms; if (s_saved[i].ms > longest) longest = s_saved[i].ms; }
    span_text(t, sizeof(t), total);
    snprintf(line, sizeof(line), " %d calls  %s ", s_saved_n, t);
    right(sf, r, r.y, line, LS_ATTR_DIM);
    const time_t wall = time(NULL);
    const bool wide = r.w >= 48;
    const int tgw = wide ? 15 : 9, uw = wide ? 10 : 0, bx = r.x + 5 + tgw + uw + 10, bw = r.x + r.w - bx - 7;
    for (int i = 0, y = r.y + 1; i < s_saved_n && y < r.y + r.h; i++, y++) {
        const saved_t *s = &s_saved[i];
        const int64_t m = wall > 1600000000 && s->time > 1600000000 && wall >= s->time ? (wall - s->time) / 60 : -1;
        if (m < 0) line[0] = 0;
        else if (m < 100) snprintf(line, sizeof(line), "%um", (unsigned)m);
        else if (m < 6000) snprintf(line, sizeof(line), "%uh", (unsigned)(m / 60));
        else snprintf(line, sizeof(line), "%ud", (unsigned)(m / 1440 > 999 ? 999 : m / 1440));
        tui_put_str(sf, r, r.x + 4 - (int)strlen(line), y, line, LS_ATTR_DIM);
        const char *name = ask->name ? ask->name(s->tg) : NULL;
        const uint8_t hue = ls_calls_tg_hue(s->tg);
        if (name && wide) snprintf(line, sizeof(line), "%.13s", name);
        else snprintf(line, sizeof(line), "%u", (unsigned)s->tg);
        tui_put_str(sf, tui_rect_make(r.x + 5, y, tgw - 1, 1), r.x + 5, y, line, INK(hue));
        if (uw && s->unit) {
            snprintf(line, sizeof(line), "%u", (unsigned)s->unit);
            tui_put_str(sf, tui_rect_make(r.x + 5 + tgw, y, uw - 1, 1), r.x + 5 + tgw, y, line, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
        snprintf(line, sizeof(line), "%u.%04u", (unsigned)(s->hz / 1000000u), (unsigned)(s->hz % 1000000u / 100u));
        tui_put_str(sf, r, bx - 10, y, line, HUE(TUI_YELLOW));
        const int len = bw > 0 ? (int)((uint64_t)s->ms * (unsigned)bw / longest) : 0;
        for (int x = 0; x < bw && x <= len; x++)
            ls_braille_glyph_put(sf, r, bx + x, y, (int16_t)(0x2800 | ls_braille_dot(1, 0) | ls_braille_dot(2, 0) | ls_braille_dot(1, 1) | ls_braille_dot(2, 1)), HUE(hue));
        span_text(t, sizeof(t), s->ms);
        right(sf, r, y, t, LS_ATTR_DIM);
    }
}

static void draw_log(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask, uint32_t now)
{
    s_log_at = r;
    if (r.h < 2) return;
    char line[64];
    /* Who is in it. */
    int y = r.y, n = 0;
    uint32_t longest = 4000u, total = 0;
    uint32_t who[8];
    uint16_t times[8];
    int nw = 0;
    for (int i = 0; i < ls_talk_count(); i++) {
        const ls_talk_t *t = ls_talk_at(i);
        if (t->sys != ask->sys || !picked(t)) continue;
        n++;
        total += t->last_ms - t->start_ms;
        if (t->last_ms - t->start_ms > longest) longest = t->last_ms - t->start_ms;
        const uint32_t w = s_pick_by == BY_TG ? t->unit : t->tg;
        if (!w) continue;
        int k = 0;
        while (k < nw && who[k] != w) k++;
        if (k == nw && nw < 8) { who[nw] = w; times[nw++] = 0; }
        if (k < 8) times[k]++;
    }
    for (int x = 0; x < r.w; x++) tui_put_char(sf, r, r.x + x, y, '-', LS_ATTR_FAINT);
    if (s_pick) {
        lane_t one = {.id = s_pick};
        for (int i = 0; i < s_lanes; i++) if (s_lane[i].id == s_pick && s_by == s_pick_by) one = s_lane[i];
        if (s_pick_by == BY_PLACE) { if (s_pick < 3) one.slot = (uint8_t)s_pick; else one.hz = s_pick; }
        char id[16];
        const char *name;
        lane_label(&one, ask, s_pick_by, id, sizeof(id), &name);
        snprintf(line, sizeof(line), " %s%s%s%s ", s_pick_by == BY_TG ? "TG " : s_pick_by == BY_RADIO ? "RADIO " : "", id, name ? "  " : "", name ? name : "");
    } else snprintf(line, sizeof(line), " LAST CALLS ");
    tui_put_str(sf, r, r.x + 1, y, line, INK(TUI_CYAN));
    char t2[16];
    span_text(t2, sizeof(t2), total);
    snprintf(line, sizeof(line), " %d calls  %s ", n, t2);
    right(sf, r, y, line, LS_ATTR_DIM);
    y++;
    if (s_pick && nw && r.h > 5) {
        int x = r.x + 1;
        for (int k = 0; k < nw; k++) {
            const char *nm = s_pick_by != BY_TG && ask->name ? ask->name(who[k]) : NULL;
            snprintf(line, sizeof(line), "%s%.10s x%u", nm ? "" : s_pick_by == BY_TG ? "" : "TG ", nm ? nm : "", times[k]);
            if (!nm) snprintf(line, sizeof(line), "%s%u x%u", s_pick_by == BY_TG ? "" : "TG ", (unsigned)who[k], times[k]);
            if (x + (int)strlen(line) > r.x + r.w) break;
            tui_put_str(sf, r, x, y, line, s_pick_by == BY_TG ? TUI_ATTR(TUI_WHITE, TUI_BLACK) : INK(ls_calls_tg_hue(who[k])));
            x += (int)strlen(line) + 2;
        }
        y++;
    }
    /* A turn a row: when, which talkgroup, who, how long as a bar and in figures. */
    const bool wide = r.w >= 48;
    const int tgw = s_pick && s_pick_by == BY_TG ? 0 : wide ? 15 : 9, uw = wide ? 11 : 9;
    const int bx = r.x + 5 + tgw + uw, bw = r.x + r.w - bx - (wide ? 12 : 6);
    const int rows = r.y + r.h - y;
    if (s_log_top > n - rows) s_log_top = n - rows;
    if (s_log_top < 0) s_log_top = 0;
    int k = 0;
    for (int i = 0; i < ls_talk_count() && y < r.y + r.h; i++) {
        const ls_talk_t *t = ls_talk_at(i);
        if (t->sys != ask->sys || !picked(t) || k++ < s_log_top) continue;
        const bool live = ls_talk_live(t, now);
        const uint32_t ms = t->last_ms - t->start_ms;
        char id[24];
        if (live) snprintf(line, sizeof(line), "now");
        else ago_text(line, sizeof(line), now - t->last_ms);     /* since it ended, as everywhere */
        tui_put_str(sf, tui_rect_make(r.x, y, 5, 1), r.x + 4 - (int)strlen(line), y, line, live ? INK(TUI_GREEN) : LS_ATTR_FAINT);
        if (tgw) {
            const char *name = ask->name ? ask->name(t->tg) : NULL;
            if (name && wide) snprintf(id, sizeof(id), "%.13s", name);
            else snprintf(id, sizeof(id), "%s%u", t->flags & LS_TALK_DIRECT ? ">" : "", (unsigned)t->tg);
            tui_put_str(sf, tui_rect_make(r.x + 5, y, tgw - 1, 1), r.x + 5, y, id, INK(ls_calls_tg_hue(t->tg)));
        }
        if (t->name[0] && wide) snprintf(id, sizeof(id), "%.10s", t->name);
        else if (t->unit) snprintf(id, sizeof(id), "%u", (unsigned)t->unit);
        else snprintf(id, sizeof(id), "-");
        tui_put_str(sf, tui_rect_make(r.x + 5 + tgw, y, uw - 1, 1), r.x + 5 + tgw, y, id,
                    t->unit ? TUI_ATTR(TUI_WHITE, TUI_BLACK) : LS_ATTR_FAINT);
        const uint8_t hue = t->flags & LS_TALK_EMERGENCY ? TUI_RED : ls_calls_tg_hue(t->tg);
        const int len = bw > 0 ? (int)((uint64_t)ms * (unsigned)(bw * 2) / longest) : 0;
        for (int x = 0; x < bw && x * 2 <= len; x++) {
            const uint8_t b = t->flags & LS_TALK_ENC ? (uint8_t)(ls_braille_dot(1, 0) | (x * 2 < len ? ls_braille_dot(2, 1) : 0))
                                                     : (uint8_t)(ls_braille_dot(1, 0) | ls_braille_dot(2, 0) | (x * 2 < len ? ls_braille_dot(1, 1) | ls_braille_dot(2, 1) : 0));
            ls_braille_glyph_put(sf, r, bx + x, y, (int16_t)(0x2800 | b), live ? INK(hue) : HUE(hue));
        }
        span_text(t2, sizeof(t2), ms);
        if (wide) {
            if (t->flags & LS_TALK_EMERGENCY) snprintf(line, sizeof(line), "%6s SOS ", t2);
            else if (t->flags & LS_TALK_ENC) snprintf(line, sizeof(line), "%6s ENC ", t2);
            else if (t->quality != LS_TALK_NO_QUALITY) snprintf(line, sizeof(line), "%6s %3u%%", t2, t->quality);
            else snprintf(line, sizeof(line), "%6s     ", t2);
            right(sf, r, y, line, t->flags & LS_TALK_EMERGENCY ? INK(TUI_RED) : t->flags & LS_TALK_ENC ? INK(TUI_YELLOW) :
                  t->quality < 80 ? INK(TUI_YELLOW) : live ? INK(TUI_GREEN) : LS_ATTR_DIM);
        } else right(sf, r, y, t2, t->flags & LS_TALK_ENC ? INK(TUI_YELLOW) : live ? INK(TUI_GREEN) : LS_ATTR_DIM);
        y++;
    }
}

/* ------------------------------------------- before anybody has talked -- */

/* A receiver on a quiet channel still knows whose channel it is and what the
   site is busy with. Each line stands there from the start and says what it
   waits for until it is read. */
static int known(tui_surface *sf, tui_rect r, int y, const char *label, const char *value, const char *wait, uint8_t hue)
{
    if (y >= r.y + r.h) return y;
    tui_put_str(sf, r, r.x + 1, y, label, HUE(TUI_CYAN));
    tui_put_str(sf, r, r.x + 13, y, value[0] ? value : wait, value[0] ? INK(hue) : LS_ATTR_DIM);
    return y + 1;
}
static int who_p25(tui_surface *sf, tui_rect r, const p25_health_snapshot_t *h, const ls_talk_ask_t *ask)
{
    char v[64], n[16];
    int y = r.y;
    const bool any = h->tsbk_valid > 0;
    v[0] = 0;
    const unsigned sys = h->net_valid ? h->sysid : h->rfss_valid ? h->rfss_sysid : 0;
    if (h->net_valid) snprintf(v, sizeof(v), "%05X  SYSTEM %03X", (unsigned)h->wacn, sys);
    else if (sys) snprintf(v, sizeof(v), "not named  SYSTEM %03X", sys);
    y = known(sf, r, y, "NETWORK", v, any ? "waits for the site's network message" : "waits for the control channel", TUI_WHITE);
    v[0] = 0;
    if (h->rfss_valid) snprintf(v, sizeof(v), "%u-%u", h->rfss, h->site);
    if (h->rfss_valid && P25.dsd_nac > 0) { snprintf(n, sizeof(n), "  NAC %03X", (unsigned)P25.dsd_nac & 0xfffu); strcat(v, n); }
    y = known(sf, r, y, "SITE", v, any ? "waits for the site's own status" : "waits for the control channel", TUI_WHITE);
    v[0] = 0;
    if (ask->control_hz) snprintf(v, sizeof(v), "%u.%04u MHz", (unsigned)(ask->control_hz / 1000000u), (unsigned)(ask->control_hz % 1000000u / 100u));
    y = known(sf, r, y, "CONTROL", v, "no control channel set or found", TUI_YELLOW);
    v[0] = 0;
    if (P25.p25_iden_valid_count) snprintf(v, sizeof(v), "%u channel plan%s read", P25.p25_iden_valid_count, P25.p25_iden_valid_count == 1 ? "" : "s");
    y = known(sf, r, y, "CHANNELS", v, any ? "no plan yet, a grant would name no frequency" : "waits for the control channel", TUI_GREEN);
    /* The neighbours, two a line where they fit. */
    v[0] = 0;
    if (h->neighbor_count) snprintf(v, sizeof(v), "%u", h->neighbor_count);
    const int first = y;
    y = known(sf, r, y, "NEIGHBOURS", v, any ? "none named yet" : "waits for the control channel", TUI_GREEN);
    int x = r.x + 17, ny = first;
    for (int i = 0; i < (int)P25_HEALTH_NEIGHBOR_MAX && i < h->neighbor_count; i++) {
        const p25_health_neighbor_t *q = &h->neighbors[i];
        if (!q->rfss && !q->site) continue;
        if (q->frequency_hz) snprintf(v, sizeof(v), "%u-%u %u.%04u", q->rfss, q->site, (unsigned)(q->frequency_hz / 1000000u), (unsigned)(q->frequency_hz % 1000000u / 100u));
        else snprintf(v, sizeof(v), "%u-%u", q->rfss, q->site);
        if (x + 16 > r.x + r.w) { x = r.x + 17; ny++; }
        if (ny >= r.y + r.h) break;
        tui_put_str(sf, r, x, ny, v, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        x += 17;
    }
    return ny >= y ? ny + 1 : y;
}
static int who_dmr(tui_surface *sf, tui_rect r, const dmr_watch_t *w)
{
    char v[64];
    int y = r.y;
    v[0] = 0;
    if (w->slot_type_ok || w->emb_lc_ok) snprintf(v, sizeof(v), "%u", w->colour_code & 15u);
    y = known(sf, r, y, "COLOUR CODE", v, "waits for a DMR burst", TUI_WHITE);
    v[0] = 0;
    if (w->tracker.slot[0].bursts || w->tracker.slot[1].bursts) snprintf(v, sizeof(v), "repeater, both time slots marked");
    else if (w->unknown_slot) snprintf(v, sizeof(v), "a radio on its own, no slot marks");
    y = known(sf, r, y, "SENT BY", v, "waits for a DMR burst", TUI_WHITE);
    v[0] = 0;
    if (w->have_csbk) {
        char a[8];
        ago_text(a, sizeof(a), ls_talk_now() - (uint32_t)(w->csbk_us / 1000));
        snprintf(v, sizeof(v), "%s, %s ago", dmr_csbk_name(w->csbk.opcode, w->csbk.fid), a);
    }
    return known(sf, r, y, "CONTROL", v, "no control burst yet", TUI_GREEN);
}

/* Why there is nothing: only what the receiver can tell. Empty when the
   channel is read as it should be. */
static uint8_t verdict(char *one, char *two, size_t n, const ls_talk_ask_t *ask, const p25_health_snapshot_t *h)
{
    one[0] = two[0] = 0;
    unsigned syncs = 0;
    int have = 0;
    const ls_talk_air_t *a = ls_talk_air_at(ask->sys, 0, NULL);
    for (const ls_talk_air_t *q; (q = ls_talk_air_at(ask->sys, have, NULL)); have++) syncs += q->syncs;
    const char *what = ask->sys == LS_TALK_DMR ? "DMR" : "P25";
    if (!a || have < 20) return 0;                  /* five seconds first */
    if (!syncs && a->level < 8) {
        snprintf(one, n, "NOTHING COMES IN: LEVEL %u%%", a->level);
        snprintf(two, n, "Antenna, gain, or a channel that is off");
        return TUI_RED;
    }
    if (!syncs) {
        snprintf(one, n, "NO %s FRAME IN %u s AT LEVEL %u%%", what, (unsigned)have / 4u, a->level);
        snprintf(two, n, "Noise, another mode, or off frequency");
        return TUI_YELLOW;
    }
    if (ask->sys != LS_TALK_P25) return 0;
    const uint32_t all = h->tsbk_valid + h->tsbk_invalid;
    if (!h->nid_valid && h->nid_invalid > 4) {
        snprintf(one, n, "FRAMES FOUND, NONE READ CLEAN");
        snprintf(two, n, "Too weak, or two sites on one channel");
        return TUI_YELLOW;
    }
    if (h->nid_valid && !all) {
        snprintf(one, n, "P25, BUT NO CONTROL MESSAGES");
        snprintf(two, n, "A talk channel: quiet until a radio keys");
        return TUI_GREEN;
    }
    if (all > 20 && h->tsbk_valid * 2u < all) {
        snprintf(one, n, "%u%% OF THE CONTROL MESSAGES LOST", (unsigned)(h->tsbk_invalid * 100ull / all));
        snprintf(two, n, "Calls get lost: weak or reflected signal");
        return TUI_YELLOW;
    }
    return 0;
}

/* The kinds, a row each: name, how many, and when they came. */
static int kinds(tui_surface *sf, tui_rect r, unsigned sys)
{
    static const struct { const char *name; uint8_t hue; } P[LS_TALK_KINDS] = {
        {"GRANTS", TUI_GREEN}, {"UNITS", TUI_YELLOW}, {"SITE", TUI_CYAN}, {"PRIVATE/DATA", TUI_MAGENTA}, {"MAKER'S OWN", TUI_BLUE}, {"OTHER", TUI_WHITE}},
        M[LS_TALK_KINDS] = {{"CALL NAMES", TUI_GREEN}, {"SPEECH", TUI_YELLOW}, {"CONTROL", TUI_CYAN}, {"DATA", TUI_MAGENTA}, {NULL, 0}, {NULL, 0}};
    const int bx = r.x + 21, bw = r.x + r.w - bx;
    if (bw < 8) return 0;
    char t[16];
    axis(sf, tui_rect_make(bx, r.y, bw, 1), LS_TALK_KIND_BINS * LS_TALK_KIND_MS);
    tui_put_str(sf, r, r.x + 1, r.y, sys == LS_TALK_DMR ? "BURSTS" : "MESSAGES", INK(TUI_CYAN));
    const int rows = sys == LS_TALK_DMR ? 4 : LS_TALK_KINDS, each = r.h >= 1 + rows * 2 ? 2 : 1;
    ls_ink_keep(tui_rect_make(bx, r.y + 1, bw, r.h - 1));
    int y = r.y + 1;
    for (int k = 0; k < rows && y + each <= r.y + r.h; k++, y += each) {
        const uint32_t total = ls_talk_kind_total(sys, (unsigned)k);
        const uint8_t hue = sys == LS_TALK_DMR ? M[k].hue : P[k].hue;
        const uint8_t ink = hue == TUI_WHITE ? TUI_ATTR(TUI_WHITE, TUI_BLACK) : INK(hue);
        const int ly = y + each - 1;
        tui_put_str(sf, r, r.x + 1, ly, sys == LS_TALK_DMR ? M[k].name : P[k].name, total ? ink : LS_ATTR_DIM);
        if (total < 1000000u) snprintf(t, sizeof(t), "%u", (unsigned)total);
        else snprintf(t, sizeof(t), "%uk", (unsigned)(total / 1000u));
        tui_put_str(sf, r, bx - 1 - (int)strlen(t), ly, t, total ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_FAINT);
        unsigned most = 4;
        for (int b = 0; b < LS_TALK_KIND_BINS; b++) { const uint8_t *q = ls_talk_kinds_at(sys, b); if (q && q[k] > most) most = q[k]; }
        for (int x = 0; x < bw; x++) {
            int up[2];
            for (int d = 0; d < 2; d++) {
                const uint8_t *q = ls_talk_kinds_at(sys, (bw * 2 - 1 - (x * 2 + d)) * LS_TALK_KIND_BINS / (bw * 2));
                up[d] = q && q[k] ? 1 + q[k] * (each * 4 - 1) / (int)most : 0;
            }
            for (int e = 0; e < each; e++) {
                const int base = (each - 1 - e) * 4;
                uint8_t bits = 0;
                for (int d = 0; d < 2; d++) if (up[d] > base) bits |= ls_braille_column((unsigned)(up[d] - base > 4 ? 4 : up[d] - base), d);
                if (bits) ls_braille_put(sf, r, bx + x, y + e, (int16_t)(0x2800 | bits), ink);
                else if (e == each - 1) tui_put_char(sf, r, bx + x, y + e, '.', LS_ATTR_FAINT);
            }
        }
    }
    return y - r.y;
}

static bool quiet(unsigned sys)
{
    if (sys != LS_TALK_P25 && sys != LS_TALK_DMR) return false;
    for (int i = 0; i < ls_talk_count(); i++) if (ls_talk_at(i)->sys == sys) return false;
    return true;
}
static void draw_quiet(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask)
{
    EXT_RAM_BSS_ATTR static p25_health_snapshot_t h;
    EXT_RAM_BSS_ATTR static dmr_watch_t w;
    const bool dmr = ask->sys == LS_TALK_DMR, side = r.w >= 90, low = r.h < 26 && !side;
    if (dmr ? !dmr_watch_get(&w) : !p25_health_read(&h)) { memset(&w, 0, sizeof(w)); memset(&h, 0, sizeof(h)); }
    tui_rect l = side ? tui_rect_make(r.x, r.y, r.w / 2 - 1, r.h) : r;
    char one[56], two[56];
    const uint8_t bad = verdict(one, two, sizeof(one), ask, &h);
    int y = l.y;
    if (one[0]) {
        tui_put_str(sf, l, l.x + 1, y++, one, INK(bad));
        tui_put_str(sf, l, l.x + 1, y++, two, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        if (!low) y++;
    } else if (!dmr && h.tsbk_valid + h.tsbk_invalid) {
        const uint32_t all = h.tsbk_valid + h.tsbk_invalid;
        snprintf(one, sizeof(one), "CONTROL CHANNEL READ %u%%, NOBODY TALKS YET", (unsigned)(h.tsbk_valid * 100ull / all));
        tui_put_str(sf, l, l.x + 1, y++, one, INK(TUI_GREEN));
        if (!low) y++;
    } else if (dmr && dmr_watch_verdict(&w) == DMR_VERDICT_DMR) {
        tui_put_str(sf, l, l.x + 1, y++, w.csbk_ok ? "CONTROL BURSTS READ, NOBODY TALKS YET" : "DMR, NOBODY TALKS YET", INK(TUI_GREEN));
        if (!low) y++;
    }
    const tui_rect wr = tui_rect_make(l.x, y, l.w, l.y + l.h - y);
    y = dmr ? who_dmr(sf, wr, &w) : who_p25(sf, wr, &h, ask);
    if (!low) y++;
    const int rows = dmr ? 4 : LS_TALK_KINDS;
    int left = l.y + l.h - y;
    if (left >= 1 + rows) {
        const bool two_rows = left >= 1 + rows * 2 + (side ? 0 : 14);
        y += kinds(sf, tui_rect_make(l.x, y, l.w, 1 + rows * (two_rows ? 2 : 1)), ask->sys);
        if (!low) y++;
    }
    tui_rect rest = side ? tui_rect_make(r.x + r.w / 2 + 1, r.y, r.w - r.w / 2 - 1, r.h) : tui_rect_make(r.x, y, r.w, r.y + r.h - y);
    read_saved(ls_talk_now());
    const int cards = s_saved_n ? 1 + s_saved_n : 0;
    int air = rest.h - (cards ? cards : 0);
    if (air < 7) air = rest.h < 16 ? rest.h : 7;
    if (air > 10) air = 10;
    if (rest.h >= 4) draw_air(sf, tui_rect_make(rest.x, rest.y, rest.w, air), ask->sys);
    rest.y += air + 1; rest.h -= air + 1;
    if (cards && rest.h >= 3) {
        ls_ink_keep(tui_rect_make(rest.x, rest.y, rest.w, 1));
        for (int x = 0; x < rest.w; x++) tui_put_char(sf, rest, rest.x + x, rest.y, '-', LS_ATTR_FAINT);
        draw_saved(sf, rest, ask);
    }
}

/* ----------------------------------------------------------- the page -- */

static int make_keys(ls_btn_t *b, const ls_talk_ask_t *ask, char *show, size_t n)
{
    static const char *const BY[N_BY] = {"GROUPS", "RADIOS", "CHANNELS"};
    static const char *const SPAN[] = {"5 MIN", "15 MIN", "1 HOUR"};
    int k = 0;
    b[k++] = (ls_btn_t){.label = "LANES", .value = s_by == BY_PLACE && ask->sys == LS_TALK_DMR ? "SLOTS" : BY[s_by], .key = 'b'};
    b[k++] = (ls_btn_t){.label = "CLOCK", .value = SPAN[s_span], .key = 'z'};
    if (s_pick) snprintf(show, n, "%u", (unsigned)s_pick);
    else snprintf(show, n, "ALL");
    if (s_pick > 0xffffffu) snprintf(show, n, "%u.%04u", (unsigned)(s_pick / 1000000u), (unsigned)(s_pick % 1000000u / 100u));
    b[k++] = (ls_btn_t){.label = "SHOW", .value = show, .key = 'x', .on = s_pick != 0, .dim = !s_pick};
    const uint32_t tg = ls_talk_picked();
    if (ask->hold) b[k++] = (ls_btn_t){.label = "HOLD", .value = ask->held ? "ON" : "OFF", .key = 'h', .on = ask->held != 0, .dim = !tg && !ask->held};
    if (ask->lockout) b[k++] = (ls_btn_t){.label = "LOCKOUT", .key = 'k', .dim = !tg};
    return k;
}

bool ls_talk_draw(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask)
{
    if (s_sys != ask->sys) { s_sys = ask->sys; s_pick = 0; s_top = s_log_top = 0; if (s_by == BY_PLACE) s_by = BY_TG; }
    const uint32_t now = ls_talk_now(), span = SPAN_MIN[s_span] * 60000u;
    s_hits = 0;
    s_keys_at = tui_rect_make(r.x, r.y, 0, 0);
    if (r.h < 6 || r.w < 30) { s_lanes_at = s_log_at = s_keys_at; return true; }
    if (quiet(ask->sys)) { s_lanes = 0; s_lanes_at = s_log_at = s_keys_at; draw_quiet(sf, r, ask); return true; }
    gather(ask->sys, now, span);
    ls_btn_t b[5];
    char show[16];
    const int n = make_keys(b, ask, show, sizeof(show));
    const bool side = r.w >= 90;
    const bool deck = ls_btn_deck_on();
    const int kh = deck || (r.h < 14 && !side) ? 0 : ls_tui_compact() ? 1 : 4;
    if (kh || deck) {
        s_keys_at = tui_rect_make(r.x, r.y + r.h - kh, r.w, kh);
        ls_btn_bar_raised_slot(sf, s_keys_at, b, n, -1, LS_BTN_SLOT_WATERFALL);
        r.h -= kh;
    }
    if (side) {
        const int lw = r.w * 3 / 5;
        draw_lanes(sf, tui_rect_make(r.x, r.y, lw - 2, r.h), ask, now, span);
        draw_log(sf, tui_rect_make(r.x + lw, r.y, r.w - lw, r.h), ask, now);
        return true;
    }
    int lanes = 1 + s_lanes * (r.h >= 24 ? 2 : 1);
    const int most = r.h >= 24 ? r.h * 3 / 5 : r.h / 2;
    if (lanes > most) lanes = most;
    if (lanes < 4) lanes = 4;
    if (!s_lanes && lanes < most) lanes = most < 12 ? most : 12;
    draw_lanes(sf, tui_rect_make(r.x, r.y, r.w, lanes), ask, now, span);
    draw_log(sf, tui_rect_make(r.x, r.y + lanes, r.w, r.h - lanes), ask, now);
    return true;
}

static void pick(uint32_t id)
{
    if (s_pick == id && s_pick_by == s_by) s_pick = 0;
    else { s_pick = id; s_pick_by = s_by; }
    s_log_top = 0;
}

bool ls_talk_key(ls_tk_t k, char ch, const ls_talk_ask_t *ask)
{
    if (k == LS_TK_UP || k == LS_TK_DOWN) {
        if (!s_lanes) return false;
        int at = k == LS_TK_UP ? s_lanes : -1;
        for (int i = 0; i < s_lanes; i++) if (s_pick_by == s_by && s_lane[i].id == s_pick) at = i;
        at += k == LS_TK_DOWN ? 1 : -1;
        if (at < 0 || at >= s_lanes) { s_pick = 0; return true; }
        s_pick = s_lane[at].id; s_pick_by = s_by; s_log_top = 0;
        if (at < s_top) s_top = at;
        return true;
    }
    if (k == LS_TK_PGDN || k == LS_TK_PGUP) { s_log_top += k == LS_TK_PGDN ? 5 : -5; if (s_log_top < 0) s_log_top = 0; return true; }
    if (k == LS_TK_ESC && s_pick) { s_pick = 0; return true; }
    if (k != LS_TK_CHAR) return false;
    switch (ch) {
    case 'b': case 'B': s_by = (uint8_t)((s_by + 1) % N_BY); s_top = 0; return true;
    case 'z': case 'Z': s_span = (uint8_t)((s_span + 1) % 3); return true;
    case 'x': case 'X': s_pick = 0; s_log_top = 0; return true;
    case 'h': case 'H':
        if (!ask->hold) return false;
        if (ls_talk_picked() && ls_talk_picked() != ask->held) ask->hold(ls_talk_picked());
        else ask->hold(0);
        return true;
    case 'k': case 'K':
        if (!ask->lockout || !ls_talk_picked()) return false;
        ask->lockout(ls_talk_picked());
        return true;
    default: return false;
    }
}

bool ls_talk_touch(int col, int row, const ls_talk_ask_t *ask)
{
    if (s_keys_at.h > 0 && (tui_rect_contains(s_keys_at, col, row) || row >= LS_DECK_ROW)) {
        const int i = ls_btn_hit_slot(col, row, LS_BTN_SLOT_WATERFALL);
        static const char K[] = "bzxhk";
        char c = i >= 0 && i < 5 ? K[i] : 0;
        if (c) return ls_talk_key(LS_TK_CHAR, c, ask);
        if (row < LS_DECK_ROW) return true;
    }
    if (ls_slide_pick_tap_is_lift(&s_slide)) return true;
    for (int i = 0; i < s_hits; i++)
        if (tui_rect_contains(s_hit[i].r, col, row)) { pick(s_hit[i].id); return true; }
    if (s_lanes_at.h > 0 && tui_rect_contains(s_lanes_at, col, row)) { s_pick = 0; return true; }
    if (s_log_at.h > 0 && tui_rect_contains(s_log_at, col, row)) {
        /* The upper half of the calls goes back towards now, the lower half further back. */
        s_log_top += row >= s_log_at.y + s_log_at.h / 2 ? s_log_at.h / 2 : -(s_log_at.h / 2);
        if (s_log_top < 0) s_log_top = 0;
        return true;
    }
    return false;
}

/* ----------------------------------------------------------- the site -- */

int ls_talk_site(tui_surface *sf, tui_rect r, const ls_talk_ask_t *ask)
{
    typedef struct { uint32_t hz; const ls_talk_t *t; } ch_t;
    ch_t c[16];
    int n = 0;
    if (quiet(ask->sys)) return 0;      /* the whole page says it (draw_quiet) */
    const uint32_t now = ls_talk_now();
    if (ask->control_hz) c[n++] = (ch_t){ask->control_hz, NULL};
    for (int i = 0; i < ls_talk_count(); i++) {
        const ls_talk_t *t = ls_talk_at(i);
        if (t->sys != ask->sys || !t->hz) continue;
        int k = 0;
        while (k < n && c[k].hz != t->hz) k++;
        if (k < n) { if (!c[k].t) c[k].t = t; continue; }
        if (n < 16) c[n++] = (ch_t){t->hz, t};
    }
    for (int i = 1; i < n; i++)
        for (int k = i; k > 0 && c[k - 1].hz > c[k].hz; k--) { const ch_t t = c[k]; c[k] = c[k - 1]; c[k - 1] = t; }
    int busy = 0, talk = 0;
    for (int i = 0; i < n; i++) if (!ask->control_hz || c[i].hz != ask->control_hz) { talk++; busy += c[i].t && ls_talk_live(c[i].t, now); }
    char line[48];
    snprintf(line, sizeof(line), "CHANNELS  %d OF %d IN USE", busy, talk);
    /* Every channel is on the board: where boxes of three lines do not all fit,
       two lines, and then the frequency alone. */
    static const uint8_t WIDE[] = { 17, 15, 10 };
    int tall = 3, cols = 1, rows = 1;
    for (int k = 0; k < 3; k++) {
        tall = 3 - k;
        cols = r.w / WIDE[k] > 0 ? r.w / WIDE[k] : 1;
        rows = (n + cols - 1) / cols;
        if (rows * tall + 1 <= r.h) break;
    }
    if (rows * tall + 1 > r.h) rows = (r.h - 1) / tall;
    if (rows < 1 || !n) {
        if (r.h < 1) return 0;
        tui_put_str(sf, r, r.x + 1, r.y, n ? line : "CHANNELS  none heard yet", LS_ATTR_DIM);
        return 1;
    }
    tui_put_str(sf, r, r.x + 1, r.y, line, INK(busy ? TUI_GREEN : TUI_CYAN));
    const int w = r.w / cols, pitch = tall > 1 && rows * (tall + 1) <= r.h ? tall + 1 : tall;
    for (int i = 0; i < n && i < rows * cols; i++) {
        const tui_rect b = tui_rect_make(r.x + (i % cols) * w, r.y + 1 + (i / cols) * pitch, w - 1, tall);
        const bool ctl = ask->control_hz && c[i].hz == ask->control_hz, live = c[i].t && ls_talk_live(c[i].t, now);
        /* In use green, the control channel blue, quiet dark: the whole box. */
        const uint8_t at = live ? ls_ink_hue(TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT)) : ctl ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLUE) : LS_ATTR_DIM;
        if (live || ctl) tui_fill(sf, b, ' ', at);
        else tui_vline(sf, b, b.x, b.y, tall, '|', LS_ATTR_FAINT);
        const tui_rect in = tui_rect_make(b.x + 1, b.y, b.w - 1, tall);
        snprintf(line, sizeof(line), "%u.%04u", (unsigned)(c[i].hz / 1000000u), (unsigned)(c[i].hz % 1000000u / 100u));
        tui_put_str(sf, in, in.x, b.y, line, at);
        if (ctl) { tui_put_str(sf, in, in.x, b.y + 1, "CONTROL", at); continue; }
        const char *name = ask->name ? ask->name(c[i].t->tg) : NULL;
        if (name) snprintf(line, sizeof(line), "%s", name);
        else snprintf(line, sizeof(line), "TG %u", (unsigned)c[i].t->tg);
        tui_put_str(sf, in, in.x, b.y + 1, line, at);
        if (live && c[i].t->unit) snprintf(line, sizeof(line), "%u", (unsigned)c[i].t->unit);
        else if (live) line[0] = 0;
        else { char a[8]; ago_text(a, sizeof(a), now - c[i].t->last_ms); snprintf(line, sizeof(line), "%s ago", a); }
        tui_put_str(sf, in, in.x, b.y + 2, line, live ? at : LS_ATTR_FAINT);
    }
    return 1 + rows * pitch;
}

/* --------------------------------------------------------- DMR slots -- */

/* A DMR carrier is two conversations taking turns every 30 ms, so the page's
   picture is two lanes on one clock: who held each slot in the last minute.
   The lane being heard stands lit. */
#define SLOT_SPAN 60000u

/* What Basic Privacy or encryption does to this call, in one word or two. */
static uint8_t slot_privacy(char *out, size_t n, const dmr_call_t *c, const dmr_listen_t *f)
{
    if (!c->encrypted) { snprintf(out, n, "CLEAR"); return TUI_GREEN; }
    if (!f->hear_encrypted) { snprintf(out, n, "ENCRYPTED"); return TUI_YELLOW; }
    const unsigned key = dmr_voice_bp_key();
    if (key) snprintf(out, n, "BP KEY %u", key);
    else snprintf(out, n, "ENC, NO KEY");
    return key ? TUI_MAGENTA : TUI_YELLOW;
}

/* As tall as its lane, at the end of it. */
static void slot_hold_key(tui_surface *sf, tui_rect r, bool on)
{
    const uint8_t at = on ? ls_ink_hue(TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT)) : INK(TUI_YELLOW);
    if (r.w < 6 || r.h < 3) return;
    tui_fill(sf, r, ' ', on ? at : TUI_ATTR(TUI_WHITE, TUI_BLACK));
    if (!on) tui_box(sf, r, NULL, HUE(TUI_YELLOW));
    tui_put_str(sf, r, r.x + (r.w - 4) / 2, r.y + r.h / 2, on ? "HELD" : "HOLD", at);
}

static void slot_lane(tui_surface *sf, tui_rect r, const dmr_watch_t *w, const dmr_listen_t *f, unsigned slot, unsigned sel, bool keys)
{
    const dmr_call_t *c = &w->call[slot - 1];
    const int64_t now = (int64_t)ls_talk_now() * 1000;
    const bool live = c->active && now - c->last_us <= DMR_CALL_TIMEOUT_US;
    /* Speech with nobody's name on it: the link control has not been read. */
    const bool voice = !live && w->voice_us[slot - 1] && now - w->voice_us[slot - 1] < 500000;
    const bool heard = sel == slot && (live || voice);
    const uint8_t hue = live ? ls_calls_tg_hue(c->lc.destination) : voice ? TUI_YELLOW : TUI_CYAN;
    const uint8_t strong = live ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM;
    char line[72], t[16], a[8];
    int y = r.y;
    if (keys) {
        const tui_rect k = ls_talk_slot_hold(r);
        if (c->have_lc && c->group) slot_hold_key(sf, k, f->hold == c->lc.destination);
        r.w = k.x - 1 - r.x;
    }

    /* The head: which slot, and what goes on in it. Lit across when heard. */
    const uint8_t lit = ls_ink_hue(TUI_ATTR(TUI_BLACK, TUI_GREEN | TUI_BRIGHT));
    const tui_rect head = tui_rect_make(r.x, y, r.w, 1);
    if (heard) tui_fill(sf, head, ' ', lit);
    snprintf(line, sizeof(line), "SLOT %u%s", slot, heard ? " / LISTENING" : f->slot == slot ? " / CHOSEN" : "");
    tui_put_str(sf, head, r.x + (heard ? 1 : 0), y, line, heard ? lit : INK(hue));
    /* Length and quality are the log's, so the lane and the list agree. */
    const ls_talk_t *e = NULL;
    for (int i = 0; i < ls_talk_count(); i++) {
        const ls_talk_t *q = ls_talk_at(i);
        if (q->sys != LS_TALK_DMR || q->slot != slot) continue;
        if (c->have_lc && q->tg == c->lc.destination) e = q;
        break;
    }
    const uint32_t ms = !c->have_lc ? 0 : e ? e->last_ms - e->start_ms : dmr_call_duration_ms(c, now);
    span_text(t, sizeof(t), ms);
    const uint32_t gone = e ? ls_talk_now() - e->last_ms : (uint32_t)((now - c->last_us) / 1000);
    ago_text(a, sizeof(a), gone);
    if (live && !dmr_listen_matches(f, slot, c)) snprintf(line, sizeof(line), "PASSED OVER  %s", t);
    else if (live) snprintf(line, sizeof(line), "ON AIR  %s", t);
    else if (voice) snprintf(line, sizeof(line), "VOICE");
    else if (c->have_lc) snprintf(line, sizeof(line), "%s, %s ago", t, a);
    else line[0] = 0;
    right(sf, tui_rect_make(r.x, y, r.w - (heard ? 1 : 0), 1), y, line, heard ? lit : live || voice ? INK(TUI_GREEN) : LS_ATTR_FAINT);
    y++;

    /* Trace rows at the foot; what is known of the call between. */
    const int left = r.h - 1, trace = left >= 9 ? 3 : left >= 4 ? 2 : 1;
    tui_rect in = tui_rect_make(r.x, y, r.w, left - trace);
    ls_talk_lane(sf, tui_rect_make(r.x, r.y + r.h - trace, r.w, trace), LS_TALK_DMR, (int)slot, SLOT_SPAN);
    if (in.h < 1) return;
    if (!c->have_lc) {
        /* Quiet still says what the slot carries: control or data bursts. */
        const bool ctl = w->have_csbk && w->csbk_slot == slot, data = w->have_data_hdr && w->data_hdr_slot == slot;
        if (voice) snprintf(line, sizeof(line), "Someone is talking, no name read yet");
        else if (data && (!ctl || w->data_hdr_us > w->csbk_us)) { ago_text(a, sizeof(a), (uint32_t)((now - w->data_hdr_us) / 1000)); snprintf(line, sizeof(line), "Quiet, data %s ago", a); }
        else if (ctl) { ago_text(a, sizeof(a), (uint32_t)((now - w->csbk_us) / 1000)); snprintf(line, sizeof(line), "Quiet, control data %s ago", a); }
        else snprintf(line, sizeof(line), "Quiet");
        ls_safe_line(sf, in, in.y, line, voice ? INK(TUI_YELLOW) : LS_ATTR_DIM);
        return;
    }
    char id[16], who[48];
    snprintf(id, sizeof(id), "%u", (unsigned)c->lc.destination);
    if (c->alias.text[0]) snprintf(who, sizeof(who), "FROM %u  %.20s", (unsigned)c->lc.source, c->alias.text);
    else snprintf(who, sizeof(who), "FROM %u", (unsigned)c->lc.source);
    const char *kind = c->group ? "TALKGROUP" : "PRIVATE CALL TO";
    const int big = in.h >= 2 + LS_CALLS_BIG_ROWS && ls_calls_big_width(id) < in.w ? LS_CALLS_BIG_ROWS : 0;
    if (big) {
        const int bw = ls_calls_big_width(id) + 2;
        ls_calls_big_text(sf, in, in.x, y, id, live ? INK(hue) : HUE(hue));
        tui_put_str(sf, in, in.x + bw, y, kind, LS_ATTR_DIM);
        if (bw + (int)strlen(who) <= in.w) tui_put_str(sf, in, in.x + bw, y + 1, who, strong);
        else { tui_put_str(sf, in, in.x, y + big, who, strong); y++; }
        y += big;
    } else {
        /* One line, and the caller on it while he fits. */
        snprintf(line, sizeof(line), "%s %s", in.w >= 60 ? kind : c->group ? "TG" : "TO", id);
        tui_put_str(sf, in, in.x, y, line, live ? INK(hue) : HUE(hue));
        const int wx = (int)strlen(line) + 2;
        if (wx + (int)strlen(who) > in.w && in.h >= 3) { tui_put_str(sf, in, in.x, ++y, who, strong); y++; }
        else { tui_put_str(sf, in, in.x + wx, y, who, strong); y++; }
    }
    int x = in.x;
    if (y >= in.y + in.h) {
        /* A low lane goes on beside the caller when it is wide. */
        if (in.w < 90) {
            if (c->encrypted) right(sf, in, y - 1, "ENC", live ? INK(TUI_YELLOW) : HUE(TUI_YELLOW));
            return;
        }
        x += in.w / 2;
        y--;
    }
    /* How it is sent and how well it arrives. */
    const uint8_t ph = slot_privacy(line, sizeof(line), c, f);
    tui_put_str(sf, in, x, y, line, live ? INK(ph) : HUE(ph));
    x += (int)strlen(line) + 2;
    if (ms >= 600u) {
        const uint32_t got = c->voice_bursts * 6000u / ms;
        const unsigned pc = e && e->quality != LS_TALK_NO_QUALITY ? e->quality : got > 100u ? 100u : (unsigned)got;
        snprintf(line, sizeof(line), "%u%% HEARD", pc);
        tui_put_str(sf, in, x, y, line, pc < 80 ? INK(TUI_YELLOW) : strong);
        x += (int)strlen(line) + 2;
    }
    if (heard) {
        snprintf(line, sizeof(line), "BIT ERR %.1f%%", (double)(dmr_voice_error_rate(slot) * 100.0f));
        if (x + (int)strlen(line) <= in.x + in.w) { tui_put_str(sf, in, x, y, line, HUE(TUI_CYAN)); x += (int)strlen(line) + 2; }
    }
    if (c->have_gps) {
        snprintf(line, sizeof(line), "AT %.4f %.4f", (double)c->gps.latitude, (double)c->gps.longitude);
        if (x + (int)strlen(line) <= in.x + in.w) tui_put_str(sf, in, x, y, line, INK(TUI_CYAN));
        else if (y + 1 < in.y + in.h) tui_put_str(sf, in, in.x, y + 1, line, INK(TUI_CYAN));
    }
}

int ls_talk_slots(tui_surface *sf, tui_rect r, const void *watch, const void *filter, unsigned sel)
{
    const dmr_watch_t *w = watch;
    const dmr_listen_t *f = filter;
    if (r.h < 5 || r.w < 24) return 0;
    if (ls_talk_slots_boxed(r)) ls_panel_box(sf, r, "TIME SLOTS", TUI_CYAN);
    const bool keys = r.w >= 40 && !ls_tui_real_keys() && !ls_tui_compact();
    for (unsigned n = 1; n <= 2; n++) slot_lane(sf, ls_talk_slot_rect(r, n), w, f, n, sel, keys);
    /* The clock stands between the lanes: it is the same for both. */
    const tui_rect one = ls_talk_slot_rect(r, 1);
    axis(sf, tui_rect_make(one.x, one.y + one.h, keys ? one.w - 10 : one.w, 1), SLOT_SPAN);
    return r.h;
}
