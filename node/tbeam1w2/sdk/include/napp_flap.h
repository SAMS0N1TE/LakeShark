/* Split-flap cards for node apps, as terminalbay.com's departures board
 * does them in one bit: a card shows a character cut out of a lit ground,
 * split across the middle. A new character flips in: the old top half
 * falls onto the split (ease in), then the new bottom half lands (ease out).
 * Only a real change starts a flip.
 *
 *   SMALL  7 x 11, the node's 5 x 7 capitals, the split as a notch in each
 *          edge so it does not cut the letter. Any app.
 *   BIG    24 x 38, digits and '-', the split on row 19: include the app's
 *          flapfont.h (sdk/tools/flapfont.py) before this file.
 *
 * Static functions in a header: each app gets its own copy, nothing more is
 * exported. flap_set(f, c, now, delay) starts a flip after delay ms;
 * flap_draw(f, now) draws it and says whether it still moves (then ask for
 * the next frame with napp_next_frame(25)). Used by CLOCK and POCSAG. */
#pragma once
#include "napp.h"
/* A flap: a lit card with its character cut out, split across the middle.
 * BIG: 24 x 38, the split on row 19, digits from flapfont.h. SMALL: 7 x 11
 * for letters and digits, the node's 5 x 7 font, the split as a notch in
 * each edge so it does not cut the letter. */
enum { BIG, SMALL };
#define BW 24
#define BH 38
#define BS 19
#define SW 7
#define SH 11
#define SS 5
#define BIG_T1 130
#define BIG_T2 160
#define SM_T1 80
#define SM_T2 100

typedef struct { uint8_t kind; int16_t x, y; char cur, from; uint32_t t0; } flap_t;

static uint8_t *FB;   /* napp_fb(), set by the first flap drawn */
static inline bool getp(int x, int y) { return (unsigned)x < W && (unsigned)y < H && (FB[(y >> 3) * W + x] >> (y & 7) & 1); }
static inline void setp(int x, int y, bool on)
{
    if((unsigned)x >= W || (unsigned)y >= H) return;
    uint8_t *b = &FB[(y >> 3) * W + x];
    if(on) *b |= (uint8_t)(1u << (y & 7));
    else *b &= (uint8_t)~(1u << (y & 7));
}

#ifdef FLAP_GW
static int glyph_of(char c)
{
    for(int i = 0; FLAP_CHARS[i]; i++) if(FLAP_CHARS[i] == c) return i;
    return -1;
}
#endif

/* the card at rest, drawn into the frame */
static void card_draw(int kind, int x, int y, char c)
{
    if(!FB) FB = napp_fb();
    const int w = kind == BIG ? BW : SW, h = kind == BIG ? BH : SH;
    if(c == ' ' && kind == SMALL) { fill(x, y, x + w - 1, y + h - 1, false); return; }   /* a gap between words; a big blank is a card */
    fill(x, y, x + w - 1, y + h - 1, true);
    setp(x, y, false); setp(x + w - 1, y, false); setp(x, y + h - 1, false); setp(x + w - 1, y + h - 1, false);
    if(kind == BIG) {
#ifdef FLAP_GW
        const int g = glyph_of(c);
        if(g >= 0)
            for(int r = 0; r < FLAP_GH; r++) {
                const uint32_t m = FLAP_GLYPH[g][r];
                for(int k = 0; k < FLAP_GW; k++) if(m >> k & 1) setp(x + 4 + k, y + 4 + r, false);
            }
#endif
        hline(x, x + w - 1, y + BS, false);
    } else {
        const char s[2] = {c, 0};
        text_dark(x + 1, y + 2, s);
        setp(x, y + SS, false); setp(x + w - 1, y + SS, false);
    }
}

/* rows of a card, read back from the frame: bit k = column k */
static void card_rows(int kind, int x, int y, char c, uint32_t *rows)
{
    const int w = kind == BIG ? BW : SW, h = kind == BIG ? BH : SH;
    card_draw(kind, x, y, c);
    for(int r = 0; r < h; r++) {
        uint32_t m = 0;
        for(int k = 0; k < w; k++) if(getp(x + k, y + r)) m |= 1u << k;
        rows[r] = m;
    }
}
static void put_row(int x, int y, int w, uint32_t m) { for(int k = 0; k < w; k++) setp(x + k, y, m >> k & 1); }

static float ease_in(float t) { return t * t; }
static float ease_out(float t) { return 1.0f - (1.0f - t) * (1.0f - t); }

/* Draws a flap at time now; true while it still moves. */
static bool flap_draw(flap_t *f, uint32_t now)
{
    const int kind = f->kind, w = kind == BIG ? BW : SW, h = kind == BIG ? BH : SH, s = kind == BIG ? BS : SS;
    const uint32_t t1 = kind == BIG ? BIG_T1 : SM_T1, t2 = kind == BIG ? BIG_T2 : SM_T2;
    const uint32_t t = now - f->t0;
    if(!f->t0 || f->from == f->cur || t >= t1 + t2 || (int32_t)(now - f->t0) < 0) {
        if((int32_t)(now - f->t0) < 0) { card_draw(kind, f->x, f->y, f->from); return true; }   /* waits its turn */
        card_draw(kind, f->x, f->y, f->cur);
        return false;
    }
    uint32_t O[BH], N[BH];
    card_rows(kind, f->x, f->y, f->from, O);
    card_rows(kind, f->x, f->y, f->cur, N);
    uint32_t R[BH];
    const uint32_t edge_mask = (1u << w) - 1 - 1 - (1u << (w - 1));   /* a dark line across, inside the corners */
    if(t < t1) {
        /* the old top half falls onto the split; the new top half is behind it */
        const float p = ease_in((float)t / (float)t1);
        const int hf = (int)((float)s * (1.0f - p) + 0.5f);
        for(int r = 0; r < s; r++) R[r] = N[r];
        for(int i = 0; i < hf; i++) R[s - hf + i] = O[i * s / hf];
        if(hf > 0 && hf < s) R[s - hf - 1] &= ~edge_mask;
        for(int r = s; r < h; r++) R[r] = O[r];
    } else {
        /* the new bottom half lands over the old one */
        const int b = h - 1 - s;
        const float q = ease_out((float)(t - t1) / (float)t2);
        const int hb = (int)((float)b * q + 0.5f);
        for(int r = 0; r <= s; r++) R[r] = N[r];
        for(int r = s + 1; r < h; r++) R[r] = O[r];
        for(int i = 0; i < hb; i++) R[s + 1 + i] = N[s + 1 + i * b / hb];
        if(hb > 0 && hb < b) R[s + 1 + hb] &= ~edge_mask;
    }
    for(int r = 0; r < h; r++) put_row(f->x, f->y + r, w, R[r]);
    return true;
}

/* a new character for a flap: it flips from the one it shows now, after delay ms */
static void flap_set(flap_t *f, char c, uint32_t now, uint32_t delay)
{
    if(f->cur == c) return;
    const uint32_t t1 = f->kind == BIG ? BIG_T1 : SM_T1, t2 = f->kind == BIG ? BIG_T2 : SM_T2;
    const bool moving = f->t0 && f->from != f->cur && now - f->t0 < t1 + t2;
    f->from = moving ? f->from : f->cur;   /* mid-flip: it lands on the newest */
    f->cur = c;
    if(!moving) f->t0 = (now + delay) ? now + delay : 1;
}

/* the board: HH MM big, then the date and the seconds small */
