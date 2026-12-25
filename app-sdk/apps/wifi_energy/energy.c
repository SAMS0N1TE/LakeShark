#include "energy.h"
#include "lap_beat.h"
#include <math.h>
#include <string.h>

/* The centres of channels 1 to 13 with one step between, and where Bluetooth LE
   makes itself known: 2402, 2426 and 2480. */
const float EN_MHZ[EN_BINS] = { 2402, 2404.5f, 2407, 2409.5f, 2412, 2414.5f, 2417, 2419.5f, 2422, 2424.5f, 2426, 2427, 2429.5f, 2432, 2434.5f, 2437, 2439.5f,
    2442, 2444.5f, 2447, 2449.5f, 2452, 2454.5f, 2457, 2459.5f, 2462, 2464.5f, 2467, 2469.5f, 2472, 2474.5f, 2477, 2480 };
enum { ADV0 = 0, ADV1 = 10, ADV2 = 32 };

int en_bin(int channel)
{
    const float f = 2407 + 5 * (float)channel;
    for (int i = 0; i < EN_BINS; i++) if (EN_MHZ[i] == f) return i;
    return 0;
}

void en_init(energy_t *e, float over)
{
    memset(e, 0, sizeof(*e));
    e->over = over;
}

static en_slot_t *slot(energy_t *e, uint32_t s)
{
    const int i = (int)(s % EN_WINDOW);
    if (e->slot_s[i] != s + 1) {                                /* + 1: a zeroed one is none */
        memset(e->slot[i], 0, sizeof(e->slot[i]));
        for (int b = 0; b < EN_BINS; b++) e->slot[i][b].top = EN_NONE;
        e->slot_s[i] = s + 1;
    }
    return e->slot[i];
}

void en_look(energy_t *e, int bin, int16_t db10, uint32_t t_us, uint32_t now_s)
{
    if (bin < 0 || bin >= EN_BINS || db10 == EN_NONE) return;
    if (!e->started) { e->started = true; e->started_s = now_s; e->row_s = now_s; }
    const float limit = fminf(e->quiet[bin], e->band_quiet + 6) + e->over;
    const bool hit = e->known && (float)db10 > limit * 10;
    e->look[e->looks++ % EN_LOOKS] = (en_look_t){ t_us, db10, (uint8_t)bin, hit };
    if (!e->known) return;
    en_slot_t *s = &slot(e, now_s)[bin];
    s->n++;
    s->hits += hit;
    if (hit) s->sum += db10;
    if (db10 > s->top) s->top = db10;
}

float en_share(const energy_t *e, int bin, int *n, int16_t *top)
{
    int all = 0, hits = 0;
    int16_t high = EN_NONE;
    for (int i = 0; i < EN_WINDOW; i++) {
        if (!e->slot_s[i] || e->slot_s[i] + EN_WINDOW <= e->now_s + 1) continue;
        const en_slot_t *s = &e->slot[i][bin];
        all += s->n; hits += s->hits;
        if (s->top > high) high = s->top;
    }
    if (n) *n = all;
    if (top) *top = high;
    return all ? (float)hits / (float)all : 0;
}

float en_level(const energy_t *e, int bin)
{
    int hits = 0;
    float sum = 0;
    for (int i = 0; i < EN_WINDOW; i++) {
        if (!e->slot_s[i] || e->slot_s[i] + EN_WINDOW <= e->now_s + 1) continue;
        hits += e->slot[i][bin].hits; sum += (float)e->slot[i][bin].sum;
    }
    return hits ? sum / (float)hits : -1400;
}

float en_busy(const energy_t *e, int channel)
{
    const float f = 2407 + 5 * (float)channel;
    float most = 0, before = -1;
    for (int b = 0; b < EN_BINS; b++) {
        if (b == ADV1 || fabsf(EN_MHZ[b] - f) > 9) continue;     /* 2426 is there for Bluetooth */
        int n;
        const float s = en_share(e, b, &n, NULL);
        if (n < 20) return -1;
        if (before >= 0 && (before + s) / 2 > most) most = (before + s) / 2;
        before = s;
    }
    return most;
}

int en_freest(const energy_t *e, int last)
{
    int best = 0;
    float least = 2;
    for (int c = 1; c <= 11; c += 5) {
        const float b = en_busy(e, c);
        if (b < 0) return 0;
        if (b < least - 0.005f) { least = b; best = c; }
    }
    for (int c = 1; c <= last; c++) {                           /* one between has to be worth the overlap */
        const float b = en_busy(e, c);
        if (b >= 0 && b < least - 0.10f && b < least / 2) { least = b; best = c; }
    }
    return best;
}

