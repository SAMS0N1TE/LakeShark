#include "sigid.h"
#include "sigid_channel.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 125000
#define PAIRS 37500
#define TAU 6.283185307179586
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); errors++; } } while (0)

static int errors;
static int16_t iq[2*PAIRS];
static void *work;
static unsigned state;
int sigid_radio_tests(void);
static unsigned confusion[SIGID_ASK+1][SIGID_ASK+1];

static unsigned random_word(void)
{
    state = 1664525u*state + 1013904223u;
    return state;
}

static double noise(void)
{
    return ((random_word() >> 8)/16777216.0 - 0.5) + ((random_word() >> 8)/16777216.0 - 0.5);
}

typedef struct {
    sigid_class_t type;
    unsigned baud, bw, sf, hz;
    const char *id;
} signal_t;

static const signal_t fixtures[] = {
    {SIGID_OOK,1000,0,0,433920000}, {SIGID_FSK2,1200,0,0,152240000,"pocsag"},
    {SIGID_FSK4,4800,0,0,853500000,"p25"}, {SIGID_LORA,0,125000,7,915000000},
    {SIGID_LORA,0,62500,8,869618000}, {SIGID_LORA,0,31250,10,433775000},
    {SIGID_AFSK,1200,0,0,144390000,"aprs"}, {SIGID_DBPSK,100,0,0,868130000,"sigfox-eu"},
    {SIGID_DBPSK,600,0,0,902200000,"sigfox-us"}, {SIGID_FM,0,0,0,162500000,"noaa"},
    {SIGID_CW,0,0,0,915000000}, {SIGID_NOISE,0,0,0,2405000000u},
    {SIGID_WIDE,0,0,0,2405000000u}, {SIGID_ASK,1000,0,0,315000000}
};

static void generate(signal_t s, unsigned variant)
{
    state = 12345 + variant*7;
    unsigned last = ~0u, symbol = 0;
    int previous_sign = 1, sign = 1;
    double phase = 0.7, audio = 0, shaped = 0, cfo = variant%2 ? -3200.0 : 2700.0;
    if (s.type == SIGID_LORA && variant == 3) cfo = 0.40*RATE;
    for (unsigned k = 0; k < PAIRS; k++) {
        double t = (double)k/RATE, hz = cfo, amplitude = 12000, x, y;
        unsigned index = (unsigned)(t*s.baud);
        if (index != last) {
            symbol = random_word() >> 28;
            previous_sign = sign;
            if (s.type == SIGID_DBPSK && (symbol&1)) sign = -sign;
            last = index;
        }
        switch (s.type) {
        case SIGID_ASK: amplitude *= symbol&1 ? 1.0 : 0.55; break;
        case SIGID_OOK: amplitude *= (symbol&1) && k%9375 < 6800; break;
        case SIGID_FSK2: case SIGID_FSK4: {
            double level = s.type == SIGID_FSK2 ? (symbol&1 ? 4500 : -4500) : (2*(int)(symbol%4)-3)*600;
            shaped += (level-shaped)*(variant >= 2 ? 0.45 : 1.0);
            hz += shaped;
            break;
        }
        case SIGID_LORA: {
            double pos = fmod(t*s.bw/(1u<<s.sf)+0.23, 1.0);
            hz += (variant%2 ? -1 : 1)*(pos-0.5)*s.bw;
            break;
        }
        case SIGID_AFSK:
            audio += TAU*(symbol&1 ? 1200 : 2200)/RATE;
            hz += 3000*sin(audio);
            break;
        case SIGID_DBPSK: {
            double pos = t*s.baud-index;
            if (variant >= 2 && previous_sign != sign && pos < 0.65)
                amplitude *= previous_sign*cos(0.5*TAU*pos/0.65);
            else amplitude *= sign;
            break;
        }
        case SIGID_FM:
            hz += 1500*sin(TAU*(520*t+30*t*t)) + 800*sin(TAU*940*t) + 1050*sin(TAU*1740*t);
            break;
        default: break;
        }
        phase += TAU*hz/RATE;
        x = amplitude*cos(phase);
        y = amplitude*sin(phase);
        if (s.type == SIGID_NOISE || s.type == SIGID_WIDE) {
            double level = s.type == SIGID_NOISE || k%5000 < 1000 ? 13000 : 20;
            x = level*noise();
            y = level*noise();
        }
        iq[2*k] = (int16_t)(x+noise()*(10+variant*55));
        iq[2*k+1] = (int16_t)(y+noise()*(10+variant*55));
    }
}

static bool near(float v, float ref, float tolerance) { return fabsf(v-ref) < ref*tolerance; }

