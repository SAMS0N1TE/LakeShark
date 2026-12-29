/* lap_pack, lap_glide and lap_meet: boards that talk through a made-up network that delays, loses and
   doubles packets, one that leaves, a host that vanishes, and rubbish on the air. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lap_glide.h"
#include "lap_meet.h"
#include "lap_pack.h"

static uint32_t seed = 7;
static uint32_t rnd(void) { seed = seed * 1664525 + 1013904223; return seed >> 8; }
static float unit(void) { return (float)(rnd() & 0xFFFF) / 65535; }
static float len(l3_vec a) { return sqrtf(l3_dot(a, a)); }

/* ---- the network ---- */
typedef struct { uint32_t due; int from, to; int n; uint8_t b[LAP_MEET_PACKET]; } wire_t;
static wire_t wire[4000];
static int nwire, loss, slowest, fastest, dead_mask;
static uint32_t now;
typedef struct { lap_meet_t m; lap_glide_t g[LAP_MEET_MOST]; bool got[LAP_MEET_MOST]; int place; uint32_t opened, skew, wire_bytes; int board; } board_t;
static board_t bd[9];
static uint32_t here(const board_t *b) { return now + b->skew; }      /* every board counts its own milliseconds */

static bool send(void *ctx, const lap_meet_addr *to, const void *d, size_t n) {
    board_t *b = ctx;
    assert(n <= LAP_MEET_PACKET);
    b->wire_bytes += (uint32_t)n + 28;
    for (int i = 0; i < 9; i++) {
        if (i == b->board || (to && to->port != 100 + i)) continue;
        if ((dead_mask >> i & 1) || (dead_mask >> b->board & 1) || (int)(rnd() % 100) < loss) continue;
        for (int twice = 0; twice < (rnd() % 50 ? 1 : 2) && nwire < 4000; twice++) {
            wire_t *w = &wire[nwire++];
            *w = (wire_t){.due = now + (uint32_t)fastest + rnd() % (uint32_t)(slowest - fastest + 1), .from = b->board, .to = i, .n = (int)n};
            memcpy(w->b, d, n);
        }
    }
    return true;
}
static void deliver(void) {
    for (int i = 0; i < nwire; i++)
        if ((int32_t)(now - wire[i].due) >= 0) {
            const wire_t w = wire[i];
            wire[i--] = wire[--nwire];
            lap_meet_addr a = {"10.0.0.1", (uint16_t)(100 + w.from)};
            if (!(dead_mask >> w.to & 1)) lap_meet_heard(&bd[w.to].m, &a, w.b, (size_t)w.n, here(&bd[w.to]));
        }
}