void en_networks(energy_t *e, const uint8_t *channels, const int8_t *dbm, int n)
{
    memset(e->nets, 0, sizeof(e->nets));
    memset(e->near, -127, sizeof(e->near));
    for (int i = 0; i < n; i++) if (channels[i] >= 1 && channels[i] <= EN_CHANNELS) {
        e->nets[channels[i]]++;
        if (dbm[i] > e->near[channels[i]]) e->near[channels[i]] = dbm[i];
    }
}

/* The fifth part of the looks lie below this: the quiet level even where a sender
   is on most of the time. One that never stops lifts it, so no bin may lie far
   above the others (see en_look). */
static void measure_quiet(energy_t *e)
{
    static uint16_t h[EN_BINS][80];                             /* 1 dB steps from -130 */
    static float q[EN_BINS];
    memset(h, 0, sizeof(h));
    int total[EN_BINS] = { 0 };
    const int n = e->looks < EN_LOOKS ? (int)e->looks : EN_LOOKS;
    for (int i = 0; i < n; i++) {
        int k = e->look[i].db10 / 10 + 130;
        k = k < 0 ? 0 : k > 79 ? 79 : k;
        h[e->look[i].bin][k]++;
        total[e->look[i].bin]++;
    }
    int have = 0;
    for (int b = 0; b < EN_BINS; b++) {
        if (total[b] < 8) continue;
        int k = 0, sum = 0;
        while (k < 79 && (sum += h[b][k]) * 5 < total[b]) k++;
        const float now = (float)(k - 130) + 1;
        /* Down at once, up slowly: a long transmission is not a new quiet. */
        e->quiet[b] = !e->known || now < e->quiet[b] ? now : fminf(now, e->quiet[b] + 0.05f);
        q[have++] = e->quiet[b];
    }
    if (have < EN_BINS) return;
    for (int i = 1; i < have; i++) for (int k = i; k > 0 && q[k] < q[k - 1]; k--) { const float t = q[k]; q[k] = q[k - 1]; q[k - 1] = t; }
    e->band_quiet = q[have * 3 / 10];
    e->known = true;
}

/* ---- what kind of sender ------------------------------------------------ */

static en_source_t *found(energy_t *e, int kind, int ch, float lo, float hi, float share, int16_t top)
{
    en_source_t *s = NULL, *spare = NULL;
    for (int i = 0; i < EN_LANES; i++) {
        en_source_t *k = &e->lane[i];
        if (k->used && k->kind == kind && k->ch == ch) { s = k; break; }
        if (!k->used) { if (!spare || spare->used) spare = k; }
        else if (!k->now && (!spare || (spare->used && k->last_s < spare->last_s))) spare = k;
    }
    if (!s) {
        if (!spare) return NULL;
        s = spare;
        memset(s, 0, sizeof(*s));
        s->used = true; s->kind = (uint8_t)kind; s->ch = (uint8_t)ch; s->first_s = e->now_s;
        e->event = kind + 1;
    } else if (!s->now) {
        if (e->now_s - s->last_s > 60) e->event = kind + 1;
        s->first_s = e->now_s;
    }
    s->now = true; s->last_s = e->now_s;
    s->lo_mhz = lo; s->hi_mhz = hi; s->share = share; s->top = top;
    if (e->row_n) {
        uint8_t *l = &s->lane[(e->row_n - 1) % EN_ROWS];
        const int p = (int)(share * 100 + 0.5f) + 1;
        if (p > *l) *l = (uint8_t)p;
    }
    return s;
}

static bool by_wifi(const energy_t *e, float mhz)
{
    for (int c = 1; c <= EN_CHANNELS; c++) if (e->nets[c] && fabsf(mhz - (2407 + 5 * (float)c)) <= 11) return true;
    return false;
}

