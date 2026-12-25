/* @NAME@: @SUB@. From lsdk's catch template.
 *
 * It learns for a few seconds what is always on the air here, then names what is new: a remote, a
 * doorbell. The picture is all of it since the start, and a touch on it says what that was. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_film.h"               /* the picture of the whole sitting */
#include "lap_listen.h"             /* a radio that opens and comes back by itself */
#include "lap_quiet.h"              /* what is new against the quiet */
#include <stdio.h>
#include <stdlib.h>

LAP_ICON_PX("....................", "....................", "..2..............2..", ".2..a..........a..2.", ".2.a....ffff....a.2.", ".2.a...ffffff...a.2.",
            ".2.a....ffff....a.2.", ".2..a..........a..2.", "..2.....cccc.....2..", "........cccc........", "........cccc........", ".......cccccc.......",
            "....................", "..8..8..e..8..8..8..", "..8..8..e..8..8..8..", ".88.88.eee.88.88.88.", "....................", "....................");

enum { X = 1, Y = 11, STEPS = 128, WIDE = 1000000, LEARN = 40, KEYS = 4 };         /* asks for 1 MHz: 128 steps of 8 kHz */
static const struct { const char *name; uint32_t khz; } BAND[KEYS] = { { "315", 315000 }, { "433", 433920 }, { "868", 868300 }, { "915", 915000 } };
static lap_listen_t R; static lap_quiet_t Q; static lap_film_t F; static lap_btn_t keys[KEYS];
static struct { float db[STEPS], floor; uint32_t seq, at; int band, count, over, step, w, h; void *mem; char spot[64]; } s;
static double mhz(int step) { return (R.st.center_hz + (step + 0.5 - STEPS / 2) * R.st.rate_hz / STEPS) / 1e6; }   /* where the radio really is */

static void listen(int band)
{
    s.band = band; s.count = 0; s.seq = 0; s.spot[0] = 0;
    lap_listen_off(&R);
    lap_listen_init(&R, BAND[band].khz * 1000ull, WIDE);
    R.flags = LAP_LISTEN_NO_IQ | LAP_LISTEN_SDR_FIRST;              /* the board's own spectrum is enough */
    lap_quiet_clear(&Q, STEPS);
}

static void look(void)                                             /* one new line of the spectrum */
{
    int16_t v[STEPS];
    int first, last;
    for (int i = 0; i < STEPS; i++) v[i] = (int16_t)(s.db[i] * 10);
    if (Q.looks < LEARN) {
        lap_quiet_learn(&Q, v);
        s.floor = 0;
        for (int i = 0; i < STEPS; i++) s.floor += lap_quiet_top(&Q, i) / 10.0f / STEPS;
        if (Q.looks == LEARN) lap_film_init(&F, s.mem, STEPS, 240, 250, s.floor - 10);
        return;
    }
    lap_film_add(&F, s.db, STEPS, lap_millis());
    const int over = lap_quiet_over(&Q, v, 100, &first, &last);     /* 10 dB over what was learned */
    if (!over) return;
    if (!s.count || lap_millis() - s.at > 700) { s.count++; s.over = 0; lap_haptic(LAP_HAPTIC_TICK); }
    if (over > s.over) { s.over = over; s.step = (first + last) / 2; }
    s.at = lap_millis();
}
static void draw(void)
{
    const int w = lap_cols(), kh = lap_ui_keys_rows(KEYS), ky = lap_rows() - kh;
    const bool runs = lap_listen_step(&R);
    uint32_t seq;
    lap_clear(LAP_UI_DIM);
    if (runs && lap_rx_spectrum(R.h, s.db, STEPS, &seq) == STEPS && seq != s.seq) { s.seq = seq; look(); }
    lap_put_str(1, 0, lap_listen_word(&R), lap_listen_ink(&R));
    lap_put_str(10, 0, runs ? lap_listen_name(&R) : R.why, LAP_UI_DIM);
    if (s.count) {
        char big[12];
        snprintf(big, sizeof(big), "%.2f", mhz(s.step));
        for (int i = 0; big[i]; i++)
            if (!lap_big_char(1 + i * 4, 2, big[i], LAP_ATTR(LAP_UI_VALUE, LAP_BLACK))) lap_fill(2 + i * 4, 6, 1, 1, LAP_SEXT(0x3c), LAP_ATTR(LAP_UI_VALUE, LAP_BLACK));
        lap_printf(1, 7, LAP_ATTR(LAP_UI_LIVE, LAP_BLACK), "MHz, %d dB over the quiet, %u s ago", s.over / 10, (unsigned)((lap_millis() - s.at) / 1000));
        lap_printf(1, 8, LAP_UI_TEXT, "number %d since the start", s.count);
    } else if (runs && Q.looks < LEARN) {
        lap_put_str(1, 3, "learning what is always here", LAP_UI_TEXT);
        lap_ui_meter(1, 5, w - 2, Q.looks / (float)LEARN, LAP_UI_LIVE);
    } else if (runs) lap_put_str(1, 3, "nothing new yet", LAP_UI_TEXT);
    s.w = w - 2; s.h = ky - 13;
    if (Q.looks >= LEARN) lap_film_draw(&F, X, Y, s.w, s.h, s.floor + 6, s.floor + 45);
    if (runs) { lap_printf(1, 10, LAP_UI_DIM, "%.2f", mhz(0)); lap_printf(w - 7, 10, LAP_UI_DIM, "%.2f", mhz(STEPS - 1)); }
    lap_put_str(1, ky - 2, s.spot, LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK));
    for (int i = 0; i < KEYS; i++) keys[i] = (lap_btn_t){ BAND[i].name, NULL, (char)('1' + i), i == s.band, false, false };
    lap_ui_keys(0, ky, w, kh, keys, KEYS, -1);
}
static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    lap_film_spot_t p;                                              /* what the picture has there */
    if (k >= 0) { listen(k); return true; }
    if (Q.looks < LEARN || !lap_film_pick(&F, s.w, s.h, col - X, row - Y, &p)) return false;
    snprintf(s.spot, sizeof(s.spot), "%.2f MHz, %.0f dB, %u s ago", mhz(p.bin), (double)(p.db - s.floor), (unsigned)(p.ago_ms / 1000));
    return true;
}
static bool key(lap_key_t k, char ch)
{
    const bool mine = k == LAP_KEY_CHAR && ch >= '1' && ch < '1' + KEYS;
    if (mine) listen(ch - '1');
    return mine;
}
static void enter(void) { s.mem = malloc(lap_film_bytes(STEPS, 240)); listen(1); }
static void leave(void) { lap_listen_off(&R); }

LAP_APP(.id = "@ID@", .name = "@NAME@", .sub = "@SUB@", .version = "0.1", .author = "@AUTHOR@", .color = LAP_GREEN,
        .flags = LAP_CAP_RADIO_RX, .icon_art = { "  ( () )  ", "    ||    ", "    []    ", "  ______  ", "          ", "@ART@" },
        .enter = enter, .draw = draw, .key = key, .touch = touch, .leave = leave);
