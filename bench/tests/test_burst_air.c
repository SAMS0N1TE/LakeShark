/* BURST's transmissions (app-sdk/apps/burst/air.c with lap_due): made-up I/Q
   goes in, senders with their frequency, shape and period come out. */
#include "ls_test.h"
#include "scope.h"
#include "air.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 250000
static scope_t S;
static air_t A;
static int64_t at;              /* the next sample */
static float noise_amp = 40;    /* a side, of 32768 */
static float tab[65536];
static uint32_t seed = 1;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void tell(int64_t t, float db, const float *turn, bool before, const burst_det_t *d, const burst_t *b) { air_reading(&A, t, db, turn, before, d, b); }

static void begin(uint32_t join_us)
{
    if (tab[0] == 0) for (int i = 0; i < 65536; i++)
        tab[i] = (float)(sqrt(-2 * log((rnd() % 1000000 + 1) / 1000001.0)) * cos(6.283185307 * (rnd() % 1000000) / 1e6));
    scope_start(&S, 433920000u, RATE, 250000u, 10);
    S.tell = tell;
    air_start(&A, &S.lvl, join_us);
    at = 0;
}
/* us of air, with a carrier hz beside the centre at amp, 0 for none; dc is the receiver's own line */
static float dc = 0;
static void air(double us, double hz, double amp)
{
    static int16_t iq[4096];
    static double turn;
    for (int64_t left = (int64_t)(us * RATE / 1e6 + .5); left > 0; ) {
        const int n = left > 2048 ? 2048 : (int)left;
        for (int i = 0; i < n; i++) {
            iq[2*i] = (int16_t)lrint(amp * cos(turn) + dc + noise_amp * tab[rnd() & 65535]);
            iq[2*i+1] = (int16_t)lrint(amp * sin(turn) + noise_amp * tab[rnd() & 65535]);
            turn += 6.283185307 * hz / RATE;
        }
        turn = fmod(turn, 6.283185307);
        scope_feed(&S, iq, n, (uint64_t)at, false);
        at += n;
        left -= n;
    }
}
static double now(void) { return (double)at / RATE; }
/* quiet until t seconds; what is longer than 0.6 s is jumped over */
static void until(double t)
{
    if (t - now() > .6) { air(3e5, 0, 0); at = (int64_t)((t - .25) * RATE); }
    if (t > now()) air((t - now()) * 1e6, 0, 0);
}
/* three frames of twelve bits, each a pulse of 0.5 ms and a gap of 0.5 or 1 ms */
static void sensor(unsigned code, double hz, double amp)
{
    for (int f = 0; f < 3; f++) {
        for (int b = 11; b >= 0; b--) { air(500, hz, amp); air(code >> b & 1 ? 1000 : 500, 0, 0); }
        if (f < 2) air(20000, 0, 0);
    }
}
static int with_period(double s, double tol)
{
    for (int i = 0; i < LAP_DUE_SENDERS; i++)
        if (A.due.s[i].id && A.due.s[i].period_us && fabs(A.due.s[i].period_us * 1e-6 - s) < tol) return i;
    return -1;
}

LS_CASE(two_sensors_are_told_apart_with_their_frequency_shape_and_period)
{
    begin(150000);
    double ta = 2, tb = 9;
    int sent = 0;
    while (ta < 900 || tb < 900) {
        if (ta < tb) { if ((int)(ta / 31) != 7) { until(ta); sensor(0x5A3, 12000, 1500); sent++; } ta += 31; }
        else { until(tb); sensor(0xC96, -20000, 900); sent++; tb += 43.7; }
    }
    until(now() + .5);
    LS_EQ_INT(A.count, sent);
    const int a = with_period(31, .01), b = with_period(43.7, .01);
    LS_CHECK(a >= 0 && b >= 0 && a != b);
    printf("  A %.4f s %.0f Hz %.1f ms, %u heard %u missed; B %.4f s %.0f Hz %.1f ms\n", A.due.s[a].period_us / 1e6, A.due.s[a].hz, A.due.s[a].len_us / 1e3,
           (unsigned)A.due.s[a].count, (unsigned)A.due.s[a].missed, A.due.s[b].period_us / 1e6, A.due.s[b].hz, A.due.s[b].len_us / 1e3);
    LS_NEAR(A.due.s[a].hz, 12000, 300);
    LS_NEAR(A.due.s[b].hz, -20000, 300);
    LS_EQ_INT(A.due.s[a].missed, 1);
    LS_CHECK(air_shape(&A, a, 0) && air_shape(&A, a, 5));
    /* it begins and ends with the message, no quiet before or after it */
    const uint8_t *v = air_shape(&A, a, 0)->v;
    int first = 0, last = AIR_WIDE - 1;
    while (first < last && v[first] < 20) first++;
    while (last > first && v[last] < 20) last--;
    LS_CHECK(first <= 1 && last >= AIR_WIDE - 3);
    const float same = air_alike(air_shape(&A, a, 0), air_shape(&A, a, 1)), other = air_alike(air_shape(&A, a, 0), air_shape(&A, b, 0));
    printf("  shapes: same %.2f, other %.2f\n", same, other);
    LS_CHECK(same > .97f && other < same - .05f);
}