static void check_fixture(signal_t s, unsigned variant)
{
    generate(s, variant);
    sigid_result_t r;
    CHECK(sigid_classify(iq, PAIRS, RATE, s.hz, NULL, NULL, 0, work, &r));
    sigid_features_t f = r.features;
    CHECK(r.count >= 1 && r.count <= 3);
    sigid_class_t first = r.top[0].modulation;
    confusion[s.type][first]++;
    /* Unfiltered phase steps can exceed the narrow uplink emission width. */
    bool check_id = s.id && (s.type != SIGID_DBPSK || variant >= 2);
    if (first != s.type || (check_id && strcmp(s.id,r.top[0].id))) {
        printf("v%u %s -> %s [%s], BW %.0f/%.0f tones %u share %.2f clock %.0f duty %.2f AM %.2f audio %.2f Bell %.2f flips %u SF%u\n",
               variant,sigid_class_name(s.type),sigid_class_name(first),r.top[0].id,
               f.bw10_hz,f.bw20_hz,f.tones,f.tone_share,f.symbol_hz,f.duty,f.am_depth,
               f.audio_fraction,f.bell_fraction,(unsigned)f.phase_flips,f.sf);
    }
    CHECK(first == s.type);
    if (check_id) CHECK(!strcmp(s.id, r.top[0].id));
    if (s.sf) {
        CHECK(f.sf == s.sf && f.lora_bw_hz == s.bw);
        CHECK(near(fabsf(f.sweep_hz_s), (float)s.bw*s.bw/(1u<<s.sf), 0.1f));
    }
    if (s.type == SIGID_FSK2 || s.type == SIGID_FSK4) {
        CHECK(near(f.spacing_hz,s.type == SIGID_FSK2 ? 9000 : 1200,0.12f));
        CHECK(near(f.symbol_hz,s.baud,0.17f));
    }
    if (s.type == SIGID_DBPSK) CHECK(near(f.symbol_hz,s.baud,0.03f));
    if (s.type == SIGID_ASK || s.type == SIGID_AFSK) CHECK(near(f.symbol_hz,s.baud,0.15f));
    if (s.type == SIGID_OOK) CHECK(f.am_depth > 0.8f && f.duty < 0.55f && f.gap_ms > 10);
    CHECK(f.bw10_hz <= f.bw20_hz && f.bw20_hz <= RATE);
    if (s.type == SIGID_LORA || s.type == SIGID_WIDE) {
        CHECK(sigid_confirm_phy(&r,s.type == SIGID_WIDE ? SIGID_154 : SIGID_LORA));
        CHECK(r.top[0].evidence & SIGID_NATIVE);
    }
}

/* LR2021 sigid 910.525 1200 --save, raw little-endian signed I/Q. */
static void shifted_advert(const int16_t *base, size_t n)
{
    const unsigned up = 4;
    ls_tm_src_t src = {.fmt = LS_TM_FMT_CS16, .rate_hz = up*RATE, .center_hz = 910375000};
    int16_t *wide = malloc(n*up*4);
    CHECK(wide != NULL);
    if (!wide) return;
    for (size_t k = 0; k < n*up; k++) {
        size_t j = k/up, next = j+1 < n ? j+1 : j;
        double f = (double)(k%up)/up;
        double i = base[2*j]*(1-f)+base[2*next]*f, q = base[2*j+1]*(1-f)+base[2*next+1]*f;
        double a = TAU*150000*k/src.rate_hz;
        wide[2*k] = (int16_t)((i*cos(a)-q*sin(a))*0.6);
        wide[2*k+1] = (int16_t)((i*sin(a)+q*cos(a))*0.6);
    }
    sigid_result_t r;
    for (int automatic = 0; automatic < 2; automatic++) {
        CHECK(sigid_channel(&src, wide, n*up, automatic ? 0 : 910525000, NULL, &r) == ESP_OK);
        printf("Shifted advert %s at %.6f MHz: %s %u/100\n", automatic ? "auto" : "marker",
               r.center_hz/1e6, r.top[0].label, r.top[0].confidence);
        CHECK(r.count && r.top[0].modulation == SIGID_LORA);
        CHECK(r.features.sf == 7 && r.features.lora_bw_hz == 62500);
    }
    free(wide);
}

