/* LAKE TV's screen logic (components/apps/tui/screens/ext/scr_tv_logic.h):
 * OPTIONS survives the trip through the two saved words, the numbers a
 * viewer sees follow the lineup, and the GUIDE grid narrows for short
 * programmes and no further than five minutes. */

#include "ls_test.h"

#include "scr_tv_logic.h"
#include "tv_air.h"

#include <string.h>

static tv_lab_channel_t ch(uint8_t number, tv_lab_kind_t kind, uint32_t length_s)
{
    tv_lab_channel_t c;
    memset(&c, 0, sizeof(c));
    c.number = number;
    c.kind = kind;
    c.now_length_s = length_s;
    return c;
}

static bool same(const tv_ui_opts_t *x, const tv_ui_opts_t *y)
{
    return x->lower == y->lower && x->osd == y->osd && x->span == y->span && x->start_on == y->start_on &&
           x->conceal == y->conceal && x->page_timer == y->page_timer && x->surf == y->surf &&
           x->mode == y->mode && x->last_ch == y->last_ch && x->band == y->band &&
           x->other_band == y->other_band && x->parity == y->parity && x->half == y->half &&
           x->mute == y->mute && x->keep_sound == y->keep_sound && x->volume == y->volume &&
           x->jitter == y->jitter && x->lockx == y->lockx && x->hidden == y->hidden &&
           x->start_page == y->start_page && x->freq == y->freq;
}

LS_CASE(nothing_saved_reads_as_the_defaults)
{
    tv_ui_opts_t o, d;
    tv_ui_opts_defaults(&d);
    LS_CHECK(!tv_ui_opts_unpack(&o, false, 0xFFFFFFFFu, 0xFFFFFFFFu, 123));
    LS_CHECK(same(&o, &d));
    /* Words that were never written by save (bit 31 clear) are not trusted. */
    LS_CHECK(!tv_ui_opts_unpack(&o, true, 0x7FFFFFFFu, 0xFFFFFFFFu, 123));
    LS_CHECK(same(&o, &d));
    LS_EQ_INT(d.volume, 60);
    LS_EQ_INT(d.start_page, 100);
    LS_CHECK(d.parity && d.other_band && !d.mute);
}

LS_CASE(defaults_round_trip)
{
    tv_ui_opts_t d, back;
    uint32_t a, b, f;
    tv_ui_opts_defaults(&d);
    tv_ui_opts_pack(&d, &a, &b, &f);
    LS_CHECK(a >> 31);
    LS_CHECK(tv_ui_opts_unpack(&back, true, a, b, f));
    LS_CHECK(same(&d, &back));
}

LS_CASE(every_field_at_its_limits_round_trips)
{
    tv_ui_opts_t o, back;
    uint32_t a, b, f;
    memset(&o, 0, sizeof(o));
    o.lower = 2; o.osd = 3; o.span = 2; o.start_on = 2; o.conceal = 2; o.page_timer = 3; o.surf = 2;
    o.mode = TV_UI_TEXT; o.last_ch = 127; o.band = 1; o.other_band = true; o.parity = true; o.half = true;
    o.mute = true; o.keep_sound = true; o.volume = 100; o.jitter = 10; o.lockx = 23; o.hidden = 0xA5;
    o.start_page = 199; o.freq = 2478000000u;
    tv_ui_opts_pack(&o, &a, &b, &f);
    LS_CHECK(tv_ui_opts_unpack(&back, true, a, b, f));
    LS_CHECK(same(&o, &back));

    memset(&o, 0, sizeof(o));          /* and every field at its low end */
    o.start_page = 100;
    tv_ui_opts_pack(&o, &a, &b, &f);
    LS_CHECK(tv_ui_opts_unpack(&back, true, a, b, f));
    LS_CHECK(same(&o, &back));
}

LS_CASE(each_field_has_its_own_bits)
{
    /* One field set at a time: nothing else changes on the way back. */
    for (int k = 0; k < 12; k++) {
        tv_ui_opts_t o, back;
        uint32_t a, b, f;
        tv_ui_opts_defaults(&o);
        switch (k) {
        case 0: o.lower = 1; break;
        case 1: o.osd = 3; break;
        case 2: o.span = 2; break;
        case 3: o.start_on = 1; break;
        case 4: o.band = 1; break;
        case 5: o.conceal = 2; break;
        case 6: o.page_timer = 2; break;
        case 7: o.mode = TV_UI_RADIO; break;
        case 8: o.last_ch = 9; break;
        case 9: o.jitter = 7; break;
        case 10: o.lockx = 17; break;
        case 11: o.hidden = 0x80; break;
        }
        tv_ui_opts_pack(&o, &a, &b, &f);
        LS_CHECK_MSG(tv_ui_opts_unpack(&back, true, a, b, f) && same(&o, &back), "field %d", k);
    }
}