/* An oven sends in one half of each turn of the mains, all over the upper band. */
static int oven_beat(const energy_t *e, const float *share, bool in[EN_BINS], float rest[EN_BINS])
{
    static const int BEAT[4] = { 60, 50, 120, 100 };
    static const float OFF[6] = { 43, 54.7f, 67.3f, 86, 109, 131 };
    const int n = e->looks < EN_LOOKS ? (int)e->looks : EN_LOOKS;
    int wide = 0;
    for (int b = 12; b < EN_BINS; b++) if (share[b] > 0.08f && share[b] < 0.97f) wide++;
    if (n < 600 || wide < 5) return 0;
    const uint32_t last = e->look[(e->looks - 1) % EN_LOOKS].t_us;
    float best = 0, chance = 1;
    int beat = 0, pull = 0;
    lap_beat_t lead = { 0 };
    for (int k = 0; k < 10; k++) {
        lap_beat_t b;
        lap_beat_begin(&b, k < 4 ? BEAT[k] : OFF[k - 4]);
        for (int i = 0; i < n; i++) {
            const en_look_t *v = &e->look[(e->looks - (uint32_t)n + (uint32_t)i) % EN_LOOKS];
            if (last - v->t_us > 4000000u || EN_MHZ[v->bin] < 2429) continue;
            lap_beat_add(&b, v->t_us, v->hit, share[v->bin]);
        }
        const float sure = lap_beat_sure(&b);
        if (k >= 4) chance = fmaxf(chance, sure);
        else if (sure > best) { best = sure; beat = BEAT[k]; lead = b; }
    }
    if (best <= 30 || best <= 4 * chance) return 0;
    /* Where it sends: the frequencies that are busier in its half of the turn */
    const float phase = lap_beat_phase(&lead);
    int on[EN_BINS][2] = { { 0 } }, all[EN_BINS][2] = { { 0 } };
    for (int i = 0; i < n; i++) {
        const en_look_t *v = &e->look[(e->looks - (uint32_t)n + (uint32_t)i) % EN_LOOKS];
        if (last - v->t_us > 6000000u) continue;
        double p = (double)(int32_t)(v->t_us - lead.from) * 1e-6 * beat - (double)phase;
        p -= (double)(int32_t)p;
        if (p < 0) p += 1;
        const int half = p > 0.25 && p < 0.75;
        all[v->bin][half]++;
        on[v->bin][half] += v->hit;
    }
    for (int b = 0; b < EN_BINS; b++) {
        in[b] = all[b][0] && all[b][1] && (float)on[b][0] / (float)all[b][0] - (float)on[b][1] / (float)all[b][1] > 0.3f;
        if (in[b]) rest[b] = (float)on[b][1] / (float)all[b][1];
        pull += in[b];
    }
    return pull >= 4 ? beat : 0;
}

/* a of n against b of m: more by more than three times what chance does. */
static bool more(float a, int n, float b, int m)
{
    if (n < 40 || m < 40 || a * (float)n < 4) return false;
    const float p = (a * (float)n + b * (float)m) / (float)(n + m);
    return a - b > 3 * sqrtf(p * (1 - p) * (1 / (float)n + 1 / (float)m));
}

/* Or it is there louder than its neighbours ever were. */
static bool louder(const energy_t *e, int bin, int limit)
{
    const int n = e->looks < EN_LOOKS ? (int)e->looks : EN_LOOKS;
    int over = 0;
    for (int i = 0; i < n; i++) if (e->look[i].bin == bin && e->look[i].db10 > limit + 30) over++;
    return over >= 4;
}