static void meshcore_advert(void)
{
    const size_t pairs = RATE*1200/1000, bytes = pairs*4;
    FILE *file = fopen(SIGID_ADVERT, "rb");
    CHECK(file != NULL);
    if (!file) return;
    int16_t *capture = malloc(bytes);
    CHECK(capture != NULL);
    if (capture) {
        unsigned char *raw = (unsigned char *)capture;
        bool complete = fread(raw, 1, bytes, file) == bytes && fgetc(file) == EOF && !ferror(file);
        CHECK(complete);
        if (complete) {
            for (size_t j = 0; j < 2*pairs; j++) {
                int sample = raw[2*j] + 256*raw[2*j+1];
                capture[j] = (int16_t)(sample >= 32768 ? sample-65536 : sample);
            }
            sigid_result_t r = {0};
            CHECK(sigid_classify(capture, pairs, RATE, 910525000, NULL, NULL, 0, work, &r));
            shifted_advert(capture, pairs);
            const sigid_features_t *f = &r.features;
            printf("MeshCore advert -> %s %u/100, SF%u BW %u Hz, sweep %.0f Hz/s, burst %.2f ms\n",
                   r.top[0].label, r.top[0].confidence, f->sf, (unsigned)f->lora_bw_hz,
                   f->sweep_hz_s, f->burst_ms);
            CHECK(r.count && r.top[0].modulation == SIGID_LORA && (r.top[0].evidence & SIGID_SWEEP));
            CHECK(f->sf == 7 && f->lora_bw_hz == 62500);
            CHECK(near(f->sweep_hz_s, 62500.0f*62500/128, 0.1f));
            CHECK(f->bursts == 1 && near(f->burst_ms, 415, 0.01f) && near(f->duty, 0.346f, 0.01f));
        }
        free(capture);
    }
    fclose(file);
}

static void burst(int fsk, size_t k, unsigned rate, int shift, double *phase, double *i, double *q)
{
    double t = (double)k/rate;
    double hz = fsk ? (((unsigned)(t*1200)&1) ? 4500 : -4500) : (fmod(t*62500/128,1)-0.5)*62500;
    double amp = fsk ? (t > .05 && t < .18 ? 30 : 0) : (t > .02 && t < .15 ? 78 : 0);
    *phase += TAU*(hz+shift)/rate;
    *i = amp*cos(*phase);
    *q = amp*sin(*phase);
}

static void render_bursts(uint8_t *wide, size_t pairs, unsigned rate, const int shift[2])
{
    double phase[2] = {0};
    for (size_t k = 0; k < pairs; k++) {
        double i[2], q[2];
        for (int j = 0; j < 2; j++)
            burst(j, k, rate, shift[j], &phase[j], &i[j], &q[j]);
        wide[2*k] = 128+(int)lrint(i[0]+i[1]);
        wide[2*k+1] = 128+(int)lrint(q[0]+q[1]);
    }
}

static void wide_bursts(void)
{
    ls_tm_src_t src = {.fmt = LS_TM_FMT_CU8, .rate_hz = 2400000, .center_hz = 915000000};
    const int shift[2] = {300000, -420000};
    const size_t pairs = src.rate_hz/5;
    uint8_t *wide = malloc(pairs*2);
    CHECK(wide != NULL);
    if (!wide) return;
    sigid_class_t direct[2];
    for (int j = 0; j < 2; j++) {
        double phase = 0;
        for (unsigned k = 0; k < RATE/5; k++) {
            double i, q;
            burst(j, k, RATE, 0, &phase, &i, &q);
            iq[2*k] = (int16_t)(i*256);
            iq[2*k+1] = (int16_t)(q*256);
        }
        sigid_result_t r;
        CHECK(sigid_classify(iq, RATE/5, RATE, src.center_hz+shift[j], NULL,NULL,0,work,&r));
        direct[j] = r.top[0].modulation;
    }
    render_bursts(wide, pairs, src.rate_hz, shift);
    CHECK(direct[0] == SIGID_LORA && direct[1] == SIGID_FSK2);
    for (int test = 0; test < 3; test++) {
        unsigned j = test == 1;
        uint64_t hz = src.center_hz+shift[j];
        sigid_result_t r;
        CHECK(sigid_channel(&src, wide, pairs, test == 2 ? 0 : hz, NULL, &r) == ESP_OK);
        printf("Wide burst %.6f MHz: %s\n", r.center_hz/1e6, r.top[0].label);
        CHECK(r.top[0].modulation == direct[j] && r.sample_hz == RATE);
        CHECK(llabs((int64_t)r.center_hz-(int64_t)hz) < 8000);
    }
    const int edge[] = {-1167500, 1178000};
    render_bursts(wide, pairs, src.rate_hz, edge);
    sigid_result_t at_edge;
    CHECK(sigid_channel(&src, wide, pairs, src.center_hz+edge[1], NULL, &at_edge) == ESP_OK);
    CHECK(at_edge.top[0].modulation == SIGID_FSK2);
    free(wide);
}