LS_CASE(out_of_range_words_come_back_in_range)
{
    tv_ui_opts_t o;
    /* lower 3, span 3, start_on 3, conceal 3, surf 3, mode 3, then saved */
    const uint32_t a = 3u | 3u << 4 | 3u << 6 | 3u << 11 | 3u << 15 | 3u << 17 | 1u << 31;
    /* volume 127, jitter 15, lockx 31, start page 100 + 127 */
    const uint32_t b = 127u | 15u << 7 | 31u << 11 | 127u << 16;
    LS_CHECK(tv_ui_opts_unpack(&o, true, a, b, 0));
    LS_EQ_INT(o.lower, 0);
    LS_EQ_INT(o.span, 0);
    LS_EQ_INT(o.start_on, 0);
    LS_EQ_INT(o.conceal, 0);
    LS_EQ_INT(o.surf, 1);
    LS_EQ_INT(o.mode, TV_UI_TV);
    LS_EQ_INT(o.volume, 60);
    LS_EQ_INT(o.jitter, 3);
    LS_EQ_INT(o.lockx, 6);
    LS_EQ_INT(o.start_page, 100);
}

LS_CASE(tv_numbers_are_the_stations_radio_counts_from_one)
{
    /* The lssim lineup: video 2..7, radio 8 and 9, LAKETEXT on 10, with
       a radio entry placed among the video ones as a station may send it. */
    const tv_lab_channel_t line[] = {
        ch(2, TV_KIND_VIDEO, 24), ch(3, TV_KIND_VIDEO, 60), ch(8, TV_KIND_RADIO, 1200),
        ch(4, TV_KIND_VIDEO, 0), ch(9, TV_KIND_RADIO, 600), ch(10, TV_KIND_TEXT, 0),
    };
    const int n = (int)(sizeof(line) / sizeof(line[0]));
    LS_EQ_INT(tv_ui_shown_number(line, n, 0), 2);
    LS_EQ_INT(tv_ui_shown_number(line, n, 1), 3);
    LS_EQ_INT(tv_ui_shown_number(line, n, 3), 4);
    LS_EQ_INT(tv_ui_shown_number(line, n, 2), 1);     /* first radio entry */
    LS_EQ_INT(tv_ui_shown_number(line, n, 4), 2);     /* second */
    LS_EQ_INT(tv_ui_shown_number(line, n, 5), 10);    /* TEXT keeps the station's */
    LS_EQ_INT(tv_ui_shown_number(line, n, -1), 0);
    LS_EQ_INT(tv_ui_shown_number(line, n, n), 0);
    LS_EQ_INT(tv_ui_shown_number(line, 0, 0), 0);     /* nothing heard yet */

    int idx[TV_LAB_MAX_CHANNELS];
    LS_EQ_INT(tv_ui_of_kind(line, n, TV_KIND_VIDEO, idx), 3);
    LS_EQ_INT(idx[0], 0); LS_EQ_INT(idx[1], 1); LS_EQ_INT(idx[2], 3);
    LS_EQ_INT(tv_ui_of_kind(line, n, TV_KIND_RADIO, idx), 2);
    LS_EQ_INT(idx[0], 2); LS_EQ_INT(idx[1], 4);
    LS_EQ_INT(tv_ui_of_kind(line, n, TV_KIND_TEXT, idx), 1);
    LS_EQ_INT(idx[0], 5);
}

