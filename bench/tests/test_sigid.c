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

/* Receiver noise alone is not a signal. The LR2021's channel filter rolls its
   noise off toward the edges of a 125 kHz capture (flat to about 15 kHz, 15 dB
   down at 50 kHz), so it never fills the capture the way white noise does, and
   its envelope is lumpier. On the board, sigid at 446.0012 and 910.525 MHz with
   nothing transmitting answered OOK 54. */
static void receiver_noise(const int16_t *advert_noise, size_t pairs)
{
    sigid_result_t r;
    CHECK(sigid_classify(advert_noise, pairs, RATE, 910525000, NULL, NULL, 0, work, &r));
    printf("LR2021 noise before the advert -> %s %u/100 (AM depth %.2f, duty %.2f, %lu bursts)\n",
           r.count ? r.top[0].label : "-", r.count ? r.top[0].confidence : 0,
           r.features.am_depth, r.features.duty, (unsigned long)r.features.bursts);
    CHECK(r.modulation == SIGID_NOISE && r.count && r.top[0].modulation == SIGID_NOISE);
    /* The same shape synthesised: white noise through a 25 kHz low-pass, at the
       levels lrprobe reads (rms 35 at fixed gain) and the capture path's (770). */
    static const double levels[] = {35, 770, 6000};
    static const unsigned seeds[] = {11, 29, 47, 83};
    enum { TAPS = 31 };
    double h[TAPS], sum = 0;
    for (int k = 0; k < TAPS; k++) {
        double t = k - TAPS/2, a = TAU*25000.0/RATE*t;
        h[k] = (t ? sin(a)/a : 1) * (0.54 - 0.46*cos(TAU*k/(TAPS-1)));
        sum += h[k]*h[k];
    }
    for (unsigned l = 0; l < sizeof(levels)/sizeof(*levels); l++) {
        for (unsigned s = 0; s < sizeof(seeds)/sizeof(*seeds); s++) {
            state = seeds[s];
            static double wi[PAIRS+TAPS], wq[PAIRS+TAPS];
            for (unsigned k = 0; k < PAIRS+TAPS; k++) { wi[k] = noise(); wq[k] = noise(); }
            /* noise() has variance 1/6 per rail */
            const double gain = levels[l]/sqrt(2*sum/6);
            for (unsigned k = 0; k < PAIRS; k++) {
                double x = 0, y = 0;
                for (int j = 0; j < TAPS; j++) { x += h[j]*wi[k+j]; y += h[j]*wq[k+j]; }
                iq[2*k] = (int16_t)lrint(x*gain);
                iq[2*k+1] = (int16_t)lrint(y*gain);
            }
            CHECK(sigid_classify(iq, PAIRS, RATE, 446001200, NULL, NULL, 0, work, &r));
            if (r.modulation != SIGID_NOISE)
                printf("filtered noise rms %.0f seed %u -> %s (AM depth %.2f, duty %.2f, bw10 %.0f Hz)\n",
                       levels[l], seeds[s], sigid_class_name(r.modulation), r.features.am_depth,
                       r.features.duty, r.features.bw10_hz);
            CHECK(r.modulation == SIGID_NOISE);
        }
    }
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
            receiver_noise(capture, 63750);   /* 510 ms, all before the packet */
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

/* LoRa through the LR2021's narrow route, whose channel filter is 2 dB down
   at 25 kHz and 7 dB at 35 kHz (lrprobe, 446 and 910 MHz): it trims a 125 kHz
   chirp's ends, so the packet read 75 to 100 kHz wide and its envelope dipped
   once a symbol. That answered FM or OOK; 62.5 kHz fits and always worked. */
static void filtered_lora(void)
{
    enum { TAPS = 9 };
    static double ri[PAIRS+TAPS], rq[PAIRS+TAPS];
    double h[TAPS], sum = 0;
    for (int k = 0; k < TAPS; k++) {
        double t = k - TAPS/2, a = TAU*34000.0/RATE*t;
        h[k] = (t ? sin(a)/a : 1) * (0.54 - 0.46*cos(TAU*k/(TAPS-1)));
        sum += h[k];
    }
    static const struct { unsigned bw, sf; } cases[] = {{125000,7}, {125000,10}, {62500,7}, {62500,10}};
    for (unsigned c = 0; c < sizeof(cases)/sizeof(*cases); c++) {
        const double bw = cases[c].bw, symbol = (double)(1u << cases[c].sf)/bw;
        double phase = 0;
        state = 7 + c;
        for (unsigned k = 0; k < PAIRS+TAPS; k++) {
            const double t = (double)k/RATE, a = t > 0.05 && t < 0.25 ? 6000 : 0;
            phase += TAU*(-bw/2 + bw*fmod(t, symbol)/symbol)/RATE;
            ri[k] = a*cos(phase) + 400*noise();
            rq[k] = a*sin(phase) + 400*noise();
        }
        for (unsigned k = 0; k < PAIRS; k++) {
            double x = 0, y = 0;
            for (int j = 0; j < TAPS; j++) { x += h[j]*ri[k+j]; y += h[j]*rq[k+j]; }
            iq[2*k] = (int16_t)lrint(x/sum);
            iq[2*k+1] = (int16_t)lrint(y/sum);
        }
        sigid_result_t r;
        CHECK(sigid_classify(iq, PAIRS, RATE, 915000000, NULL, NULL, 0, work, &r));
        if (r.modulation != SIGID_LORA || r.features.sf != cases[c].sf || r.features.lora_bw_hz != cases[c].bw)
            printf("LR-filtered LoRa SF%u/%u -> %s SF%u/%u (bw10 %.0f Hz)\n", cases[c].sf, cases[c].bw,
                   sigid_class_name(r.modulation), r.features.sf, (unsigned)r.features.lora_bw_hz, r.features.bw10_hz);
        CHECK(r.modulation == SIGID_LORA && r.features.sf == cases[c].sf && r.features.lora_bw_hz == cases[c].bw);
    }
}

/* LR2021 `lora lrprobe 910525 31250 13 -1 auto 190 hex` on the T-Display-P4
   with nothing transmitting: broadband pulses of 64 to 128 us, about one a
   millisecond across 902-928 MHz, the board's own noise. 8 dB of on/off
   contrast at the mesh channel, so it answered OOK 54 there; a keyed carrier
   is narrow (a 1 kBd OOK fixture is 3 kHz wide at -20 dB), these fill the
   capture. */
static int compare_floats(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static void board_pulses(void)
{
    FILE *file = fopen(SIGID_PULSES, "rb");
    CHECK(file != NULL);
    if (!file) return;
    static int16_t capture[2*23750];
    unsigned char raw[4];
    size_t pairs = 0;
    while (pairs < 23750 && fread(raw, 1, 4, file) == 4) {
        capture[2*pairs] = (int16_t)(raw[0] | raw[1] << 8);
        capture[2*pairs+1] = (int16_t)(raw[2] | raw[3] << 8);
        pairs++;
    }
    fclose(file);
    CHECK(pairs == 23750);
    sigid_result_t r;
    CHECK(sigid_classify(capture, pairs, RATE, 910525000, NULL, NULL, 0, work, &r));
    printf("LR2021 board pulses at 910.525 MHz -> %s (on/off %.1f dB, bw20 %.0f Hz, %lu bursts, longest %.2f ms)\n",
           sigid_class_name(r.modulation), r.features.contrast_db, r.features.bw20_hz,
           (unsigned long)r.features.bursts, r.features.burst_ms);
    CHECK(r.modulation == SIGID_NOISE || r.modulation == SIGID_UNKNOWN);
    /* The board's own 600 ms listens read 8.2 dB here and 9.6 dB at 920.3 MHz:
       the same pulses, a little stronger. Raise them 3 dB (each 8-pair block
       over four times the median block). */
    static float block[23750/8];
    const size_t blocks = pairs/8;
    for (size_t b = 0; b < blocks; b++) {
        block[b] = 0;
        for (size_t j = 0; j < 8; j++) {
            const float i = capture[2*(8*b+j)], q = capture[2*(8*b+j)+1];
            block[b] += i*i + q*q;
        }
    }
    static float sorted[23750/8];
    memcpy(sorted, block, blocks*sizeof(*sorted));
    qsort(sorted, blocks, sizeof(*sorted), compare_floats);
    const float median = sorted[blocks/2];
    for (size_t b = 0; b < blocks; b++)
        if (block[b] > 4*median)
            for (size_t j = 0; j < 16; j++) capture[16*b+j] = (int16_t)lrint(capture[16*b+j]*1.4125);
    CHECK(sigid_classify(capture, pairs, RATE, 910525000, NULL, NULL, 0, work, &r));
    printf("  the same pulses 3 dB stronger -> %s (on/off %.1f dB, bw20 %.0f Hz)\n",
           sigid_class_name(r.modulation), r.features.contrast_db, r.features.bw20_hz);
    CHECK(r.modulation == SIGID_NOISE || r.modulation == SIGID_UNKNOWN);
}

/* On the LR2021's on-chip route (flat noise across the capture), 910.525 MHz
   with two or three strong spikes and nothing else answered 4FSK 54: the few
   samples over the gate sat in a few frequency bins, which read as tones with
   a high share. Tones need enough samples to be tones. */
static void sparse_spikes(void)
{
    for (unsigned seed = 0; seed < 4; seed++) {
        state = 900 + seed;
        for (unsigned k = 0; k < 2*PAIRS; k++) iq[k] = (int16_t)(600*noise());
        for (unsigned b = 0; b < 3; b++) {
            const unsigned at = 5000 + b*11000 + (random_word() >> 20);
            const double hz = ((double)(random_word() >> 8)/16777216.0 - 0.5)*RATE;
            for (unsigned k = 0; k < 12; k++) {
                iq[2*(at+k)] += (int16_t)(15000*cos(TAU*hz*k/RATE));
                iq[2*(at+k)+1] += (int16_t)(15000*sin(TAU*hz*k/RATE));
            }
        }
        sigid_result_t r;
        CHECK(sigid_classify(iq, PAIRS, RATE, 910525000, NULL, NULL, 0, work, &r));
        if (r.modulation != SIGID_NOISE && r.modulation != SIGID_UNKNOWN)
            printf("sparse spikes seed %u -> %s (%u tones, share %.2f, duty %.4f, on/off %.1f dB)\n", seed,
                   sigid_class_name(r.modulation), r.features.tones, r.features.tone_share, r.features.duty,
                   r.features.contrast_db);
        CHECK(r.modulation == SIGID_NOISE || r.modulation == SIGID_UNKNOWN);
    }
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
    filtered_lora();
    board_pulses();
    sparse_spikes();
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
