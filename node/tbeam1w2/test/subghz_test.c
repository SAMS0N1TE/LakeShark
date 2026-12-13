/* P4 captures restored with their lead bits and trailing zero bytes. */
#include "node.h"
#include "census_dsp.h"
#include "rec_ism.h"
#include "subghz_file.h"
#include <assert.h>
#include <math.h>
#include "exp_lr433_vectors.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rec_ism_work_t work;
static int32_t scratch[SUB_EDGES], captured[SUB_EDGES], loaded[SUB_EDGES];
static int8_t iq[65534];
static char line[SUBGHZ_FILE_LINE_BYTES];
static sub_signal_t heard;
node_view_t V;
void node_emit(const char *fmt, ...) { (void)fmt; }

static bool matches(const lr433_msg_t *m, int n, const lr433_vec_t *v)
{
    for(int i = 0; i < n; i++) {
        const lr433_msg_t *p = &m[i];
        if(!strncmp(p->model, v->model, strlen(v->model)) && !strcmp(p->id, v->id) &&
           (isnan(v->kpa) ? isnan(p->kpa) : fabs(p->kpa - v->kpa) < 0.05) &&
           (isnan(v->temp_c) || fabs(p->temp_c - v->temp_c) < 0.05) &&
           (isnan(v->humidity) || fabs(p->humidity - v->humidity) < 0.01) &&
           p->consumption == v->consumption) return true;
    }
    return false;
}

static unsigned edges_of(const lr433_vec_t *v, const uint8_t *data, int32_t *edge)
{
    unsigned n = 0, from = 0;
    int previous = -1;
    const unsigned count = v->bits + v->lead_bits;
    for(unsigned i = 0; i <= count; i++) {
        const unsigned k = i - v->lead_bits;
        const int bit = i == count ? -1 : i < v->lead_bits ?
            (int)((v->lead >> (v->lead_bits - i - 1)) & 1u) : (data[k/8] >> (7 - k%8)) & 1;
        if(bit == previous) continue;
        if(previous >= 0) {
            const unsigned us = (i * 1000000u + v->rate/2) / v->rate;
            const int32_t d = (int32_t)(us - from);
            assert(n < SUB_EDGES);
            edge[n++] = previous ? d : -d;
            from = us;
        }
        previous = bit;
    }
    return n;
}

static void recordings(void)
{
    unsigned edge_pass = 0;
    for(unsigned i = 0; i < sizeof(VECS)/sizeof(*VECS); i++) {
        const lr433_vec_t *v = &VECS[i];
        uint8_t data[256] = {0};
        assert(v->len <= (int)sizeof(data));
        memcpy(data, v->data, v->len);
        const lr433_capture_t cap = {.kind = v->kind, .rate = v->rate, .lead = v->lead,
            .lead_bits = v->lead_bits, .data = data, .bits = v->bits};
        lr433_msg_t m[8];
        int n = lr433_decode(&cap, &work.lr, m, 8);
        if(!matches(m, n, v)) fprintf(stderr, "decoder: %s\n", v->source);
        assert(matches(m, n, v));
        const unsigned widths = edges_of(v, data, scratch);
        n = rec_ism_decode_edges(scratch, (int)widths, v->kind == LR433_IN_FSK, &work, m, 8);
        if(!matches(m, n, v)) fprintf(stderr, "timings: %s\n", v->source);
        else edge_pass++;
        if(!strcmp(v->model, "Schrader")) {
            sub_signal_t s = {.n = widths};
            sub_describe(scratch, &s, &work);
            assert(s.key && !strcmp(s.proto, "Schrader") && !strcmp(s.value, "400kPa 23C"));
        }
    }
    printf("P4 vectors: %zu decoder passes, %u signed timing passes\n", sizeof(VECS)/sizeof(*VECS), edge_pass);
    assert(edge_pass == sizeof(VECS)/sizeof(*VECS));
}

/* A 0.13.0 false positive had a matching CRC but the wrong preamble. */
static void schrader_false_positive(void)
{
    static const int32_t edges[] = {
        16, -90, 240, -14, 134, -22, 26, -28, 54, -32, 52, -14, 88, -142,
        12, -20, 78, -86, 80, -26, 20, -72, 36, -36, 166, -12, 122, -12,
        48, -16, 42, -58, 16, -28, 16, -14, 14, -12, 14, -20, 52, -52,
        122, -30, 18, -14, 64, -26, 38, -12, 100, -50, 34, -108, 18, -30,
        14, -176, 60, -62, 46, -74, 104, -58, 108, -14, 14, -12, 14, -250,
        12, -66, 32, -130, 52, -60, 42, -146, 182, -20, 40, -68, 30, -32,
        46, -16, 34, -28, 62, -80, 162, -28, 26, -40, 12, -20, 26, -36,
        38, -16, 46, -14, 160, -24, 128, -24, 22, -42, 48, -22, 28, -26,
        126, -26, 16, -16, 22, -90, 50, -66, 20, -24, 54, -36, 90, -14,
        24, -26, 124, -14, 24, -64, 26, -24, 78, -12, 72, -58, 14, -72,
        150, -12, 38, -34, 54, -34, 94, -74, 100, -72, 20, -30, 56, -20,
        68, -26, 40, -30, 18, -26, 54, -12, 52, -28, 38, -30, 14, -14,
        90, -22, 24, -76, 80, -38, 36, -18, 50, -24, 54, -12, 70, -14,
        42, -34, 18, -70, 14, -86, 24, -16, 34, -18, 80, -130, 86, -198,
        16, -62, 12, -54, 12, -50, 24, -30, 26, -130, 14, -26, 24, -52,
        20, -96, 12, -72, 44, -12, 18, -42, 12, -64, 52, -68, 18, -24,
        20, -36, 26, -36, 50, -90, 20, -40, 26, -42, 36, -24, 52, -28,
        108, -104, 12, -46, 14, -38, 54, -12, 82, -14, 42, -34, 24, -26,
        204, -52, 54, -20, 20, -106, 12, -120, 14, -46, 24, -12, 20, -40,
        18, -52, 14, -46, 50, -28, 24, -202, 74, -16, 138, -16, 28, -120,
        62, -30, 14, -42, 22, -32, 18, -102, 46, -84, 14, -20, 12, -64,
        22, -86, 86, -28, 12, -34, 20, -14, 24, -12, 16, -26, 86, -174,
        38, -24, 54, -198, 36, -78, 20, -16, 164, -72, 14, -16, 48, -26,
        26, -36, 12, -114, 20, -226, 18, -20, 42, -124,
    };
    sub_signal_t s = {.n = sizeof(edges) / sizeof(*edges)};
    sub_describe(edges, &s, &work);
    assert(!s.key && !s.proto[0] && !s.value[0]);
    puts("Schrader false positive rejected");
}