/* ---- the app: a ship (kind 3, 22 bytes) and something opened by the host (kind 4) ---- */
static l3_vec track(int who, float t, l3_vec *v, l3_quat *q) {          /* a ship in a dogfight: turns of 20 degrees a second at 60 units */
    const float w = .35f, r = 170, a = t * w + (float)who;
    *v = l3v(-sinf(a) * r * w, cosf(t * .5f) * 20, cosf(a) * r * w);
    *q = l3_quat_euler(-a * 57.29578f, 0, 20 * sinf(t));
    return l3v(4000 + cosf(a) * r, sinf(t * .5f) * 40, 200.f * (float)who + sinf(a) * r);
}
static bool check(void *ctx, int kind, const uint8_t *rec) { (void)ctx; return kind == 3 ? rec[2] < 250 : rec[2] <= 1; }
static void got(void *ctx, int slot, int kind, const uint8_t *rec, uint32_t when) {
    board_t *b = ctx;
    if (kind == 4) { b->place |= rec[2]; return; }
    lap_pack_t p;
    lap_pack_read(&p, rec + 3, 19);
    lap_glide_seen s = {.t = when};
    s.p.x = lap_pack_get_real(&p, -32768, 32768, 20); s.p.y = lap_pack_get_real(&p, -32768, 32768, 20); s.p.z = lap_pack_get_real(&p, -32768, 32768, 20);
    s.q = lap_pack_get_turn(&p);
    s.v = lap_pack_get_vec(&p);
    assert(!p.bad);
    if (!b->got[slot]) { lap_glide_begin(&b->g[slot], true, 400); b->got[slot] = true; }
    lap_glide_add(&b->g[slot], &s, lap_meet_clock(&b->m, here(b)));
}
static void fly(board_t *b, float t) {
    uint8_t rec[22];
    memset(rec, 0, sizeof rec);
    l3_vec v; l3_quat q;
    const l3_vec at = track(b->board, t, &v, &q);
    lap_pack_t p;
    lap_pack_open(&p, rec + 3, 19);
    lap_pack_put_real(&p, at.x, -32768, 32768, 20); lap_pack_put_real(&p, at.y, -32768, 32768, 20); lap_pack_put_real(&p, at.z, -32768, 32768, 20);
    lap_pack_put_turn(&p, q);
    lap_pack_put_vec(&p, v);
    assert(!p.bad);
    lap_meet_say(&b->m, 3, rec, here(b));
}
static void start(int i, bool host, const char *code) {
    const lap_meet_rules r = {.size = {[3] = 22, [4] = 3}, .everyone = 1 << 4, .check = check, .got = got, .send = send, .ctx = &bd[i]};
    uint8_t card[LAP_MEET_CARD] = {(uint8_t)('A' + i)};
    memset(&bd[i], 0, sizeof bd[i]);
    bd[i].board = i;
    bd[i].skew = 1000003u * (uint32_t)i;
    lap_meet_begin(&bd[i].m, &r, 5000 + (uint32_t)i, card);
    assert(lap_meet_open(&bd[i].m, code, host, here(&bd[i])));
}
static float worst, sum, jerk;
static int seen_n, tally[2000];     /* errors in tenths */
static void run(uint32_t ms, int boards, bool measure) {
    static l3_vec before[9][9], beforev[9][9];
    static bool had[9][9];
    if (!measure) memset(had, 0, sizeof had);
    for (const uint32_t end = now + ms; now < end; now += 50) {
        deliver();
        for (int i = 0; i < boards; i++) {
            if (dead_mask >> i & 1) continue;
            fly(&bd[i], now * .001f);
            lap_meet_update(&bd[i].m, here(&bd[i]));
        }
        for (int i = 0; i < boards && measure; i++)
            for (int j = 0; j < boards; j++) {
                const int s = bd[j].m.me;
                lap_glide_seen o;
                if (i == j || s < 0 || !bd[i].got[s] || !lap_glide_at(&bd[i].g[s], lap_meet_clock(&bd[i].m, here(&bd[i])), &o)) continue;
                l3_vec v; l3_quat q;
                const float e = len(l3_sub(o.p, track(j, now * .001f, &v, &q)));
                worst = fmaxf(worst, e); sum += e; seen_n++; tally[e < 199 ? (int)(e * 10) : 1999]++;
                const l3_vec step = l3_sub(o.p, before[i][j]);
                if (had[i][j]) jerk = fmaxf(jerk, len(l3_sub(step, beforev[i][j])));
                beforev[i][j] = had[i][j] ? step : l3_scale(v, .05f);
                before[i][j] = o.p;
                had[i][j] = true;
            }
    }
}
static int in(int boards) { int n = 0; for (int i = 0; i < boards; i++) n += bd[i].m.state == LAP_MEET_IN; return n; }