static void name_them(energy_t *e)
{
    float share[EN_BINS];
    int n[EN_BINS];
    int16_t top[EN_BINS];
    float usual[EN_BINS];                                       /* one loud call in it does not make a skirt a sender */
    bool told[EN_BINS] = { false };                             /* explained already */
    for (int b = 0; b < EN_BINS; b++) {
        share[b] = en_share(e, b, &n[b], &top[b]);
        usual[b] = en_level(e, b);
        if (n[b] < 20) return;
    }
    for (int i = 0; i < EN_LANES; i++) if (e->now_s - e->lane[i].last_s > 3) e->lane[i].now = false;

    /* Never quiet over a stretch, and not a network's 20 MHz */
    for (int a = 0; a < EN_BINS; a++) {
        if (share[a] < 0.97f) continue;
        int b = a;
        int16_t high = top[a];
        while (b + 1 < EN_BINS && share[b + 1] >= 0.97f) { b++; if (top[b] > high) high = top[b]; }
        int l = a, r = b;                                       /* its body, without the skirts */
        float loud = -1400;
        for (int k = a; k <= b; k++) loud = fmaxf(loud, usual[k]);
        while (usual[l] < loud - 120) l++;
        while (usual[r] < loud - 120) r--;
        /* Full networks look much the same. Where one is, it is only sure when the
           stretch is too narrow for Wi-Fi and stands out from the rest of the channel. */
        int wl = l, wr = r;
        while (wl > 0 && share[wl - 1] > 0.6f && usual[wl - 1] > loud - 200) wl--;
        while (wr + 1 < EN_BINS && share[wr + 1] > 0.6f && usual[wr + 1] > loud - 200) wr++;
        bool net = false;
        for (int c = 1; c <= EN_CHANNELS; c++) {
            const float off = fabsf((EN_MHZ[l] + EN_MHZ[r]) / 2 - (2407 + 5 * (float)c));
            if (!e->nets[c]) continue;
            if (off <= 11 && EN_MHZ[wr] - EN_MHZ[wl] > 12.5f) net = true;
            for (int k = 0; k < EN_BINS; k++) if (off < 40 && fabsf(EN_MHZ[k] - (2407 + 5 * (float)c)) < 8 && usual[k] > loud + 160) net = true;  /* its skirt */
        }
        if (!net) {
            found(e, EN_CONSTANT, 0, EN_MHZ[l], EN_MHZ[r], 1, high);
            for (int k = a > 0 ? a - 1 : 0; k <= b + 1 && k < EN_BINS; k++) told[k] = true;     /* its skirts too */
        }
        a = b;
    }

    bool in_oven[EN_BINS] = { false };
    float rest[EN_BINS];                                        /* what is there while the oven pauses */
    const int beat = oven_beat(e, share, in_oven, rest);
    if (beat) {
        int lo = -1, hi = -1;
        float s = 0;
        int16_t high = EN_NONE;
        for (int b = 0; b < EN_BINS; b++) {
            if (!in_oven[b]) continue;
            if (lo < 0) lo = b;
            hi = b;
            told[b] = true;
            s = fmaxf(s, share[b]);
            if (top[b] > high) high = top[b];
        }
        if (lo >= 0) {
            en_source_t *o = found(e, EN_OVEN, 0, EN_MHZ[lo], EN_MHZ[hi], s, high);
            if (o) o->hz = beat;
        }
        for (int b = 0; b < EN_BINS; b++) if (in_oven[b]) share[b] = rest[b];
    }

    /* Bluetooth LE calls on three frequencies of its own, a Wi-Fi channel's edge beside each */
    const bool a1 = more(share[ADV1], n[ADV1], (share[9] + share[11]) / 2, n[9] + n[11]) || louder(e, ADV1, top[9] > top[11] ? top[9] : top[11]);
    const bool a2 = more(share[ADV2], n[ADV2], share[31], n[31]) || louder(e, ADV2, top[31]);
    const bool a0 = more(share[ADV0], n[ADV0], share[1], n[1]) || louder(e, ADV0, top[1]) || share[1] >= share[0];
    if (a0 && a1 && a2) {
        found(e, EN_BLE, 0, 2402, 2480, (share[ADV0] + share[ADV1] + share[ADV2]) / 3, top[ADV0] > top[ADV1] ? (top[ADV0] > top[ADV2] ? top[ADV0] : top[ADV2]) : top[ADV1] > top[ADV2] ? top[ADV1] : top[ADV2]);
        told[ADV0] = told[ADV1] = told[ADV2] = true;
    }

    for (int c = 1; c <= EN_CHANNELS; c++) {
        if (!e->nets[c]) continue;
        bool under = false;                                     /* a stronger one on the same frequencies: it is that one's */
        for (int d = 1; d <= EN_CHANNELS; d++) if (d != c && d - c < 5 && c - d < 5 && e->nets[d] && (e->near[d] > e->near[c] || (e->near[d] == e->near[c] && d < c))) under = true;
        if (under) continue;
        float s = 0;
        int16_t high = EN_NONE;
        int in = 0, lit = 0;
        float loud = -1400;
        for (int b = 0; b < EN_BINS; b++) {
            const float off = fabsf(EN_MHZ[b] - (2407 + 5 * (float)c));
            if (b == ADV1 || off > 7.6f) continue;
            in++;
            s += share[b];
            if (share[b] > 0.01f) lit++;
            loud = fmaxf(loud, usual[b]);
            if (!in_oven[b] && top[b] > high) high = top[b];
        }
        if (!in || lit * 4 < in * 3) continue;
        found(e, EN_WIFI, c, 2407 + 5 * (float)c - 10, 2407 + 5 * (float)c + 10, s / (float)in, high);
        /* A strong one reaches past its 20 MHz, much weaker: still the same sender */
        for (int b = 0; b < EN_BINS; b++) if (fabsf(EN_MHZ[b] - (2407 + 5 * (float)c)) < 40 && usual[b] < loud - 160) told[b] = true;
    }
    for (int b = 0; b < EN_BINS; b++) if (by_wifi(e, EN_MHZ[b])) told[b] = true;

    /* A little everywhere there is no network, nowhere much: hopping senders */
    int left = 0, lit = 0;
    float hits = 0, most = 0;
    int16_t high = EN_NONE;
    for (int b = 0; b < EN_BINS; b++) {
        if (told[b]) continue;
        const float h = share[b] * (float)n[b];
        left++;
        hits += h;
        if (h >= 1) lit++;
        most = fmaxf(most, h);
        if (top[b] > high) high = top[b];
    }
    if (left >= 6 && lit * 10 >= left * 6 && hits >= 20 && most < hits * 0.3f && hits / (float)left < (float)n[0] * 0.3f) {
        found(e, EN_HOPPER, 0, 2402, 2480, hits / (float)left / (float)n[0], high);
        return;
    }
    /* What is left and strong enough to be somebody: said to be unknown */
    int at = -1;
    for (int b = 0; b < EN_BINS; b++) if (!told[b] && share[b] * (float)n[b] >= 6 && share[b] >= 0.06f && (at < 0 || share[b] > share[at])) at = b;
    if (at == ADV0 && share[1] < share[0] / 3) at = -1;         /* where Bluetooth calls, not sure yet */
    if (at == ADV2 && share[31] < share[ADV2] / 3) at = -1;
    if (at == ADV1 && share[9] < share[ADV1] / 3 && share[11] < share[ADV1] / 3) at = -1;
    e->odd_s = at >= 0 ? e->odd_s + 1 : 0;
    if (e->odd_s >= 6) {
        int lo = at, hi = at;
        while (lo > 0 && !told[lo - 1] && share[lo - 1] > share[at] / 3) lo--;
        while (hi + 1 < EN_BINS && !told[hi + 1] && share[hi + 1] > share[at] / 3) hi++;
        found(e, EN_UNKNOWN, 0, EN_MHZ[lo], EN_MHZ[hi], share[at], top[at]);
    }
}