LS_CASE(two_messages_between_each_other_stay_two)
{
    begin(150000);
    air(3e5, 0, 0);
    for (int i = 0; i < 12; i++) {
        /* a packet of the second lies in the pauses of the first */
        for (int f = 0; f < 3; f++) { for (int b = 0; b < 10; b++) { air(500, 12000, 1500); air(500, 0, 0); } air(8000, 0, 0); air(5000, -35000, 1100); air(8000, 0, 0); }
        air(4e5 + rnd() % 1500000, 0, 0);
    }
    int kinds = 0;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) if (A.due.s[i].id) {
        kinds++;
        printf("  %.0f Hz, %.1f pulses, %.1f ms, %u times\n", A.due.s[i].hz, A.due.s[i].pulses, A.due.s[i].len_us / 1e3, (unsigned)A.due.s[i].count);
    }
    LS_EQ_INT(A.count, 24);
    LS_EQ_INT(kinds, 2);
}

LS_CASE(a_sender_that_stops_is_said_once_and_its_return_as_well)
{
    begin(150000);
    double t = 1;
    for (int i = 0; i < 12; i++, t += 20) { until(t); sensor(0x5A3, 5000, 1500); air_watch(&A); }
    LS_EQ_INT(A.nnews, 0);
    for (int i = 0; i < 40; i++, t += 20) { until(t); air_watch(&A); }
    LS_EQ_INT(A.nnews, 1);
    LS_EQ_INT(A.news[0].kind, AIR_GONE);
    printf("  said after %d misses\n", A.news[0].missed);
    for (int i = 0; i < 3; i++, t += 20) { until(t); sensor(0x5A3, 5000, 1500); air_watch(&A); }
    LS_EQ_INT(A.nnews, 2);
    LS_EQ_INT(A.news[1].kind, AIR_BACK);
    /* away again, and back with its batteries changed: other times, the same place */
    const int who = A.news[1].sender;
    for (int i = 0; i < 30; i++, t += 20) { until(t); air_watch(&A); }
    LS_EQ_INT(A.news[A.nnews-1].kind, AIR_GONE);
    t += 8;
    for (int i = 0; i < 6; i++, t += 20) { until(t); sensor(0x5A3, 5000, 1500); air_watch(&A); }
    LS_EQ_INT(A.news[A.nnews-1].kind, AIR_BACK);
    LS_EQ_INT(A.news[A.nnews-1].sender, who);
    int places = 0;
    for (int i = 0; i < LAP_DUE_SENDERS; i++) places += A.due.s[i].id != 0;
    LS_EQ_INT(places, 1);
}

LS_CASE(a_train_without_an_end_is_its_pulses_and_a_held_key_is_one_message)
{
    begin(150000);
    air(3e5, 0, 0);
    for (int i = 0; i < 200; i++) { air(2000, 8000, 1500); air(31300, 0, 0); }
    air(5e5, 0, 0);
    const int i = with_period(.0333, .0002);
    LS_CHECK(i >= 0);
    printf("  train: every %u us, %u heard, %.0f Hz\n", (unsigned)A.due.s[i].period_us, (unsigned)A.due.s[i].count, A.due.s[i].hz);
    LS_NEAR(A.due.s[i].hz, 8000, 400);
    LS_CHECK(A.due.s[i].count >= 190);
    begin(150000);
    air(3e5, 0, 0);
    for (int f = 0; f < 80; f++) { for (int b = 0; b < 24; b++) { air(400, -7000, 1500); air(800, 0, 0); } air(10000, 0, 0); }
    air(5e5, 0, 0);
    LS_EQ_INT(A.count, 1);
    LS_NEAR(A.last_len_us / 1e6, 80 * (24 * .0012 + .01), .05);
}

LS_CASE(the_frequency_is_right_in_noise_and_beside_a_zero_line)
{
    static const double DB[] = { 30, 20, 14, 11 };
    dc = 120;                   /* the line in the middle that many receivers have, 9 dB over the noise */
    for (int k = 0; k < 4; k++) {
        begin(150000);
        air(3e5, 0, 0);
        double worst = 0, sum = 0;
        int n = 0;
        const double floor = noise_amp * noise_amp * 2 + dc * dc, amp = sqrt(floor * pow(10, DB[k] / 10));
        for (int i = 0; i < 40; i++) {
            const double hz = -60000 + 3000. * i;
            const unsigned had = A.count;
            sensor(0x5A3, hz, amp);
            air(4e5, 0, 0);
            if (A.count != had + 1) continue;
            const lap_due_sender_t *s = &A.due.s[A.last];
            if (s->count > 1) continue;         /* an average over several */
            const double e = fabs(s->hz - hz);
            if (e > worst) worst = e;
            sum += e; n++;
        }
        printf("  %2.0f dB over the floor: %d of 40 measured alone, off by %.0f Hz on average, %.0f at most\n", DB[k], n, n ? sum / n : 0, worst);
        LS_CHECK(n >= 10);
        LS_CHECK(worst < (DB[k] >= 14 ? 1500 : 4000));
    }
    dc = 0;
}

LS_CASE(noise_alone_gives_no_sender_with_a_period)
{
    begin(150000);
    air(20e6, 0, 0);
    printf("  20 s of noise: %u transmissions\n", (unsigned)A.count);
    LS_CHECK(A.count <= 2);
    LS_EQ_INT(with_period(0, 1e9), -1);
}