static void packing(void) {
    uint8_t b[40];
    float turn = 0, near = 0, far = 0;
    for (int i = 0; i < 20000; i++) {
        lap_pack_t p;
        l3_quat q = l3_quat_euler(unit() * 720 - 360, unit() * 180 - 90, unit() * 720 - 360);
        const l3_vec v = l3_scale(l3v(unit() - .5f, unit() - .5f, unit() - .5f), powf(2, unit() * 13));
        lap_pack_open(&p, b, 8);
        lap_pack_put_turn(&p, q); lap_pack_put_vec(&p, v); lap_pack_put(&p, 1, 1);
        assert(!p.bad); lap_pack_put(&p, 1, 1); assert(p.bad);
        lap_pack_read(&p, b, 8);
        const l3_quat r = lap_pack_get_turn(&p);
        const l3_vec w = lap_pack_get_vec(&p);
        assert(lap_pack_get(&p, 1) == 1 && !p.bad);
        const float dot = fabsf(q.x * r.x + q.y * r.y + q.z * r.z + q.w * r.w);
        turn = fmaxf(turn, 2 * acosf(fminf(1, dot)) * 57.3f);
        const float e = len(l3_sub(v, w)), l = len(v);
        if (l < 10) near = fmaxf(near, e); else far = fmaxf(far, e / l);
    }
    printf("  a turn is off by %.2f degrees at most, a short vector by %.3f, a long one by %.2f %%\n", (double)turn, (double)near, (double)far * 100);
    assert(turn < .35f && near < .06f && far < .01f);
    lap_pack_t p;
    lap_pack_open(&p, b, 40);
    lap_pack_put_real(&p, NAN, -5, 5, 12); lap_pack_put_real(&p, 1e30f, -5, 5, 12); lap_pack_put_turn(&p, (l3_quat){NAN, 0, 0, 0});
    lap_pack_put_vec(&p, l3v(INFINITY, 0, 0)); lap_pack_put_angle(&p, -90, 8); lap_pack_put_angle(&p, NAN, 8);
    assert(!p.bad);
    lap_pack_read(&p, b, 40);
    assert(lap_pack_get_real(&p, -5, 5, 12) == -5 && lap_pack_get_real(&p, -5, 5, 12) == 5 && lap_pack_get_turn(&p).w > .99f);
    assert(len(lap_pack_get_vec(&p)) == 0 && lap_pack_get_angle(&p, 8) == 270 && lap_pack_get_angle(&p, 8) == 0);
    lap_pack_open(&p, b, 3);
    lap_pack_put_vec(&p, l3v(1, 2, 3));
    assert(p.bad && !p.at && !b[0] && !b[1] && !b[2]);
    lap_pack_read(&p, b, 3);
    assert(lap_pack_get_turn(&p).w == 1 && p.bad && !p.at);
    lap_pack_open(&p, b, -1);
    assert(p.bad);
    lap_pack_open(&p, b, 4);
    lap_pack_put_angle(&p, 180, 32);
    lap_pack_read(&p, b, 4);
    assert(lap_pack_get_angle(&p, 32) == 180 && !p.bad);
    lap_pack_open(&p, b, 4);
    lap_pack_put_real(&p, 1, 0, 2, 32);
    assert(p.bad && !p.at);
    lap_meet_t m;
    const lap_meet_rules rules = {.size = {[3] = 1, [4] = 33, [5] = 32}};
    lap_meet_begin(&m, &rules, 1, (uint8_t[LAP_MEET_CARD]){0});
    assert(!m.r.size[3] && !m.r.size[4] && m.r.size[5] == 32);
    puts("PASS packed small and back");
}
static void group(int boards, int lo, int hi, int lost, float most) {
    nwire = dead_mask = 0; fastest = lo; slowest = hi; loss = lost;
    start(0, true, "BCDFG");
    for (int i = 1; i < boards; i++) start(i, false, "BCDFG");
    run(6000, boards, false);
    if (in(boards) != boards - 1) for (int i = 0; i < boards; i++) printf("  %d state %d me %d\n", i, bd[i].m.state, bd[i].m.me);
    assert(in(boards) == boards - 1 && lap_meet_count(&bd[0].m) == boards);
    uint32_t before[9];
    for (int i = 0; i < boards; i++) before[i] = bd[i].wire_bytes;
    worst = sum = jerk = 0; seen_n = 0; memset(tally, 0, sizeof tally);
    run(60000, boards, true);
    assert(in(boards) == boards - 1);
    int most_of = 0;
    for (int n = 0; n < seen_n * 95 / 100; most_of++) n += tally[most_of];
    printf("  %d boards, %3d to %3d ms, %2d %% lost: out %4u B/s a guest, %5u B/s the host; off by %.1f on average, 95 of 100 times under %.1f, %.1f at worst, jump %.2f\n",
           boards, lo, hi, lost, (bd[1].wire_bytes - before[1]) / 60, (bd[0].wire_bytes - before[0]) / 60, (double)sum / seen_n, most_of * .1, (double)worst, (double)jerk);
    assert(sum / seen_n < most);
}
static void goes_and_comes(void) {
    nwire = dead_mask = 0; fastest = 50; slowest = 300; loss = 20;
    start(0, true, "KLMNP");
    for (int i = 1; i < 4; i++) start(i, false, "KLMNP");
    run(6000, 4, false);
    assert(in(4) == 3);
    /* one leaves in mid-flight, politely; one just goes quiet */
    const int gone = bd[2].m.me;
    lap_meet_leave(&bd[2].m);
    run(1500, 4, false);
    assert(!bd[0].m.who[gone].here && bd[3].m.state == LAP_MEET_IN);
    dead_mask = 1 << 3;
    const int quiet = bd[3].m.me;
    run(8000, 4, false);
    assert(!bd[0].m.who[quiet].here && !bd[1].m.who[quiet].here && in(4) == 1 + 1);       /* 3 itself still thinks it is in: it is off */
    dead_mask = 0;
    run(7000, 4, false);
    assert(bd[3].m.state == LAP_MEET_IN && lap_meet_count(&bd[0].m) == 3);
    puts("PASS one leaves, one goes quiet and comes back");

    /* the host opens something, then vanishes: the next one hosts, everybody keeps his place, it stays open */
    uint8_t rec[3] = {0, 0, 1};
    lap_meet_say(&bd[0].m, 4, rec, here(&bd[0]));
    lap_meet_say(&bd[1].m, 4, rec, here(&bd[1]));       /* a guest may not */
    start(2, false, "KLMNP");
    run(4000, 4, false);
    assert(bd[1].place && bd[3].place && bd[2].place && !bd[0].place);
    int was[4];
    for (int i = 0; i < 4; i++) was[i] = bd[i].m.me;
    const int heir = was[1] < was[2] ? (was[1] < was[3] ? 1 : 3) : was[2] < was[3] ? 2 : 3;
    dead_mask = 1;
    const uint32_t from = now;
    while (in(4) != 2 + 0 || bd[heir].m.state != LAP_MEET_HOST) {
        run(50, 4, false);
        if (now - from > 20000) { for (int i = 0; i < 4; i++) printf("  %d state %d me %d\n", i, bd[i].m.state, bd[i].m.me); assert(!"nobody took over"); }
        for (int i = 1; i < 4; i++) bd[0].m.state = LAP_MEET_HOST;
    }
    printf("  the host vanished: another one hosts and has them all after %.1f s\n", (now - from) * .001);
    for (int i = 1; i < 4; i++) assert(bd[i].m.me == was[i]);
    /* the old host is back, alone: the group is larger, he joins it */
    dead_mask = 0;
    run(9000, 4, false);
    int hosts = 0, h = 0;
    for (int i = 0; i < 4; i++) if (bd[i].m.state == LAP_MEET_HOST) { hosts++; h = i; }
    if (hosts != 1 || in(4) != 3) for (int i = 0; i < 4; i++) printf("  %d state %d me %d sees %d\n", i, bd[i].m.state, bd[i].m.me, lap_meet_count(&bd[i].m));
    assert(hosts == 1 && in(4) == 3 && lap_meet_count(&bd[h].m) == 4);
    const int out = h ? 0 : 1;
    lap_meet_put_out(&bd[h].m, bd[out].m.me);
    run(4000, 4, false);
    assert(bd[out].m.state == LAP_MEET_PUT_OUT && lap_meet_count(&bd[h].m) == 3 && in(4) == 2);
    puts("PASS the host vanishes, comes back, and is put out");

    start(5, false, "QRSTV");                           /* another code: nobody there */
    run(7000, 6, false);
    assert(bd[5].m.state == LAP_MEET_NOBODY);
    start(0, true, "BBBBB");
    for (int i = 1; i < 9; i++) start(i, false, "BBBBB");
    run(9000, 9, false);
    int full = 0;
    for (int i = 0; i < 9; i++) full += bd[i].m.state == LAP_MEET_FULL;
    assert(in(9) == 7 && full == 1);
    assert(!lap_meet_open(&bd[0].m, "BAAAA", false, 0) && !lap_meet_open(&bd[0].m, "BCD", false, 0));
    puts("PASS a wrong code, a full house");
}
/* Rubbish, cut packets, single bits turned, and packets rightly sealed with rubbish inside: nothing gets
   through that is not whole, and nobody loses his place. */