static void describe(const int32_t *e, sub_signal_t *s) { sub_describe(e, s, &work); }
static void record(unsigned slot, uint32_t id, const sub_signal_t *s, const int32_t *raw, bool announce)
{
    (void)slot; (void)id; (void)announce;
    if(s->key) { heard = *s; memcpy(captured, raw, s->n * sizeof(*raw)); }
}

static void pair(int16_t i, int16_t q)
{
    const uint8_t raw[4] = {(uint8_t)i, (uint8_t)((uint16_t)i >> 8),
                            (uint8_t)q, (uint8_t)((uint16_t)q >> 8)};
    cen_feed(raw, sizeof(raw));
}

static void pulse(int us)
{
    for(int k = 0; k < abs(us)/2; k++) {
        const float phase = 0.251327412f * k;
        if(us > 0) pair((int16_t)(300 * cosf(phase)), (int16_t)(300 * sinf(phase)));
        else pair(k & 1 ? 3 : -3, 6);
    }
}

static void census(void)
{
    static int16_t burst[2 * CEN_CAP];
    static float re[CEN_FFT_MAX], im[CEN_FFT_MAX], fq[CEN_FFT_MAX];
    CEN = (cen_t){.rate = 500000, .pair_bytes = 4, .center_hz = 433900000, .thr = 3.2f, .fp_hz = 1500,
        .bw_hz = 125000, .biq = burst, .re = re, .im = im, .fq = fq, .edges = scratch,
        .describe = describe, .record = record};
    cen_start();
    pulse(-20000);
    for(unsigned frame = 0; frame < 3; frame++) {
        pulse(350); pulse(-10850);
        for(unsigned j = 0; j < 24; j++) {
            const bool one = (0xA1B2C3u >> (23 - j)) & 1u;
            pulse(one ? 1050 : 350); pulse(one ? -350 : -1050);
        }
    }
    pulse(-40000);
    assert(heard.key && !strcmp(heard.proto, "EV1527") && !strcmp(heard.value, "24B 0xA1B2C3"));
    assert(heard.n >= 100 && fabs((double)heard.hz - 433920000) < 700);
    printf("Census IQ -> %s %s, %u edges\n", heard.proto, heard.value, heard.n);
}

static void file(const char *name, const sub_signal_t *s, const int32_t *timing)
{
    assert(sub_write(name, s, timing));
    assert(!sub_write(name, s, timing));
    subghz_file_t f;
    assert(subghz_file_load(name, &f, loaded, SUB_EDGES, line, sizeof(line)));
    assert(s->dev ? subghz_file_is_cc_fsk(&f) : subghz_file_is_ook(&f));
    assert(f.freq_hz == s->hz && f.edges == (int)s->n && !f.invalid);
    sub_signal_t copy;
    assert(sub_load(name, &copy, loaded, line));
    assert(copy.hz == s->hz && copy.dev == s->dev && copy.n == s->n);
    assert(!strcmp(copy.proto, s->proto));
    assert(!memcmp(loaded, timing, s->n * sizeof(*timing)));
    uint32_t rate = 0;
    const size_t pairs = sub_iq(&copy, timing, &rate, iq, sizeof(iq)/2);
    assert(pairs && pairs == (f.span_us * rate + 500000u) / 1000000u);
    const unsigned pos = (unsigned)(((uint64_t)timing[0] * rate + 500000) / 1000000);
    if(!s->dev) {
        assert(iq[0] == 48 && iq[1] == 0 && iq[2 * pos] == 0 && iq[2 * pos + 1] == 0);
    } else {
        assert(iq[3] > 0);
        assert(iq[2 * pos - 2] == iq[2 * pos + 2] && iq[2 * pos - 1] == iq[2 * pos + 3]);
    }
    printf("%s: writer -> P4 parser -> %zu IQ pairs @ %lu\n", name, pairs, (unsigned long)rate);
}

int main(void)
{
    recordings();
    schrader_false_positive();
    census();
    file("ook.sub", &heard, captured);
    const sub_signal_t fsk = {.hz = 433920000, .baud = 4800, .dev = 25000, .n = 6};
    const int32_t raw[] = {208, -416, 208, -208, 416, -208};
    file("fsk.sub", &fsk, raw);
}