static void pack_tests(void)
{
    generate(fixtures[1],0);
    FILE *file = fopen(SIGID_CARD,"rb");
    CHECK(file != NULL);
    if (!file) return;
    char data[SIGID_PACK_MAX+1];
    size_t n = fread(data,1,sizeof(data),file);
    fclose(file);
    sigid_result_t card, fallback;
    CHECK(sigid_classify(iq,PAIRS,RATE,152240000,NULL,data,n,work,&card));
    CHECK(sigid_classify(iq,PAIRS,RATE,152240000,NULL,NULL,0,work,&fallback));
    CHECK(card.custom_pack && !fallback.custom_pack && card.pack_rows >= 27 && card.pack_rows == fallback.pack_rows);
    CHECK(!memcmp(card.top,fallback.top,sizeof(card.top)));
    const char patch[] = "test|Local pager|152.240|1000-25000|2FSK|1200|continuous|bench\r\n";
    sigid_context_t ctx = {.frequency_hz=152240000,.unix_time=123456789};
    CHECK(sigid_classify(iq,PAIRS,RATE,152239000,&ctx,patch,sizeof(patch)-1,work,&card));
    CHECK(card.custom_pack && !strcmp(card.top[0].id,"test") && card.context.unix_time == ctx.unix_time);
    CHECK(!sigid_confirm_phy(&card,SIGID_154));
    CHECK(sigid_classify(iq,PAIRS,RATE,152240000,NULL,"bad",3,work,&card) && !card.custom_pack);
    CHECK(!sigid_classify(iq,511,RATE,0,NULL,NULL,0,work,&card));
    memset(iq,0,sizeof(iq));
    CHECK(sigid_classify(iq,512,RATE,0,NULL,NULL,0,work,&card) && card.modulation == SIGID_NOISE);
}

static void short_bursts(void)
{
    signal_t cases[] = {{SIGID_FSK2,4800,0,0,403000000}, {SIGID_WIDE,0,0,0,2480000000u}};
    for (unsigned j = 0; j < 2; j++) {
        generate(cases[j],2);
        for (unsigned k = 0; k < PAIRS; k++) {
            if (k >= 15000 && k < 15300) continue;
            iq[2*k] = (int16_t)(150*noise());
            iq[2*k+1] = (int16_t)(150*noise());
        }
        sigid_result_t r;
        CHECK(sigid_classify(iq,PAIRS,RATE,cases[j].hz,NULL,NULL,0,work,&r));
        CHECK(r.top[0].modulation == cases[j].type);
        CHECK(r.features.duty < 0.012f && near(r.features.burst_ms,2.4f,0.2f));
    }
}

/* Keep the lower-SNR characterization separate from the regression fixtures. */
static void noisy_captures(void)
{
    static const int levels[] = {30, 20, 10};
    for (unsigned v = 0; v < sizeof(levels)/sizeof(*levels); v++) {
        unsigned good = 0, tested = 0;
        double scale = 12000*sqrt(3.0)*pow(10.0,-levels[v]/20.0);
        printf("%d dB nominal on-signal SNR:", levels[v]);
        for (unsigned j = 0; j < sizeof(fixtures)/sizeof(*fixtures); j++) {
            signal_t s = fixtures[j];
            if (s.type == SIGID_NOISE || s.type == SIGID_WIDE) continue;
            generate(s, 2);
            for (unsigned k = 0; k < 2*PAIRS; k++) iq[k] += (int16_t)(scale*noise());
            sigid_result_t r;
            CHECK(sigid_classify(iq, PAIRS, RATE, s.hz, NULL, NULL, 0, work, &r));
            tested++;
            if (r.top[0].modulation == s.type) good++;
            else printf(" %s->%s", sigid_class_name(s.type), sigid_class_name(r.top[0].modulation));
        }
        printf(" (%u/%u)\n", good, tested);
        if (levels[v] >= 20) CHECK(good == tested);
    }
}

int main(void)
{
    work = malloc(sigid_workspace_bytes());
    if (!work) return 2;
    for (unsigned i = 0; i < sizeof(fixtures)/sizeof(*fixtures); i++)
        for (unsigned v = 0; v < 4; v++) check_fixture(fixtures[i],v);
    wide_bursts();
    pack_tests();
    meshcore_advert();
    short_bursts();
    errors += sigid_radio_tests();
    noisy_captures();
    printf("expected -> first candidate\n");
    for (unsigned i = 1; i <= SIGID_ASK; i++) {
        unsigned total = 0;
        for (unsigned j = 0; j <= SIGID_ASK; j++) total += confusion[i][j];
        if (!total) continue;
        printf("%-8s",sigid_class_name(i));
        for (unsigned j = 0; j <= SIGID_ASK; j++)
            if (confusion[i][j]) printf(" %s=%u",sigid_class_name(j),confusion[i][j]);
        putchar('\n');
    }
    printf("scratch %zu bytes, %d failed checks\n",sigid_workspace_bytes(),errors);
    free(work);
    return errors != 0;
}