#include "lap_crypt.h"
static uint32_t let_in;
static bool f_check(void *c, int kind, const uint8_t *rec) { return check(c, kind, rec); }
static void f_got(void *c, int slot, int kind, const uint8_t *rec, uint32_t when) {
    (void)c; (void)when;
    assert(slot >= 0 && slot < LAP_MEET_MOST && (kind == 3 || kind == 4) && check(NULL, kind, rec));
    let_in++;
}
static void rubbish(void) {
    static uint8_t good[64][LAP_MEET_PACKET];
    static int size[64];
    nwire = dead_mask = loss = 0; fastest = 1; slowest = 2;
    start(0, true, "ZXWVT");
    for (int i = 1; i < 4; i++) start(i, false, "ZXWVT");
    run(4000, 4, false);
    int n = 0;
    while (n < 64) {
        run(50, 4, false);
        for (int i = 0; i < nwire && n < 64; i++) { memcpy(good[n], wire[i].b, (size_t)wire[i].n); size[n++] = wire[i].n; }
    }
    for (int who = 0; who < 2; who++) {
        lap_meet_t m = bd[who].m;                       /* the host, then a guest */
        m.r.check = f_check; m.r.got = f_got; m.r.send = send;
        const lap_meet_addr at[2] = {{"10.0.0.1", 101}, {"10.0.0.1", 100}};
        uint32_t sealed_in = 0;
        for (int i = 0; i < 300000; i++) {
            /* exactly as many bytes as it says, on the heap: a look past the end shows with a checker */
            const int g = (int)(rnd() & 63), how = (int)(rnd() % 4);
            int len_ = how == 0 ? (int)(rnd() % 300) : how == 1 ? (int)(rnd() % (uint32_t)size[g]) : size[g];
            uint8_t *b = malloc((size_t)len_ + 1);
            if (how) memcpy(b, good[g], (size_t)len_); else for (int k = 0; k < len_; k++) b[k] = (uint8_t)rnd();
            if (how == 2) b[rnd() % (uint32_t)len_] ^= (uint8_t)(1 << (rnd() & 7));
            if (how == 3) {                             /* somebody with the code who means harm */
                for (int k = 0; k < 1 + (int)(rnd() % 4); k++) b[3 + rnd() % (uint32_t)(len_ - 7)] = (uint8_t)rnd();
                uint8_t h[32];
                lap_hmac_sha256(m.key, 32, b, (size_t)len_ - 4, h);
                memcpy(b + len_ - 4, h, 4);
            }
            const uint32_t was = let_in;
            const lap_meet_t keep = m;
            nwire = 0;
            lap_meet_heard(&m, &at[who], b, (size_t)len_, here(&bd[who]) + 40);
            if (how < 3) assert(let_in == was && !memcmp(m.who, keep.who, sizeof m.who) && m.state == keep.state);
            else { sealed_in += let_in != was; assert(m.me == keep.me || m.state == LAP_MEET_AGAIN); assert(lap_meet_count(&m) <= LAP_MEET_MOST); }
            m = keep;
            free(b);
        }
        printf("  %s: 300,000 bad packets, none of the forged ones in; %u of 75,000 made with the right code were well formed\n", who ? "a guest" : "the host", (unsigned)sealed_in);
    }
    puts("PASS rubbish on the air");
}
/* On foot: shown a moment ago, never sliding past where somebody stopped. */
static void on_foot(void) {
    lap_glide_t g;
    lap_glide_begin(&g, false, 3);
    l3_vec last = {0, 0, 0};
    float most = 0, past = 0, step = 0;
    typedef struct { uint32_t due; lap_glide_seen s; } late_t;
    static late_t q[400];
    int nq = 0;
    for (uint32_t t = 0; t < 20000; t += 50) {          /* two seconds walking, two standing */
        const float leg = fmodf(t * .001f, 4), way = (floorf(t / 4000.f) * 2 + fminf(leg, 2)) * 1.6f;
        if (t % 150 == 0 && rnd() % 100 >= 20) q[nq++] = (late_t){t + 50 + rnd() % 250, {t, l3v(way, 0, 0), l3v(leg < 2 ? 1.6f : 0, 0, 0), {0, 0, 0, 1}}};
        for (int i = 0; i < nq; i++) if (q[i].due <= t) { lap_glide_add(&g, &q[i].s, t); q[i--] = q[--nq]; }
        lap_glide_seen o;
        if (!lap_glide_at(&g, t, &o)) continue;
        if (t > 1000) { most = fmaxf(most, fabsf(o.p.x - way)); past = fmaxf(past, o.p.x - way); step = fmaxf(step, fabsf(o.p.x - last.x)); }
        last = o.p;
    }
    printf("  walking, 50 to 300 ms and 20 %% lost: %.2f m behind at most, %.2f m past the place, longest step %.3f m in 50 ms\n", (double)most, (double)past, (double)step);
    assert(most < 1.6f && past < .12f && step < .3f);
    puts("PASS on foot");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    packing();
    group(2, 2, 10, 0, 1.5f);
    group(4, 50, 50, 5, 4);
    group(4, 50, 150, 10, 6);
    group(4, 50, 300, 20, 9);
    group(8, 50, 300, 20, 9);
    puts("PASS ships where they are");
    on_foot();
    goes_and_comes();
    rubbish();
    return 0;
}