LS_CASE(guide_span_is_an_hour_unless_programmes_are_short)
{
    const int gw = tv_ui_guide_grid_w(60);
    LS_EQ_INT(tv_ui_guide_name_w(60), 12);
    LS_EQ_INT(tv_ui_guide_name_w(40), 10);
    LS_EQ_INT(gw, 60 - 17);
    LS_EQ_INT(tv_ui_guide_grid_w(40), 40 - 15);

    tv_lab_channel_t line[3];
    int idx[3] = { 0, 1, 2 };
    /* Nothing with a length (files that loop for good): an hour. */
    line[0] = ch(2, TV_KIND_VIDEO, 0);
    line[1] = ch(3, TV_KIND_VIDEO, 0);
    LS_EQ_INT(tv_ui_guide_span(line, idx, 2, gw), 3600);
    LS_EQ_INT(tv_ui_guide_span(line, idx, 0, gw), 3600);
    /* Long programmes: an hour still gives them ten columns. */
    line[0] = ch(2, TV_KIND_VIDEO, 1800);
    line[1] = ch(3, TV_KIND_VIDEO, 3600);
    LS_EQ_INT(tv_ui_guide_span(line, idx, 2, gw), 3600);
    /* The shortest one decides: 600 s gets 10 columns at 30 minutes
       (600 * 43 / 1800 = 14) but not at an hour (7). */
    line[2] = ch(4, TV_KIND_VIDEO, 600);
    LS_EQ_INT(tv_ui_guide_span(line, idx, 3, gw), 1800);
    /* The lssim lineup's 24 s clip: five minutes is as narrow as it goes. */
    line[2] = ch(4, TV_KIND_VIDEO, 24);
    LS_EQ_INT(tv_ui_guide_span(line, idx, 3, gw), 300);
    /* Ten columns exactly is enough: 70 s at 300 s over 43 columns is 10. */
    line[2] = ch(4, TV_KIND_VIDEO, 70);
    LS_EQ_INT(tv_ui_guide_span(line, idx, 3, gw), 300);
    line[2] = ch(4, TV_KIND_VIDEO, 140);              /* 140 * 43 / 600 = 10 */
    LS_EQ_INT(tv_ui_guide_span(line, idx, 3, gw), 600);
    /* Only the entries named in idx count. */
    LS_EQ_INT(tv_ui_guide_span(line, idx, 2, gw), 3600);
}

LS_CASE(the_graph_is_what_arrived_and_when)
{
    static tv_rate_t g;
    memset(&g, 0, sizeof(g));
#define AT(mine, other, guide, repair) ((const uint32_t[TV_RATE_LANES]){ mine, other, guide, repair })
    /* The first look only learns the totals: no spike from hours of packets. */
    LS_CHECK(!tv_rate_add(&g, AT(1000000, 9000, 50, 70), 500, 90, 5000));
    LS_EQ_INT(g.n, 0);
    LS_CHECK(!tv_rate_add(&g, AT(1000100, 9000, 50, 70), 500, 90, 5100));     /* too soon */
    LS_CHECK(tv_rate_add(&g, AT(1000215, 9040, 54, 80), 503, 91, 5250));
    LS_EQ_INT(g.n, 1);
    LS_EQ_INT(g.kbps[TV_RATE_MINE][0], 215 * 192 * 8 / 250);
    LS_EQ_INT(g.kbps[TV_RATE_OTHER][0], 40 * 192 * 8 / 250);
    LS_EQ_INT(g.kbps[TV_RATE_GUIDE][0], 4 * 192 * 8 / 250);
    LS_EQ_INT(g.kbps[TV_RATE_REPAIR][0], 10 * 192 * 8 / 250);
    LS_EQ_INT(g.lost[0], 3);
    LS_EQ_INT(g.mended[0], 1);
    /* A sheet was open for a second: four samples of the true average. */
    LS_CHECK(tv_rate_add(&g, AT(1001075, 9040, 54, 80), 505, 91, 6250));
    LS_EQ_INT(g.n, 5);
    for (int i = 0; i < 4; i++) LS_EQ_INT(g.kbps[TV_RATE_MINE][i], 860 * 192 * 8 / 1000);
    LS_EQ_INT(tv_rate_sum(g.lost, 4), 2);
    LS_EQ_INT(g.lost[4], 3);
    LS_EQ_INT(tv_rate_now(&g, TV_RATE_MINE), 860 * 192 * 8 / 1000);
    LS_EQ_INT(tv_rate_all(&g), 860 * 192 * 8 / 1000);
    /* Nothing arrives: the line falls to nothing. */
    LS_CHECK(tv_rate_add(&g, AT(1001075, 9040, 54, 80), 505, 91, 6250 + 30000));
    LS_EQ_INT(g.n, TV_RATE_N);
    LS_EQ_INT(tv_rate_all(&g), 0);
    unsigned lo, hi;
    tv_rate_span(&g, TV_RATE_MINE, 90, &lo, &hi);
    LS_EQ_INT(lo, 0);
    LS_EQ_INT(hi, 16);
    /* A new channel starts its count again. */
    LS_CHECK(tv_rate_add(&g, AT(12, 0, 0, 0), 0, 0, 36500));
    LS_EQ_INT(g.kbps[TV_RATE_MINE][0], 0);
}