/* ---- time --------------------------------------------------------------- */

static void new_row(energy_t *e)
{
    en_cell_t *r = e->row[e->row_n % EN_ROWS];
    memset(r, 0, sizeof(e->row[0]));
    for (int i = 0; i < EN_LANES; i++) e->lane[i].lane[e->row_n % EN_ROWS] = 0;
    e->row_n++;
    e->row_s += EN_ROW_S;
}
/* The row that is being written: the seconds since it began. */
static void fill_row(energy_t *e)
{
    en_cell_t *r = e->row[(e->row_n - 1) % EN_ROWS];
    for (int b = 0; b < EN_BINS; b++) {
        int n = 0, hits = 0;
        int16_t top = EN_NONE;
        for (uint32_t s = e->row_s - EN_ROW_S; s <= e->now_s && s < e->row_s; s++) {
            const int i = (int)(s % EN_WINDOW);
            if (e->slot_s[i] != s + 1) continue;
            n += e->slot[i][b].n; hits += e->slot[i][b].hits;
            if (e->slot[i][b].top > top) top = e->slot[i][b].top;
        }
        r[b] = (en_cell_t){ (uint8_t)(n ? (hits * 100 + n / 2) / n : 0), top, n > 0 };
    }
}

void en_tick(energy_t *e, uint32_t now_s)
{
    if (!e->started || (now_s == e->now_s && e->row_n)) return;
    e->now_s = now_s;
    measure_quiet(e);
    if (!e->known) { e->row_s = now_s; return; }
    if (e->row_n) fill_row(e);
    if (now_s > e->row_s + EN_ROWS * EN_ROW_S) e->row_s = now_s;
    while (now_s >= e->row_s) new_row(e);
    name_them(e);
}

const en_cell_t *en_row(const energy_t *e, int ago)
{
    return ago < 0 || ago >= EN_ROWS || (uint32_t)ago >= e->row_n ? NULL : e->row[(e->row_n - 1 - (uint32_t)ago) % EN_ROWS];
}

int en_lane(const en_source_t *s, const energy_t *e, int ago)
{
    return ago < 0 || ago >= EN_ROWS || (uint32_t)ago >= e->row_n ? 0 : s->lane[(e->row_n - 1 - (uint32_t)ago) % EN_ROWS];
}
