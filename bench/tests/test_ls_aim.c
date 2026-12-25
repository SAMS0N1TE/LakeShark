/* AIM against made-up turns on the spot: the way it names, the error it gives with it, and what it calls sure. */
#include "ls_test.h"
#define tui_put_str aim_line            /* the page's words end up here */
#include "../../components/apps/tui/ls_aim.c"
#include <stdlib.h>

/* ---- the board: a heading, and the line AIM writes ---- */
static float compass_deg, compass_sigma;
static char line[80];
void ls_brg_live_begin(void) {}
void ls_brg_live_end(void) {}
void ls_brg_live(ls_brg_live_t *o)
{
    memset(o, 0, sizeof(*o));
    o->motion = LS_BRG_TURNING;
    o->head = (ls_brg_head_t){ .state = LS_BRG_HEAD_OK, .deg = fmodf(compass_deg + 720, 360), .sigma = compass_sigma, .why = "" };
}
void ls_brg_draw(tui_surface *sf, tui_rect in, const ls_brg_view_t *v) { (void)sf; (void)in; (void)v; }
int ls_calls_big_width(const char *t) { return (int)strlen(t) * 4; }
int ls_calls_big_text(tui_surface *sf, tui_rect c, int x, int y, const char *t, uint8_t a) { (void)sf; (void)c; (void)x; (void)y; (void)t; (void)a; return 0; }
const char *ls_tr(const char *s) { return s; }
bool ls_dui_desk(void) { return false; }
tui_rect ls_dui_group(tui_surface *sf, tui_rect c, const char *t) { (void)sf; (void)t; return c; }
void tui_put_str(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t a)
{
    (void)sf; (void)c; (void)x; (void)y; (void)a;
    if (strstr(s, " +-") && strstr(s, "over the worst")) snprintf(line, sizeof(line), "%s", s);
}

static float rnd(void) { return (float)rand() / (float)RAND_MAX; }
static float norm(void) { return sqrtf(-2 * logf(rnd() + 1e-7f)) * cosf(6.2831853f * rnd()); }

/* What the antenna hears of a station at 0 when it points `off` degrees from it: a lobe, its own or the body's
   shadow, that is not quite even; the straight path and what walls send back from other sides; and the antenna goes
   round at arm's length, so these add and cancel as it turns (915 MHz, 0.33 m). */
#define PATHS 6
typedef struct { float depth, lop[2], from[PATHS], amp[PATHS], ph[PATHS], arm; } place_t;
static place_t place(float walls)
{
    place_t p = { .depth = 7 + 13 * rnd(), .lop = { norm(), norm() }, .arm = 0.15f + 0.3f * rnd() };
    p.amp[0] = 1;
    for (int k = 1; k < PATHS; k++) { p.from[k] = 360 * rnd(); p.amp[k] = walls * rnd(); p.ph[k] = 6.2831853f * rnd(); }
    return p;
}
static float lobe(const place_t *p, float off)
{
    const float a = off * 0.01745329f;
    return -p->depth / 2 * (1 - cosf(a)) + 0.6f * (p->lop[0] * sinf(2 * a) + p->lop[1] * sinf(3 * a));
}
static float hears(const place_t *p, float off)
{
    float re = 0, im = 0;
    for (int k = 0; k < PATHS; k++) {
        const float to = off - p->from[k], a = p->amp[k] * powf(10, lobe(p, to) / 20), w = p->ph[k] + 6.2831853f / 0.328f * p->arm * cosf(to * 0.01745329f);
        re += a * cosf(w); im += a * sinf(w);
    }
    return -60 + 10 * log10f(re * re + im * im + 1e-6f);
}
typedef struct { int said, inside, sure, sure_inside; float mean, off, wide; } score_t;
/* `slow`: one level a 3.5 s look (the bare channel), else ten a second from the station's packets. */
static score_t turns(int many, float dps, bool slow, float round, float walls)
{
    score_t s = { 0 };
    static int64_t t = 1000000;
    for (int k = 0; k < many; k++) {
        const place_t p = place(walls);
        const float station = 360 * rnd(), start = 360 * rnd(), bias = 8 * norm();
        float h = start, sum = 0; int n = 0; uint32_t serial = 0;
        t += 300000000;
        compass_sigma = 8; line[0] = 0;
        ls_shim_time_set(t); ls_aim_open();
        const int steps = (int)(round * 360 / fabsf(dps) * 10);
        float rate = dps;
        for (int i = 0; i < steps; i++) {
            t += 100000; ls_shim_time_set(t);
            rate += (dps - rate) * 0.1f + dps * 0.08f * norm();             /* a person does not turn evenly */
            h += rate * 0.1f;
            compass_deg = h + bias;
            ls_brg_live(&live);
            const float v = hears(&p, h - station) + 2 * norm();
            if (!slow) ls_aim_level(v, t - 50000, ++serial);
            else { sum += v; if (++n == 35) { ls_aim_level(sum / n, t, ++serial); sum = 0; n = 0; } }
        }
        tui_surface sf = { 0 };
        ls_aim_draw(&sf, tui_rect_make(0, 0, 50, 40), NULL, NULL);
        int deg = 0, err = 0; char point[8], word[16];
        if (sscanf(line, "%d %7s +-%d, %15[^,],", &deg, point, &err, word) != 4) continue;
        const float off = fmodf((float)deg - station + 900, 360) - 180;
        const bool in = fabsf(off) <= (float)err, sure = !strcmp(word, "sure");
        s.said++; s.inside += in; s.sure += sure; s.sure_inside += sure && in;
        s.mean += off; s.off += fabsf(off); s.wide += (float)err;
    }
    return s;
}
/* Slow and fast, both ways round: an answer that ran behind the turn would be off to one side each way. */
LS_CASE(the_error_holds_the_true_way)
{
    static const float DPS[] = { 6, 12, 25 }, WALLS[] = { .1f, .3f, .5f };      /* what each of five reflections comes to at most */
    static const char *const WHERE[] = { "open ground", "between houses", "hard walls all round" };
    srand(7);
    for (int slow = 0; slow < 2; slow++) for (unsigned w = 0; w < 3; w++) {
        score_t all = { 0 };
        for (unsigned i = 0; i < 3; i++) {
            if (slow && DPS[i] > 20) continue;              /* a look takes 3.5 s: too fast to say which way it was */
            float side[2];
            for (int back = 0; back < 2; back++) {
                const score_t s = turns(300, back ? -DPS[i] : DPS[i], slow, slow ? 1.5f : 1.1f, WALLS[w]);
                side[back] = s.mean / (float)(s.said ? s.said : 1);
                all.said += s.said; all.inside += s.inside; all.sure += s.sure; all.sure_inside += s.sure_inside; all.off += s.off; all.wide += s.wide;
            }
            LS_CHECK_MSG(fabsf(side[0] - side[1]) < 8, "%s, %.0f deg/s: %+.1f one way round, %+.1f the other", WHERE[w], DPS[i], side[0], side[1]);
        }
        const float n = all.said ? (float)all.said : 1;
        printf("    %s, %-20s: %4d answers, off by %4.1f, +-%.0f shown holds the true way %3.0f %%; %3.0f %% said sure, of these %3.0f %% hold\n",
               slow ? "bare channel" : "station", WHERE[w], all.said, all.off / n, all.wide / n, 100 * all.inside / n, 100 * all.sure / n, all.sure ? 100.0f * all.sure_inside / all.sure : 0);
        LS_CHECK(all.inside >= n * 0.8f); LS_CHECK(all.sure_inside * 3 >= all.sure * 2);
        if (!w) LS_CHECK(all.off / n < 9);
    }
}