LS_CASE(a_steady_line_is_scaled_to_its_swings)
{
    static tv_rate_t g;
    memset(&g, 0, sizeof(g));
    unsigned lo, hi;
    g.n = 40;
    for (int i = 0; i < 40; i++) g.kbps[TV_RATE_OTHER][i] = (uint16_t)(800 + (i % 5) * 20);
    tv_rate_span(&g, TV_RATE_OTHER, 40, &lo, &hi);
    LS_EQ_INT(lo, 744);
    LS_EQ_INT(hi, 880);
    /* One that comes down to nothing keeps its true height. */
    g.kbps[TV_RATE_OTHER][7] = 0;
    tv_rate_span(&g, TV_RATE_OTHER, 40, &lo, &hi);
    LS_EQ_INT(lo, 0);
}

LS_CASE(a_weak_signal_is_said_once_it_lasts)
{
    tv_weak_t w = { 0 };
    LS_CHECK(!tv_weak_step(&w, true, 400, 1000));
    LS_CHECK(!tv_weak_step(&w, true, 400, 2500));
    LS_CHECK(!tv_weak_step(&w, true, 10, 2600));      /* a gap, not a weak signal */
    LS_CHECK(!tv_weak_step(&w, true, 400, 2700));
    LS_CHECK(!tv_weak_step(&w, true, 400, 4600));
    LS_CHECK(tv_weak_step(&w, true, 400, 4700));
    LS_EQ_INT(w.since_ms, 4700);
    LS_CHECK(tv_weak_step(&w, true, 40, 9000));       /* between the two marks it stays */
    LS_CHECK(tv_weak_step(&w, true, 20, 9100));
    LS_CHECK(!tv_weak_step(&w, true, 20, 11100));
    LS_CHECK(!tv_weak_step(&w, true, 60, 12000));
    LS_CHECK(tv_weak_step(&w, true, 60, 14000));
    LS_CHECK(!tv_weak_step(&w, false, 60, 14100));    /* no station is said elsewhere */
}

LS_CASE(loss_marks_grow_slower_than_the_loss)
{
    LS_EQ_INT(tv_rate_mark(0), 0);
    LS_EQ_INT(tv_rate_mark(1), 1);
    LS_EQ_INT(tv_rate_mark(3), 2);
    LS_EQ_INT(tv_rate_mark(9), 3);
    LS_EQ_INT(tv_rate_mark(255), 4);
}

/* AIM on the board's own radio: a look twice a second while nobody sends, and
   none that holds a level read while the station was on. */
LS_CASE(quiet_channel_gives_two_looks_a_second)
{
    tv_air_look_t l = { 0 };
    tv_lab_air_t a = { 0 };
    const int64_t heard = 5000000;
    int64_t t = heard;
    for (; t < heard + 1000000; t += 41000) LS_CHECK(!tv_air_read(&l, &a, t, heard, -192, 7));
    LS_EQ_INT((int)a.serial, 0);
    int k = 0;
    for (; t < heard + 5000000; t += 41000, k++) tv_air_read(&l, &a, t, heard, k % 5 ? -192 : -150, 7);
    LS_CHECK((int)a.serial >= 7 && (int)a.serial <= 8);
    LS_EQ_INT(a.lo_dbm, -96);
    LS_EQ_INT(a.hi_dbm, -75);
    LS_CHECK(a.mean_dbm >= -93 && a.mean_dbm <= -90);
    LS_EQ_INT((int)a.broken, 7);
}

LS_CASE(a_returning_station_ends_the_look)
{
    tv_air_look_t l = { 0 };
    tv_lab_air_t a = { 0 };
    int64_t t = 2000000, heard = 0;
    for (int i = 0; i < 11; i++, t += 41000) tv_air_read(&l, &a, t, heard, -190, 0);
    LS_EQ_INT((int)a.serial, 0);
    tv_air_read(&l, &a, t, heard, -80, 0);      /* read while the first packet was on the air */
    heard = t + 500;
    tv_air_drop(&l);
    t += 41000;
    LS_CHECK(!tv_air_read(&l, &a, t, heard, -80, 0));
    LS_EQ_INT((int)a.serial, 0);
    /* Gone again: a second of silence first, then looks without the old read. */
    for (t = heard + 1000000; t < heard + 1700000; t += 41000) tv_air_read(&l, &a, t, heard, -190, 0);
    LS_EQ_INT((int)a.serial, 1);
    LS_EQ_INT(a.hi_dbm, -95);
}

/* A receiver that has to be rebuilt every third of a second still gets there. */
LS_CASE(looks_survive_the_retunes_of_a_lost_station)
{
    tv_air_look_t l = { 0 };
    tv_lab_air_t a = { 0 };
    int64_t t = 1000000;
    for (int i = 0; i < 40; i++, t += i % 7 ? 41000 : 150000) tv_air_read(&l, &a, t, 0, -190, 0);
    LS_CHECK((int)a.serial >= 3);
}
