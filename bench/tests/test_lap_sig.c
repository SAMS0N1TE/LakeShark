#include "lap_sig_private.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define RATE 250000u
#define LEAD 125u
#define FRAME 416u
#define MAX_PAIRS 252000u

static unsigned failures;
#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #condition); ++failures; \
} } while (0)

static int8_t iq[MAX_PAIRS * 2u];
static union { uint64_t align; uint8_t bytes[MAX_PAIRS * 4u + 84000u]; } scratch;
static lap_sig_msg_t rows[12];
static uint8_t decoded[10000], frame[FRAME];
static uint32_t bit_pair[COUNT(decoded)];
static lap_sig_ws_t ws = {scratch.bytes, sizeof(scratch.bytes)};

static unsigned put_bits(uint8_t *out, uint32_t value, unsigned width)
{
    for (unsigned i = 0; i < width; ++i) out[i] = (uint8_t)((value >> (width - i - 1)) & 1u);
    return width;
}

static unsigned text_bits(uint8_t *out, const char *in)
{
    unsigned n = 0;
    while (*in) out[n++] = (uint8_t)(*in++ - '0');
    return n;
}

static void test_urh_integers(void)
{
    uint32_t m1[] = {100,49,1,50,100}, m2[] = {100,100,67,1,10,1,21}, merged[] = {100,100,100};
    uint32_t t1[] = {100,49,2,50,100}, t2[] = {8,8,6,1,1};
    CHECK(lap_sig_merge_plateaus(m1, COUNT(m1), 1) == 3 && !memcmp(m1, merged, sizeof(merged)));
    CHECK(lap_sig_merge_plateaus(m2, COUNT(m2), 1) == 3 && !memcmp(m2, merged, sizeof(merged)));
    CHECK(lap_sig_tolerance(t1, COUNT(t1)) == 2);
    CHECK(lap_sig_tolerance(t2, COUNT(t2)) == 1);
    uint32_t s100[] = {2,1,2,73,1,26,100,40,1,59,100,47,1,52,67,1,10,1,21,33,1,66,100,5,1,3,1,48,1,27,1,8};
    uint32_t s300[] = {1,292,331,606,647,286,645,291,334,601,339,601,338,602,337,603,338,604,336,605,337,600,338,605,646};
    uint32_t s8[] = {3,8,8,8,8,8,8,8,8,16,8,8,16,32,8,8,8,8,8,24,8,24,8,24,8,24,8,24,16,16,24,8};
    uint32_t s40[] = {40,40,40,40,40,30,50,30,90,40,40,80,160,30,50,30};
    uint32_t hist[64], copy[64];
    memcpy(copy, s100, sizeof(s100));
    size_t n = lap_sig_merge_plateaus(s100, COUNT(s100), lap_sig_tolerance(copy, COUNT(s100)));
    CHECK(lap_sig_bit_length(s100, (uint32_t)n, hist) == 100);
    memcpy(copy, s300, sizeof(s300));
    n = lap_sig_merge_plateaus(s300, COUNT(s300), lap_sig_tolerance(copy, COUNT(s300)));
    CHECK(lap_sig_bit_length(s300, (uint32_t)n, hist) == 300);
    memcpy(copy, s8, sizeof(s8));
    n = lap_sig_merge_plateaus(s8, COUNT(s8), lap_sig_tolerance(copy, COUNT(s8)));
    CHECK(lap_sig_bit_length(s8, (uint32_t)n, hist) == 8);
    CHECK(lap_sig_bit_length(s40, COUNT(s40), hist) == 40);
    uint32_t divisors[] = {100,101,202,301,100,500};
    uint32_t shorter[] = {200,200,200,200,100,100};
    uint32_t even[] = {250,250,400};
    CHECK(lap_sig_bit_length(divisors, COUNT(divisors), hist) == 100);
    CHECK(lap_sig_bit_length(shorter, COUNT(shorter), hist) == 100);
    CHECK(lap_sig_bit_length(even, COUNT(even), hist) == 200);
    CHECK(lap_sig_symbols(5, 2u * LAP_SIG_TICK) == 2);
}

static void test_crc(void)
{
    static const uint32_t values[] = {0xcbf43926,0xbb3d,0x2189,0xa066,0xaee7,0x4c06,0xbc,0xf4,0x26,0x15,0xf7};
    uint8_t b[128], check[] = "123456789";
    for (unsigned i = 0; i < 9; ++i) put_bits(b + 8 * i, check[i], 8);
    for (unsigned i = 0; i < COUNT(values); ++i) {
        uint32_t got = lap_sig_crc(LAP_SIG_CRCS + i, b, 72);
        if (got != values[i]) fprintf(stderr, "%s check %08x expected %08x\n", LAP_SIG_CRCS[i].name, got, values[i]);
        CHECK(got == values[i]);
    }
    b[72] = 1;
    CHECK(lap_sig_crc(LAP_SIG_CRCS + 2, b, 73) == 0x2189);
    static const uint32_t data[] = {0xaabbcc,0xabcdee,0xdacafe};
    static const uint8_t expect[] = {0x7d,0x24,0x33};
    for (unsigned i = 0; i < COUNT(data); ++i) {
        put_bits(b, data[i], 24);
        CHECK(lap_sig_crc(LAP_SIG_CRCS + 7, b, 24) == expect[i]);
    }
    put_bits(b, 0x12345678, 32);
    put_bits(b + 32, lap_sig_crc(LAP_SIG_CRCS + 4, b, 32), 16);
    put_bits(b + 48, 5, 3);
    lap_sig_crc_hit_t hit;
    CHECK(lap_sig_crc_guess(b, 51, &hit) == 1 && hit.crc == 4 && hit.data_start == 0 &&
          hit.crc_start == 32 && hit.trash == 3);
    lap_sig_field_t f = {LAP_SIG_F_CHECKSUM, LAP_SIG_SHOW_HEX, 0, 4, 32, 48, 0, 32, 1.0f};
    uint64_t old = lap_sig_read_bits(b + 32, 16, false);
    b[15] ^= 1;
    CHECK(lap_sig_crc_fix(&f, b, 51) == 0);
    CHECK(lap_sig_read_bits(b + 32, 16, false) == lap_sig_crc(LAP_SIG_CRCS + 4, b, 32));
    CHECK(lap_sig_read_bits(b + 32, 16, false) != old);
}

static void code_round_trip(const lap_sig_chain_t *chain, const char *plain)
{
    uint8_t in[512], encoded[512], out[512];
    unsigned n = text_bits(in, plain);
    lap_sig_code_stat_t stat;
    int nenc = lap_sig_code(chain, false, in, n, encoded, sizeof(encoded), &ws, &stat);
    CHECK(nenc > 0 && stat.errors == 0 && stat.state == LAP_SIG_CODE_OK);
    if (nenc < 0) return;
    int ndec = lap_sig_code(chain, true, encoded, (uint32_t)nenc, out, sizeof(out), &ws, &stat);
    CHECK(ndec == (int)n && stat.errors == 0 && stat.state == LAP_SIG_CODE_OK && !memcmp(in, out, n));
}

static void test_coding(void)
{
    uint8_t in[512], out[512], tmp[512];
    lap_sig_code_stat_t stat;
    for (unsigned i = 0; i < LAP_SIG_CHAINS_N; ++i) code_round_trip(LAP_SIG_CHAINS + i, "1100101000111000");
    lap_sig_chain_t chain = {"bench", 1, {{LAP_SIG_OP_REDUNDANCY, "3"}}};
    code_round_trip(&chain, "1100101000111000");
    chain.step[0] = (lap_sig_step_t){LAP_SIG_OP_CARRIER, "1_*0"};
    code_round_trip(&chain, "1100101000111000");
    chain.step[0] = (lap_sig_step_t){LAP_SIG_OP_BITORDER, ""};
    code_round_trip(&chain, "1100101000111000");
    chain.step[0] = (lap_sig_step_t){LAP_SIG_OP_WSP, ""};
    code_round_trip(&chain, "1010101010010110000100000000000000101100000111000000001001001011");
    chain.step[0] = (lap_sig_step_t){LAP_SIG_OP_SUBST, "1110:1;1000:0;"};
    code_round_trip(&chain, "1100101000111000");
    unsigned n = text_bits(in, "1000111010001110111011101110111011101110100011101110111011101110111011101000100010001000100010001");
    int got = lap_sig_code(&chain, true, in, n, out, sizeof(out), NULL, &stat);
    CHECK(got > 0 && stat.errors == 3);
    CHECK(lap_sig_code(&chain, false, out, (uint32_t)got, tmp, sizeof(tmp), NULL, &stat) == (int)n + 3);
    memset(in + n, 0, 3);
    CHECK(!memcmp(in, tmp, n + 3));
    chain.step[0] = (lap_sig_step_t){LAP_SIG_OP_MORSE, "3;5;1"};
    code_round_trip(&chain, "1100101000111000");
    n = text_bits(in, "1111111000111100011111100100001111111111111111111111011");
    got = lap_sig_code(&chain, true, in, n, out, sizeof(out), NULL, &stat);
    CHECK(got == 6 && stat.errors == 1);
    n = text_bits(in, "0111110111011111011101111101110");
    CHECK(lap_sig_code(&chain, false, out, (uint32_t)got, tmp, sizeof(tmp), NULL, &stat) == (int)n);
    CHECK(!memcmp(in, tmp, n));
    chain.step[0] = (lap_sig_step_t){LAP_SIG_OP_WHITEN_CC1101, "e9cae9ca;21;0"};
    static const uint8_t pn9[] = {0xff,0xe1,0x1d,0x9a,0xed,0x85,0x33,0x24,0xea,0x7a,0xd2,0x39,0x70,0x97,0x57,0x0a};
    put_bits(in, 0xe9cae9ca, 32);
    memset(in + 32, 0, 128);
    got = lap_sig_code(&chain, false, in, 160, out, sizeof(out), NULL, &stat);
    CHECK(got == 161 && lap_sig_pack(out + 32, 128, tmp, sizeof(tmp)) == 16 && !memcmp(tmp, pn9, 16));
    CHECK(lap_sig_code(&chain, true, out, 161, tmp, sizeof(tmp), NULL, &stat) == 160 && !memcmp(in, tmp, 160));
    static const char *const cuts[] = {"0;1010", "1;1010", "2;2", "3;2"};
    static const char *const results[] = {"1010010101111111000", "00001010", "001010010101111111000", "000"};
    n = text_bits(in, "00001010010101111111000");
    for (unsigned i = 0; i < COUNT(cuts); ++i) {
        chain.step[0].op = LAP_SIG_OP_CUT;
        strcpy(chain.step[0].param, cuts[i]);
        unsigned want = text_bits(tmp, results[i]);
        CHECK(lap_sig_code(&chain, true, in, n, out, sizeof(out), NULL, &stat) == (int)want &&
              !memcmp(tmp, out, want) && !stat.state);
        CHECK(lap_sig_code(&chain, false, in, n, out, sizeof(out), NULL, &stat) == (int)n && !memcmp(in, out, n));
    }
    n = text_bits(in, "00110");
    CHECK(lap_sig_code(LAP_SIG_CHAINS + LAP_SIG_CHAIN_MANCHESTER_I, true, in, n, out,
                       sizeof(out), NULL, &stat) == 2 && stat.errors == 1);
    uint8_t little[2] = {0xa5, 0x5a};
    lap_sig_ws_t tiny = {little, 1};
    CHECK(lap_sig_code(LAP_SIG_CHAINS + LAP_SIG_CHAIN_MANCHESTER_II, true, in, n, out,
                       sizeof(out), &tiny, &stat) == LAP_SIG_ESPACE && little[1] == 0x5a);
}

static uint32_t prng(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void make_frame(uint8_t *b, unsigned n, uint32_t seed)
{
    for (unsigned i = 0; i < 80; ++i) b[i] = (uint8_t)((i & 1u) == 0);
    put_bits(b + 80, 0x2dd4, 16);
    for (unsigned i = 96; i < n; ++i) b[i] = (uint8_t)(prng(&seed) >> 31);
    b[n - 1] = 1;
}

static float uniform(uint32_t *seed)
{
    return (float)(prng(seed) & 65535u) / 32768.0f - 1.0f;
}

static int8_t quantize(float x)
{
    return (int8_t)lroundf(fmaxf(-128.0f, fminf(127.0f, x)));
}

static void pair_at(uint32_t i, float phase, float amplitude, float noise, uint32_t *seed)
{
    iq[2u * i] = quantize(amplitude * cosf(phase) + noise * uniform(seed));
    iq[2u * i + 1] = quantize(amplitude * sinf(phase) + noise * uniform(seed));
}

static uint32_t burst(const uint8_t *b, uint32_t n, uint32_t start, float baud, unsigned mod,
                      float dev, float offset, float snr, uint32_t *seed)
{
    float noise = 80.0f * sqrtf(1.5f * powf(10.0f, -snr / 10.0f));
    for (unsigned i = start - LEAD; i < start; ++i) pair_at(i, 0.0f, 0.0f, noise, seed);
    float phase = 0.0f, sps = (float)RATE / baud;
    uint32_t at = start;
    for (uint32_t j = 0; j < n; ++j) {
        uint32_t end = start + (uint32_t)lroundf((float)(j + 1) * sps);
        float hz = offset, amp = 80.0f;
        if (mod == LAP_SIG_FSK) hz += b[j] ? dev : -dev;
        if (mod == LAP_SIG_OOK && !b[j]) amp = 0.0f;
        if (mod == LAP_SIG_ASK && !b[j]) amp = 32.0f;
        if (mod == LAP_SIG_PSK && !b[j]) amp = -amp;
        float step = 2.0f * LAP_SIG_PI * hz / RATE;
        for (; at < end; ++at) {
            phase += step;
            if (phase > 2.0f * LAP_SIG_PI) phase -= 2.0f * LAP_SIG_PI;
            if (phase < -2.0f * LAP_SIG_PI) phase += 2.0f * LAP_SIG_PI;
            pair_at(at, phase, amp, noise, seed);
        }
    }
    for (unsigned i = at; i < at + LEAD; ++i) pair_at(i, 0.0f, 0.0f, noise, seed);
    return at + LEAD;
}

static lap_sig_msgs_t message_buffer(void)
{
    return (lap_sig_msgs_t){rows, 0, COUNT(rows), decoded, 0, COUNT(decoded), bit_pair};
}

static void check_burst(const char *name, uint32_t pairs, unsigned mod, float baud,
                        const uint8_t *bits, uint32_t n, float offset, float deviation, bool timed)
{
    lap_sig_ws_t exact = {scratch.bytes, lap_sig_ws_need(pairs)};
    lap_sig_params_t p;
    lap_sig_msgs_t m = message_buffer();
    clock_t start = clock();
    int est = lap_sig_estimate(iq, pairs, RATE, &exact, &p);
    int got = est == LAP_SIG_OK ? lap_sig_demod(iq, pairs, RATE, &p, &exact, &m) : est;
    clock_t elapsed = clock() - start;
    unsigned errors = 0, first = UINT32_MAX;
    for (uint32_t i = 0; i < m.nbit && i < n; ++i) if (m.bit[i] != bits[i]) {
        if (!errors) first = i;
        ++errors;
    }
    printf("%s: mod=%u baud=%.3f offset=%.1f dev=%.1f noise=%u center=%d tol=%u messages=%d bits=%u errors=%u",
           name, p.mod, (double)p.baud, (double)p.offset_hz, (double)p.deviation_hz,
           p.noise_sq, p.center, p.tolerance, got, m.nbit, errors);
    if (errors) printf(" first=%u", first);
    if (timed) printf(" estimate+demod %.2f ms", 1000.0 * elapsed / CLOCKS_PER_SEC);
    putchar('\n');
    CHECK(est == LAP_SIG_OK && p.mod == mod);
    CHECK(fabsf(p.baud - baud) <= 0.005f * baud);
    CHECK(got == 1 && m.nbit == n && errors == 0);
    CHECK(fabsf(p.offset_hz - offset) < 1000.0f);
    CHECK(fabsf(p.deviation_hz - deviation) < 1000.0f);
    if (got == 1) CHECK(m.msg[0].errors == 0 && m.msg[0].pause_pairs <= (baud == 3840.0f ? 750u : LEAD + 8u));
}

static void test_bursts(void)
{
    static const struct {
        const char *name;
        unsigned mod;
        float baud, dev, offset, snr;
    } cases[] = {
        {"FSK 1200", LAP_SIG_FSK, 1200.0f, 5000.0f, -30000.0f, 10.0f},
        {"FSK 9600", LAP_SIG_FSK, 9600.0f, 18000.0f, 12000.0f, 22.0f},
        {"FSK 38400", LAP_SIG_FSK, 38400.0f, 35000.0f, -17000.0f, 14.0f},
        {"FSK 100000", LAP_SIG_FSK, 100000.0f, 50000.0f, 30000.0f, 30.0f},
        {"OOK 2400", LAP_SIG_OOK, 2400.0f, 0.0f, 14000.0f, 12.0f},
        {"OOK 2857", LAP_SIG_OOK, 2857.0f, 0.0f, 14000.0f, 20.0f},
        {"OOK 4800", LAP_SIG_OOK, 4800.0f, 0.0f, 18000.0f, 20.0f},
        {"OOK 9600", LAP_SIG_OOK, 9600.0f, 0.0f, 11000.0f, 28.0f},
        {"ASK 4800", LAP_SIG_ASK, 4800.0f, 0.0f, 10000.0f, 27.0f},
        {"BPSK 9600", LAP_SIG_PSK, 9600.0f, 0.0f, 0.0f, 24.0f},
    };
    uint32_t seed = 0x713ab63bu;
    make_frame(frame, FRAME, 0x830a93f2u);
    for (unsigned k = 0; k < COUNT(cases); ++k) {
        uint32_t n = burst(frame, FRAME, LEAD, cases[k].baud, cases[k].mod, cases[k].dev,
                           cases[k].offset, cases[k].snr, &seed);
        check_burst(cases[k].name, n, cases[k].mod, cases[k].baud, frame, FRAME, cases[k].offset, cases[k].dev, false);
    }
    uint8_t long_frame[2880];
    make_frame(long_frame, COUNT(long_frame), 0xcf3915b9u);
    uint32_t n = burst(long_frame, COUNT(long_frame), LEAD, 9600.0f, LAP_SIG_FSK,
                       18000.0f, 0.0f, 25.0f, &seed);
    check_burst("FSK 300 ms", n, LAP_SIG_FSK, 9600.0f, long_frame, COUNT(long_frame), 0.0f, 18000.0f, true);
    n = burst(frame, FRAME, LEAD, 2000.0f, LAP_SIG_OOK, 0.0f, 14000.0f, 12.0f, &seed);
    check_burst("OOK keyfob 2000", n, LAP_SIG_OOK, 2000.0f, frame, FRAME, 14000.0f, 0.0f, false);
}

/* Three independent uniform variates have unit variance per I/Q component. */
static float capture_noise(uint32_t *seed)
{
    float a = uniform(seed);
    float b = uniform(seed);
    return a + b + uniform(seed);
}

static void test_low_level_fsk(void)
{
    enum { BITS = 576, SAMPLES = BITS * RATE / 1200u, EDGE = 750,
           PAIRS = SAMPLES + 2 * EDGE, GAP = EDGE + SAMPLES / 2, LOST = 3 * RATE / 1000u };
    uint8_t bits[BITS];
    make_frame(bits, BITS, 0x12576u);
    static const char *const names[] = {"clean", "FIFO gap", "AGC", "AGC and FIFO gap"};
    for (unsigned variant = 0; variant < COUNT(names); ++variant) {
        uint32_t seed = 0x12622021u;
        unsigned zeros = 0;
        float phase = 0.0f;
        for (unsigned i = 0; i < PAIRS; ++i) {
            float amp = 0.0f;
            if (i >= EDGE && i < EDGE + SAMPLES) {
                unsigned t = i - EDGE;
                phase += (bits[t * 1200u / RATE] ? 1.0f : -1.0f) * (2.0f * LAP_SIG_PI * 24000.0f / RATE);
                if (phase > LAP_SIG_PI) phase -= 2.0f * LAP_SIG_PI;
                if (phase < -LAP_SIG_PI) phase += 2.0f * LAP_SIG_PI;
                /* Signal power 6 plus floor power 2 gives a 6 dB burst. */
                amp = sqrtf(6.0f);
                if (variant >= 2 && t < RATE / 500u) amp *= 4.0f;
                if (variant >= 2 && t >= SAMPLES / 3 && t < SAMPLES / 3 + RATE / 50u) amp *= 0.7f;
            }
            iq[2 * i] = quantize(amp * cosf(phase) + capture_noise(&seed));
            iq[2 * i + 1] = quantize(amp * sinf(phase) + capture_noise(&seed));
            if (amp && !iq[2 * i] && !iq[2 * i + 1]) ++zeros;
        }
        CHECK(zeros > 3);
        bool gap = variant == 1 || variant == 3;
        if (gap) memset(iq + 2 * GAP, 0, 2 * LOST);
        lap_sig_params_t p;
        int est = variant == 3 ? lap_sig_estimate_level(iq, PAIRS, RATE, 2.0f, 18, &ws, &p) :
                                 lap_sig_estimate(iq, PAIRS, RATE, &ws, &p);
        CHECK(est == LAP_SIG_OK && p.mod == LAP_SIG_FSK);
        CHECK(fabsf(p.baud - 1200.0f) <= 24.0f);
        CHECK(fabsf(p.deviation_hz - 24000.0f) <= 2400.0f);
        lap_sig_msgs_t m = message_buffer();
        int got = est == LAP_SIG_OK ? lap_sig_demod(iq, PAIRS, RATE, &p, &ws, &m) : est;
        CHECK(got == 1);
        CHECK(m.nbit == BITS);
        unsigned errors = 0;
        for (unsigned k = 8; k < BITS - 8 && k < m.nbit; ++k) {
            unsigned start = (k * RATE + 1199u) / 1200u + EDGE;
            unsigned end = ((k + 1) * RATE + 1199u) / 1200u + EDGE;
            if (gap && start < GAP + LOST && end > GAP) continue;
            errors += m.bit[k] != bits[k];
        }
        printf("weak FSK %s: baud=%ld dev=%ld bits=%u errors=%u\n",
               names[variant], lroundf(p.baud), lroundf(p.deviation_hz), m.nbit, errors);
        CHECK(!errors);
    }
}

/* The RAW_Data in t433.sub encodes this sync and 64-byte payload. */
static void rtl_frame(uint8_t *bits)
{
    static const char payload[] = "LAKESHARK SEND TEST A";
    for (unsigned i = 0; i < 32; ++i) bits[i] = (uint8_t)(i & 1u);
    put_bits(bits + 32, 0x2dd42dd4u, 32);
    for (unsigned i = 0; i < 64; ++i)
        put_bits(bits + 64 + 8 * i, i < sizeof(payload) - 1 ? (uint8_t)payload[i] : '.', 8);
}

static void check_fsk_frame(uint32_t pairs, unsigned rate, unsigned baud,
                            const uint8_t *bits, unsigned n, float floor_power, float offset, float deviation)
{
    lap_sig_params_t p;
    lap_sig_msgs_t m = message_buffer();
    int est = lap_sig_estimate_floor(iq, pairs, rate, floor_power, &ws, &p);
    int got = est == LAP_SIG_OK ? lap_sig_demod(iq, pairs, rate, &p, &ws, &m) : est;
    unsigned matched = 0;
    for (unsigned j = 64; j < m.nbit && j < n; ++j) matched += m.bit[j] == bits[j];
    printf("FSK %u S/s %u Bd: baud=%.3f offset=%+.1f bits=%u payload=%u/%u\n",
           rate, baud, (double)p.baud, (double)p.offset_hz, m.nbit, matched, n - 64);
    CHECK(est == LAP_SIG_OK && p.mod == LAP_SIG_FSK && fabsf(p.baud - baud) <= 0.01f * baud);
    CHECK(fabsf(p.offset_hz - offset) < 1000.0f && fabsf(p.deviation_hz - deviation) < 2500.0f);
    CHECK(got == 1 && m.nbit == n && !memcmp(m.bit, bits, n));
}

static void test_rtl_file(const char *name)
{
    FILE *f = fopen(name, "rb");
    if (!f && errno == ENOENT) { printf("SKIP: no recording %s\n", name); return; }
    CHECK(f != NULL);
    if (!f) return;
    size_t bytes = fread(iq, 1, sizeof(iq), f);
    bool valid = fgetc(f) == EOF && !ferror(f) && bytes && bytes % 2 == 0;
    fclose(f);
    CHECK(valid);
    if (!valid) return;
    uint8_t bits[576];
    rtl_frame(bits);
    printf("Local capture %s\n", name);
    check_fsk_frame((uint32_t)(bytes / 2), RATE, 1200, bits, COUNT(bits), 1.7f, 750.0f, 23900.0f);
}

static void check_synthetic_fsk(const uint8_t *bits, unsigned n, unsigned rate, unsigned baud,
                                uint32_t seed, bool rtl_tail)
{
    unsigned edge = rate / 1000, carrier = (rate + baud / 2) / baud;
    unsigned start = edge + carrier;
    unsigned end = start + (uint32_t)(((uint64_t)n * rate + baud - 1) / baud);
    unsigned stop = end + (rtl_tail ? carrier / 2 : carrier);
    unsigned pairs = stop + (rtl_tail ? 12 * edge : edge);
    CHECK(pairs <= MAX_PAIRS);
    if (pairs > MAX_PAIRS) return;
    float phase = 0.0f, tail = 1.0f;
    for (unsigned i = 0; i < pairs; ++i) {
        if (rtl_tail && i >= stop) {
            /* The recording's quiet tail starts near (-3, -7) and decays
             * over about 4 ms. Its phase can be coherent below the RF gate. */
            iq[2 * i] = quantize(-3.0f * tail + uniform(&seed));
            iq[2 * i + 1] = quantize(-7.0f * tail + uniform(&seed));
            tail *= 0.999f;
            continue;
        }
        float hz = 750.0f;
        if (i >= start && i < end) {
            unsigned symbol = (uint32_t)((uint64_t)(i - start) * baud / rate);
            hz += bits[symbol] ? 23900.0f : -23900.0f;
        }
        phase += 2.0f * LAP_SIG_PI * hz / rate;
        if (phase > LAP_SIG_PI) phase -= 2.0f * LAP_SIG_PI;
        if (phase < -LAP_SIG_PI) phase += 2.0f * LAP_SIG_PI;
        /* Amplitude 74 and total I/Q noise power 1.7 give 35 dB SNR. */
        pair_at(i, phase, i >= edge && i < stop ? 74.0f : 0.0f, 1.6f, &seed);
    }
    check_fsk_frame(pairs, rate, baud, bits, n, 1.7f, 750.0f, 23900.0f);
}

static void test_fsk_rates(void)
{
    static const unsigned bauds[] = {300, 600, 1200, 2400, 4800, 9600, 19200, 38400, 50000};
    static const unsigned rates[] = {RATE, 576000}; /* LR2021 s0-250 and s0-576 */
    uint8_t bits[576];
    rtl_frame(bits);
    for (unsigned seed = 0; seed < 10; ++seed)
        check_synthetic_fsk(bits, COUNT(bits), RATE, 1200, 0xf512621u + seed, true);

    for (unsigned r = 0; r < COUNT(rates); ++r)
        for (unsigned b = 0; b < COUNT(bauds); ++b)
            check_synthetic_fsk(bits, 128, rates[r], bauds[b], 0xf512621u, false);

    /* RAW import reconstructs the positive-first preamble with no idle carrier. */
    for (unsigned i = 0; i < 32; ++i) bits[i] ^= 1u;
    uint32_t seed = 0x43392u;
    uint32_t pairs = burst(bits, COUNT(bits), LEAD, 1200.0f, LAP_SIG_FSK, 25000.0f, 0.0f, 35.0f, &seed);
    check_fsk_frame(pairs, RATE, 1200, bits, COUNT(bits), 0.0f, 0.0f, 25000.0f);
}

static void test_continuous(void)
{
    enum { SYMBOLS = 300, SPS = RATE / 1000u, PAIRS = SYMBOLS * SPS };
    const float offset = 10000.0f;
    uint32_t seed = 0x181b74d9u;
    uint8_t bits[SYMBOLS];
    make_frame(bits, SYMBOLS, 0xc510dae1u);
    bits[0] = bits[SYMBOLS - 1] = 0;
    for (uint32_t i = 0; i < PAIRS; ++i) {
        float phase = 2.0f * LAP_SIG_PI * offset / RATE * (float)(i % 25u);
        pair_at(i, phase, bits[i / SPS] ? 80.0f : 14.0f, 3.0f, &seed);
    }

    lap_sig_params_t p;
    int est = lap_sig_estimate(iq, PAIRS, RATE, &ws, &p);
    lap_sig_msgs_t m = message_buffer();
    int got = est == LAP_SIG_OK ? lap_sig_demod(iq, PAIRS, RATE, &p, &ws, &m) : est;
    printf("continuous ASK without floor: estimate=%d mod=%u baud=%.3f messages=%d bits=%u\n",
           est, p.mod, (double)p.baud, got, m.nbit);
    /* The legacy path mistakes the low level at both ends for OOK pauses. */
    CHECK(est == LAP_SIG_OK && p.mod == LAP_SIG_OOK && got == 1 && m.nbit < SYMBOLS);

    const float floor_power = 6.0f;
    est = lap_sig_estimate_floor(iq, PAIRS, RATE, floor_power, &ws, &p);
    m = message_buffer();
    got = est == LAP_SIG_OK ? lap_sig_demod(iq, PAIRS, RATE, &p, &ws, &m) : est;
    printf("continuous ASK with floor: estimate=%d mod=%u baud=%.3f noise=%u messages=%d bits=%u\n",
           est, p.mod, (double)p.baud, p.noise_sq, got, m.nbit);
    CHECK(est == LAP_SIG_OK && p.mod == LAP_SIG_ASK && fabsf(p.baud - 1000.0f) <= 50.0f);
    CHECK(p.segments == 1 && p.noise_sq > (uint32_t)floor_power);
    CHECK(got == 1 && m.nbit == SYMBOLS && !memcmp(m.bit, bits, SYMBOLS));
    CHECK(got == 1 && m.msg[0].start_pair == 0 && m.msg[0].end_pair == PAIRS);

    /* A measured quiet edge still wins over a plausible trigger reference. */
    uint32_t quiet_pairs = burst(bits, SYMBOLS, LEAD, 4800.0f, LAP_SIG_ASK, 0.0f, offset, 27.0f, &seed);
    lap_sig_params_t quiet;
    int quiet_est = lap_sig_estimate(iq, quiet_pairs, RATE, &ws, &quiet);
    est = lap_sig_estimate_floor(iq, quiet_pairs, RATE, floor_power, &ws, &p);
    CHECK(quiet_est == LAP_SIG_OK && est == quiet_est && p.noise_sq == quiet.noise_sq);
    CHECK(p.mod == quiet.mod && p.baud == quiet.baud);

    /* The no-edge BPSK capture needs the floor even without envelope transitions. */
    for (uint32_t i = 0; i < PAIRS; ++i) {
        float phase = 2.0f * LAP_SIG_PI * offset / RATE * (float)(i % 25u);
        pair_at(i, phase, bits[i / SPS] ? 80.0f : -80.0f, 3.0f, &seed);
    }
    est = lap_sig_estimate_floor(iq, PAIRS, RATE, floor_power, &ws, &p);
    m = message_buffer();
    got = est == LAP_SIG_OK ? lap_sig_demod(iq, PAIRS, RATE, &p, &ws, &m) : est;
    printf("continuous BPSK with floor: estimate=%d mod=%u baud=%.3f messages=%d bits=%u\n",
           est, p.mod, (double)p.baud, got, m.nbit);
    CHECK(est == LAP_SIG_OK && p.mod == LAP_SIG_PSK && fabsf(p.baud - 1000.0f) <= 50.0f);
    CHECK(p.segments == 1 && got == 1 && m.nbit == SYMBOLS);
    CHECK(fabsf(p.offset_hz - offset) < 1000.0f);
    if (m.nbit == SYMBOLS) {
        unsigned inverted = m.bit[0] ^ bits[0];
        for (unsigned i = 0; i < SYMBOLS; ++i) CHECK((m.bit[i] ^ bits[i]) == inverted);
    }

    for (uint32_t i = 0; i < PAIRS; ++i) {
        float phase = 2.0f * LAP_SIG_PI * offset / RATE * (float)(i % 25u);
        pair_at(i, phase, 80.0f, 3.0f, &seed);
    }
    est = lap_sig_estimate_floor(iq, PAIRS, RATE, floor_power, &ws, &p);
    m = message_buffer();
    got = est == LAP_SIG_OK && p.mod != LAP_SIG_CHIRP ? lap_sig_demod(iq, PAIRS, RATE, &p, &ws, &m) : est;
    printf("continuous unmodulated with floor: estimate=%d baud=%.3f messages=%u\n",
           est, (double)p.baud, m.nmsg);
    CHECK(est == LAP_SIG_EUNSURE || (est == LAP_SIG_OK && got == 0 && m.nmsg == 0));
    CHECK(!(p.have & LAP_SIG_HAVE_SPS) || p.sps >= 2.0f);
}

static void test_chirps(void)
{
    uint32_t seed = 0x74192f19u;
    for (unsigned c = 0; c < 2; ++c) {
        unsigned sf = c ? 9 : 7;
        float bw = c ? 62500.0f : 125000.0f;
        uint32_t period = (uint32_t)((float)(RATE << sf) / bw);
        uint32_t end = LEAD + (c ? 5 : 12) * period;
        float phase = 0.0f;
        for (uint32_t i = 0; i < end + LEAD; ++i) {
            bool active = i >= LEAD && i < end;
            if (active) {
                float frac = (float)((i - LEAD) % period) / (float)period;
                phase = fmodf(phase + 2.0f * LAP_SIG_PI * bw * (frac - 0.5f) / RATE, 2.0f * LAP_SIG_PI);
            }
            pair_at(i, phase, active ? 92.0f : 0.0f, 1.0f, &seed);
        }
        lap_sig_params_t p;
        CHECK(lap_sig_estimate(iq, end + LEAD, RATE, &ws, &p) == LAP_SIG_OK);
        printf("chirp %u/%g: mod=%u sf=%u bw=%g\n", sf, (double)bw, p.mod, p.chirp_sf, (double)p.chirp_bw_hz);
        CHECK(p.mod == LAP_SIG_CHIRP && p.chirp_sf == sf && p.chirp_bw_hz == bw && p.chirp_up);
    }
}

static void test_messages_tx(void)
{
    uint32_t seed = 0x2dae57a1u, at = LEAD;
    memset(iq, 0, sizeof(iq));
    for (unsigned i = 0; i < 3; ++i)
        at = burst(frame, FRAME, at, 9600.0f, LAP_SIG_FSK, 25000.0f, -9000.0f, 26.0f, &seed) + 2500u - LEAD;
    at -= 2500u - LEAD;
    lap_sig_params_t p;
    lap_sig_msgs_t m = message_buffer();
    CHECK(lap_sig_estimate(iq, at, RATE, &ws, &p) == LAP_SIG_OK);
    int got = lap_sig_demod(iq, at, RATE, &p, &ws, &m);
    CHECK(got == 3 && m.nbit == 3u * FRAME);
    for (unsigned i = 0; i < m.nmsg; ++i) {
        CHECK(m.msg[i].nbits == FRAME && !memcmp(frame, m.bit + m.msg[i].first_bit, FRAME));
        CHECK(m.msg[i].pause_pairs == (i < 2 ? 2500u : LEAD));
    }
    for (unsigned mod = LAP_SIG_OOK; mod <= LAP_SIG_FSK; mod += 2) {
        int n = lap_sig_modulate(frame, FRAME, (uint8_t)mod, 3840.0f, 20000.0f, RATE, 95, 750, iq, MAX_PAIRS);
        CHECK(n > 0);
        if (n > 0) check_burst(mod == LAP_SIG_OOK ? "OOK TX round trip" : "FSK TX round trip",
                               (uint32_t)n, mod, 3840.0f, frame, FRAME, 0.0f, mod == LAP_SIG_FSK ? 20000.0f : 0.0f, false);
    }
}

/* The quick checksum search finds what trying every start in turn finds: a
   1 KB workspace is too small for it on messages this long. */
static void test_checksum_search(void)
{
    enum { MSGS = 11 };
    static uint8_t all[MSGS * 1200];
    lap_sig_msg_t msg[MSGS];
    uint32_t seed = 0x71c2a905u;
    unsigned found = 0;
    for (unsigned kind = 0; kind < LAP_SIG_NCRC; ++kind) {
        const unsigned order = LAP_SIG_CRCS[kind].order, start = prng(&seed) % 64u, trash = prng(&seed) % 7u;
        lap_sig_msgs_t m = {msg, MSGS, MSGS, all, 0, sizeof(all), NULL};
        for (unsigned i = 0; i < MSGS; ++i) {
            uint8_t *b = all + m.nbit;
            unsigned n = 0, bits = 1060u + (prng(&seed) >> 24) % 60u;
            for (; n < bits; ++n) b[n] = (uint8_t)(prng(&seed) >> 31);
            n += put_bits(b + n, lap_sig_crc(LAP_SIG_CRCS + kind, b + start, n - start), order);
            for (unsigned k = 0; k < trash; ++k) b[n++] = (uint8_t)(prng(&seed) >> 31);
            if (i == kind % MSGS) b[start + 100] ^= 1u;     /* one in ten may miss */
            msg[i] = (lap_sig_msg_t){m.nbit, n, 0, 0, 0, 0, 0};
            m.nbit += n;
        }
        lap_sig_field_t quick[8], plain[8];
        memset(quick, 0, sizeof(quick));
        memset(plain, 0, sizeof(plain));
        lap_sig_ws_t small = {ws.buf, 1024};
        int a = lap_sig_find_fields(&m, &ws, quick, COUNT(quick)), b = lap_sig_find_fields(&m, &small, plain, COUNT(plain));
        CHECK(a == b && !memcmp(quick, plain, sizeof(quick)));
        for (int k = 0; k < a; ++k)
            found += quick[k].type == LAP_SIG_F_CHECKSUM && quick[k].crc == (int)kind;
    }
    CHECK(found == LAP_SIG_NCRC);
}

static void test_fields(void)
{
    uint8_t all[6000];
    lap_sig_msg_t msg[12];
    static const unsigned sizes[] = {2,0,20,1,9,6,12,3,14,4,17,5};
    for (unsigned kind = 4; kind <= 7; kind += 3) {
        lap_sig_msgs_t m = {msg, COUNT(msg), COUNT(msg), all, 0, sizeof(all), NULL};
        uint32_t seed = 0x3ca6db80u;
        for (unsigned i = 0; i < COUNT(msg); ++i) {
            uint8_t *b = all + m.nbit;
            unsigned n = 0;
            for (; n < 32; ++n) b[n] = (uint8_t)((n & 1u) == 0);
            n += put_bits(b + n, 0x2dd4, 16);
            n += put_bits(b + n, sizes[i], 8);
            n += put_bits(b + n, 0x40fb + i, 16);
            n += put_bits(b + n, 0x5ac3, 16);
            for (unsigned k = 0; k < sizes[i]; ++k) n += put_bits(b + n, prng(&seed) >> 24, 8);
            uint32_t crc = lap_sig_crc(LAP_SIG_CRCS + kind, b + 48, n - 48);
            n += put_bits(b + n, crc, LAP_SIG_CRCS[kind].order);
            msg[i] = (lap_sig_msg_t){m.nbit, n, 0, 0, 0, 0, 0};
            m.nbit += n;
        }
        lap_sig_field_t f[8];
        int n = lap_sig_find_fields(&m, &ws, f, COUNT(f));
        CHECK(n == 5);
        if (n == 5) {
            for (int k = 0; k < n; ++k) printf("field %u [%u,%u) crc=%d\n", f[k].type, f[k].start, f[k].end, f[k].crc);
            CHECK(f[0].type == LAP_SIG_F_PREAMBLE && f[0].start == 0 && f[0].end == 32);
            CHECK(f[1].type == LAP_SIG_F_SYNC && f[1].start == 32 && f[1].end == 48);
            CHECK(f[2].type == LAP_SIG_F_LENGTH && f[2].start == 48 && f[2].end == 56);
            CHECK(f[3].type == LAP_SIG_F_SEQ && f[3].start == 56 && f[3].end == 72);
            CHECK(lap_sig_field_value(&m, 10, f + 3) == 0x4105);
            CHECK(f[4].type == LAP_SIG_F_CHECKSUM && f[4].crc == (int)kind &&
                  f[4].data_start == 48 && f[4].start == msg[0].nbits - LAP_SIG_CRCS[kind].order &&
                  f[4].data_end == f[4].start && f[4].end == msg[0].nbits);
        }
    }
    uint8_t b[32], pat[4], diff[12], packed[3];
    char hex[8], ascii[8];
    put_bits(b, 0x4121, 16);
    CHECK(lap_sig_hex(b, 13, hex, sizeof(hex)) == 4 && !strcmp(hex, "4120"));
    CHECK(lap_sig_ascii(b, 16, ascii, sizeof(ascii)) == 2 && !strcmp(ascii, "A!"));
    CHECK(lap_sig_pack(b, 13, packed, sizeof(packed)) == 2 && packed[0] == 0x41 && packed[1] == 0x20);
    text_bits(b, "10110000101101");
    text_bits(pat, "1011");
    msg[0] = (lap_sig_msg_t){0, 6, 0, 0, 0, 0, 0};
    msg[1] = (lap_sig_msg_t){6, 8, 0, 0, 0, 0, 0};
    lap_sig_msgs_t m = {msg, 2, COUNT(msg), b, 14, sizeof(b), NULL};
    uint32_t off[2];
    CHECK(lap_sig_align(&m, pat, 4, off) == 2 && off[0] == 2 && off[1] == 0);
    CHECK(lap_sig_diff(&m, 0, 1, off, diff, sizeof(diff)) == 8 && diff[7] == 1 && !diff[0]);
}


static void test_manual_and_trace(void)
{
    uint8_t input[8];
    text_bits(input, "00100111");
    const unsigned amps[] = {20, 40, 70, 105};
    memset(iq, 0, 128);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned symbol = 2u * input[2 * i] + input[2 * i + 1];
        for (unsigned j = 0; j < 8; ++j) iq[2 * (8 + i * 8 + j)] = (int8_t)amps[symbol];
    }
    lap_sig_params_t p = {0};
    p.mod = LAP_SIG_ASK;
    p.bits_per_symbol = 2;
    p.center = 55 * 181;
    p.center_spacing = 27 * 181;
    p.sps = 8.0f;
    p.pause_symbols = 8;
    lap_sig_msgs_t m = message_buffer();
    CHECK(lap_sig_demod(iq, 64, RATE, &p, &ws, &m) == 1);
    CHECK(m.nbit == 8 && !memcmp(m.bit, input, 8));
    CHECK(m.nmsg == 1 && m.msg[0].start_pair == 8 && m.msg[0].end_pair == 40 && m.msg[0].pause_pairs == 24);
    for (unsigned i = 0; i < 8; ++i) CHECK(m.bit_pair[i] == 8u + 4u * i);
    int16_t lo[8], hi[8], v[64];
    CHECK(lap_sig_trace(iq, 0, 64, LAP_SIG_TRACE_ENV, NULL, 8, lo, hi) == 8);
    CHECK(lo[0] == 0 && hi[0] == 0 && lo[4] == hi[4] && hi[4] > hi[3]);
    p.mod = LAP_SIG_PSK;
    p.bits_per_symbol = 1;
    lap_sig_demod_values(iq, 64, &p, v);
    CHECK(lap_sig_trace(iq, 12, 20, LAP_SIG_TRACE_DEMOD, &p, 8, lo, hi) == 8);
    CHECK(!memcmp(v + 12, lo, sizeof(lo)) && !memcmp(lo, hi, sizeof(lo)));
    p.mod = LAP_SIG_FSK;
    p.have = LAP_SIG_HAVE_MOD | LAP_SIG_HAVE_SPS | LAP_SIG_HAVE_FSK;
    p.baud = 9600.1f;
    p.deviation_hz = 18000.1f;
    p.offset_hz = -30000.1f;
    uint32_t baud, dev;
    uint64_t hz;
    uint8_t mode;
    CHECK(lap_sig_tx_settings(&p, 915000000u, &mode, &baud, &dev, &hz) == LAP_SIG_OK);
    CHECK(mode == 1 && baud == 9600 && dev == 18000 && hz == 914970000u);
}

static void test_addresses(void)
{
    uint8_t data[4 * 48], who[] = {0, 1, 0, 1};
    lap_sig_msg_t msg[4] = {{0}};
    for (unsigned i = 0; i < COUNT(msg); ++i) {
        uint8_t *b = data + i * 48;
        msg[i].first_bit = i * 48;
        msg[i].nbits = 48;
        put_bits(b, 0xaaaa, 16);
        put_bits(b + 16, 0x4d, 8);
        put_bits(b + 24, who[i] ? 0xb2 : 0x39, 8);
        put_bits(b + 32, who[i] ? 0x39 : 0xb2, 8);
        put_bits(b + 40, i, 8);
    }
    lap_sig_msgs_t m = {msg, COUNT(msg), COUNT(msg), data, sizeof(data), sizeof(data), NULL};
    lap_sig_field_t f[2];
    CHECK(lap_sig_find_addresses(&m, who, &ws, f, COUNT(f)) == 2);
    CHECK(f[0].type == LAP_SIG_F_SRC && f[0].start == 24 && f[0].end == 32);
    CHECK(f[1].type == LAP_SIG_F_DST && f[1].start == 32 && f[1].end == 40);
}

static void test_scratch(void)
{
    union { uint64_t align; uint8_t bytes[32]; } guard;
    memset(&guard, 0xa5, sizeof(guard));
    lap_sig_ws_t short_ws = {guard.bytes, 16};
    lap_sig_params_t p = {0};
    lap_sig_msgs_t m = message_buffer();
    CHECK(lap_sig_estimate(iq, 64, RATE, &short_ws, &p) == LAP_SIG_ESPACE);
    p.mod = LAP_SIG_OOK;
    p.bits_per_symbol = 1;
    p.sps = 8.0f;
    CHECK(lap_sig_demod(iq, 64, RATE, &p, &short_ws, &m) == LAP_SIG_ESPACE);
    for (unsigned i = 0; i < sizeof(guard.bytes); ++i) CHECK(guard.bytes[i] == 0xa5);
    memset(iq, 0, 128);
    CHECK(lap_sig_estimate(iq, 64, RATE, &ws, &p) == LAP_SIG_ENOSIGNAL);
}

/* A CC1101 beacon through the SX1262's one-bit receiver, as DISSECT cut it:
   2,400 baud, sync D391 D391, payload 01 01 00 01, CRC. Its carrier starts
   before the data and its tones are not even, so the runs are 46 and 58. */
static void test_uneven_capture(const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", LAP_SIG_FIXTURES, name);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return;
    uint32_t n = (uint32_t)(fread(iq, 1, sizeof(iq), f) / 2);
    fclose(f);
    uint8_t want[80];
    unsigned bits = put_bits(want, 0xD391D391u, 32);
    bits += put_bits(want + bits, 0x01010001u, 32);
    bits += put_bits(want + bits, 0x9435u, 16);
    uint64_t power = 0;
    for (uint32_t i = 0; i < n; ++i) power += lap_sig_power(iq, i);
    float level = (float)power / (float)n, floor = 14.94f;      /* -30.4 dBFS */
    uint32_t threshold = level < 16.0f * floor ? (uint32_t)sqrtf(floor * level) : 0;
    lap_sig_params_t p;
    int r = lap_sig_estimate_level(iq, n, 125000, floor, threshold, &ws, &p);
    printf("%s: baud %.1f\n", name, (double)p.baud);
    CHECK(r == LAP_SIG_OK && p.mod == LAP_SIG_FSK && fabsf(p.baud - 2400.0f) < 12.0f);
    if (r != LAP_SIG_OK) return;
    lap_sig_msgs_t m = {rows, 0, COUNT(rows), decoded, 0, COUNT(decoded), bit_pair};
    CHECK(lap_sig_demod(iq, n, 125000, &p, &ws, &m) > 0);
    CHECK(lap_sig_find_pattern(decoded, m.nbit, want, bits) != UINT32_MAX);
}

/* An on/off remote at the tuned frequency of a one-bit receiver: 24 bits of
   A5C3E1 as 1:3 and 3:1 pulses of 350 us. The strength swings between 28 and
   70 inside a pulse, so slicing halfway up cuts every pulse to pieces. */
static void test_swinging_remote(const char *name, unsigned frames)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", LAP_SIG_FIXTURES, name);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return;
    uint32_t n = (uint32_t)(fread(iq, 1, sizeof(iq), f) / 2);
    fclose(f);
    uint8_t want[96];
    for (unsigned i = 0; i < 24; ++i) put_bits(want + 4 * i, 0xA5C3E1u >> (23 - i) & 1u ? 0xEu : 0x8u, 4);
    lap_sig_params_t p;
    int r = lap_sig_estimate_level(iq, n, 125000, 20.2f, 0, &ws, &p);
    printf("%s: baud %.1f\n", name, (double)p.baud);
    CHECK(r == LAP_SIG_OK && p.mod == LAP_SIG_OOK && fabsf(p.baud - 2857.0f) < 30.0f);
    if (r != LAP_SIG_OK) return;
    lap_sig_msgs_t m = {rows, 0, COUNT(rows), decoded, 0, COUNT(decoded), bit_pair};
    CHECK(lap_sig_demod(iq, n, 125000, &p, &ws, &m) > 0);
    unsigned found = 0;
    for (uint32_t at = 0; at + 96 <= m.nbit; ++at) found += !memcmp(decoded + at, want, 96);
    CHECK(found == frames);
}

/* 24 bits of a code as 1:3 and 3:1 pulses of 350 us, as boards kept them off
   the air. Sent by another board a metre away, its leftover carrier fills the
   spaces: a one-bit receiver brings that up to the strength of the marks and
   only the phase tells them apart, each mark coming up either way round. A
   linear one has it 12 to 20 dB down. And sent by something that does switch
   off. All of it is on/off keying. */
static void test_keyed_capture(const char *name, unsigned rate, float floor, uint32_t code, unsigned frames)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", LAP_SIG_FIXTURES, name);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (!f) return;
    uint32_t n = (uint32_t)(fread(iq, 1, sizeof(iq), f) / 2);
    fclose(f);
    uint8_t want[97];
    for (unsigned i = 0; i < 24; ++i) put_bits(want + 4 * i, code >> (23 - i) & 1u ? 0xEu : 0x8u, 4);
    want[96] = 1;
    lap_sig_params_t p;
    int r = lap_sig_estimate_floor(iq, n, rate, floor, &ws, &p);
    lap_sig_msgs_t m = {rows, 0, COUNT(rows), decoded, 0, COUNT(decoded), bit_pair};
    unsigned found = 0;
    if (r == LAP_SIG_OK && lap_sig_demod(iq, n, rate, &p, &ws, &m) > 0)
        for (unsigned k = 0; k < m.nmsg; ++k)
            found += rows[k].nbits == 97 && !memcmp(decoded + rows[k].first_bit, want, 97);
    printf("%s: type %u baud %.1f frames %u\n", name, p.mod, (double)p.baud, found);
    CHECK(r == LAP_SIG_OK && p.mod == LAP_SIG_OOK && fabsf(p.baud - 2857.0f) < 30.0f);
    CHECK(found == frames);
}

/* What was sent is known and the receiver is overloaded: the slicing for that
   clock is found, and a clock that is not there is not. */
static void test_known_clock(void)
{
    const uint32_t lead = 2500, n = 2u * lead + 6u * 128u * 175u / 2u;
    float loop[2] = {0.0f, 0.0f}, phase = 1.0f;
    uint8_t want[97];
    uint32_t seed = 11;
    for (unsigned i = 0; i < 24; ++i) put_bits(want + 4 * i, 0xA5C3F0u >> (23 - i) & 1u ? 0xEu : 0x8u, 4);
    want[96] = 1;
    for (uint32_t i = 0; i < n; ++i) {
        const bool on = i >= lead && i < n - lead;
        const uint32_t chip = on ? (i - lead) * 2u / 175u % 128u : 127u;
        /* Marks 10 times over the top, the leftover carrier 20 dB under them. */
        const float size = tanhf(!on ? 0.0f : chip < 97 && want[chip] ? 10.0f : 1.0f) * 90.0f;
        phase -= 2.0f * LAP_SIG_PI * 198.0f / 250000.0f;
        const float x[2] = {size * cosf(phase), size * sinf(phase)};
        for (unsigned k = 0; k < 2; ++k) {
            loop[k] += (x[k] - loop[k]) / 250.0f;
            iq[2u * i + k] = quantize(x[k] - 0.5f * loop[k] + 1.5f * uniform(&seed));
        }
    }
    lap_sig_params_t p = {.mod = LAP_SIG_OOK, .sps = 250000.0f / 2860.0f, .baud = 2860.0f, .bits_per_symbol = 1, .pause_symbols = 8};
    CHECK(lap_sig_estimate_known(iq, n, 250000, 0.4f, &ws, &p) == LAP_SIG_OK);
    CHECK(p.mod == LAP_SIG_OOK && fabsf(p.baud - 2857.1f) < 6.0f);
    lap_sig_msgs_t m = {rows, 0, COUNT(rows), decoded, 0, COUNT(decoded), bit_pair};
    CHECK(lap_sig_demod(iq, n, 250000, &p, &ws, &m) > 0);
    unsigned found = 0;
    for (unsigned k = 0; k < m.nmsg; ++k)
        found += rows[k].nbits >= 97 && !memcmp(decoded + rows[k].first_bit, want, 97);
    printf("known clock, overloaded: baud %.1f frames %u\n", (double)p.baud, found);
    CHECK(found == 6);
    p.sps = 250000.0f / 2400.0f;
    p.baud = 2400.0f;
    CHECK(lap_sig_estimate_known(iq, n, 250000, 0.4f, &ws, &p) == LAP_SIG_EUNSURE && fabsf(p.baud - 2400.0f) < 0.1f);
    p.sps = 0.0f;
    CHECK(lap_sig_estimate_known(iq, n, 250000, 0.4f, &ws, &p) == LAP_SIG_EINVAL);
}

/* Two tones with quiet either side: the quiet is not on/off keying. The
   noise is bell-shaped, like a receiver's: its peaks look like short pulses. */
static void test_fsk_between_silence(void)
{
    unsigned good = 0;
    for (uint32_t trial = 1; trial <= 8; ++trial) {
        uint32_t seed = 7919u * trial;
        float phase = 0.0f;
        uint8_t bits[128];
        for (unsigned i = 0; i < 32; ++i) bits[i] = i & 1u;
        for (unsigned i = 32; i < 128; ++i) {
            seed = seed * 1664525u + 1013904223u;
            bits[i] = (uint8_t)(seed >> 31);
        }
        const uint32_t start = 700, end = start + 128 * 26, n = end + 900;
        for (uint32_t i = 0; i < n; ++i) {
            const bool on = i >= start && i < end;
            if (on) phase += (bits[(i - start) / 26] ? 1.0f : -1.0f) * 2.0f * LAP_SIG_PI * 4400.0f / 125000.0f;
            float x[2] = {on ? 15.4f * cosf(phase) : 0.0f, on ? 15.4f * sinf(phase) : 0.0f};
            for (unsigned k = 0; k < 12; ++k) x[k & 1u] += 1.93f * uniform(&seed);
            iq[2u * i] = quantize(x[0]);
            iq[2u * i + 1] = quantize(x[1]);
        }
        lap_sig_params_t p;
        int r = lap_sig_estimate_level(iq, n, 125000, 14.94f, 50, &ws, &p);
        good += r == LAP_SIG_OK && p.mod == LAP_SIG_FSK && fabsf(p.baud - 4807.7f) < 34.0f;
    }
    printf("FSK between silence: %u of 8\n", good);
    CHECK(good >= 7);
}

/* The same signal through three kinds of receiver. One that keeps only signs
   (SX1262) leaves half the strength and a ringing phase in the spaces. One that
   levels its I/Q (LR2021) brings them up to 6 dB under the marks within 90 us.
   A linear one (RTL-SDR) leaves them quiet. */
enum { RX_SIGNS, RX_LEVELLED, RX_LINEAR, RX_KINDS };
enum { AIR_REMOTE, AIR_BPSK, AIR_FSK, AIR_CARRIER, AIR_LEAKY, AIR_KINDS };
enum { REMOTE_BITS = 32, REMOTE_UNITS = 4 * REMOTE_BITS + 1, REMOTE_GAP = 17 };

static float bell(uint32_t *seed)
{
    float x = 0.0f;
    for (unsigned k = 0; k < 6; ++k) x += uniform(seed);
    return x * 0.7071f;
}

static uint32_t receive(unsigned rx, unsigned air, float snr_db, const uint8_t *unit, uint32_t seed,
                        uint32_t *rate, float *floor_power, uint32_t *noise_given)
{
    const unsigned out_rate = rx == RX_SIGNS ? 125000u : 250000u, sub = rx == RX_SIGNS ? 8 : 2;
    const float dt = 1.0f / (float)(out_rate * sub);
    const uint32_t lead = out_rate / 100u, on = out_rate / 2500u * (2u * REMOTE_UNITS + REMOTE_GAP), pairs = lead + on + out_rate / 80u;
    const float strong = powf(10.0f, snr_db / 20.0f) * 1.414f;
    /* Filtered noise is not white any more: what it leaves in a space turns
       over now and then, as a reversal would. */
    const float pole = expf(-2.0f * LAP_SIG_PI * 75000.0f * dt), fresh = sqrtf(1.0f - pole * pole);
    const float follow = 1.0f - expf(-1.0f / (22e-6f * (float)out_rate));
    float phase = 0.4f, nre = 0.0f, nim = 0.0f, gain = 0.0f;
    float sum[2] = {0.0f, 0.0f}, count[2] = {0.0f, 0.0f};
    /* A sender that does not switch off: 25 dB under, at a phase of its own,
       and every mark comes up either way round. */
    const float leak = air == AIR_LEAKY ? strong * 0.056f : 0.0f, apart = 1.0f + 0.35f * (float)(seed % 4u);
    bool was = false;
    float way = 1.0f;
    for (uint32_t i = 0; i < pairs; ++i) {
        float re = 0.0f, im = 0.0f;
        bool mark = false;
        for (unsigned k = 0; k < sub; ++k) {
            const float t = ((float)i - (float)lead + (float)k / (float)sub) / (float)out_rate;
            bool keyed = i >= lead && i < lead + on;
            float hz = 10700.0f, sign = 1.0f;
            const bool sending = keyed && (uint32_t)(t * 2500.0f) % (REMOTE_UNITS + REMOTE_GAP) < REMOTE_UNITS;
            if (air == AIR_REMOTE || air == AIR_LEAKY) keyed = keyed && unit[(uint32_t)(t * 2500.0f) % (REMOTE_UNITS + REMOTE_GAP)];
            if (air == AIR_BPSK && keyed) sign = frame[(uint32_t)(t * 5000.0f) % FRAME] ? 1.0f : -1.0f;
            if (air == AIR_FSK && keyed) hz += frame[(uint32_t)(t * 2400.0f) % FRAME] ? 15000.0f : -15000.0f;
            phase = fmodf(phase + 2.0f * LAP_SIG_PI * hz * dt, 2.0f * LAP_SIG_PI);
            nre = pole * nre + fresh * bell(&seed);
            nim = pole * nim + fresh * bell(&seed);
            if (air == AIR_LEAKY && keyed && !was) way = uniform(&seed) < 0.0f ? -1.0f : 1.0f;
            was = keyed;
            const float a = keyed ? strong * sign * way : sending ? leak : 0.0f, turned = keyed ? phase : phase + apart;
            const float x = a * cosf(turned) + nre, y = a * sinf(turned) + nim;
            re += rx == RX_SIGNS ? (x > 0.0f ? 1.0f : -1.0f) : x;
            im += rx == RX_SIGNS ? (y > 0.0f ? 1.0f : -1.0f) : y;
            mark = keyed;
        }
        float scale = (rx == RX_SIGNS ? 24.0f : 1.0f) / (float)sub;
        if (rx == RX_LEVELLED) {
            const float want = mark ? 45.0f / strong : 15.0f;
            gain = gain > 0.0f ? gain * powf(want / gain, follow) : want;
            scale *= gain;
        } else if (rx == RX_LINEAR) scale *= 90.0f / strong < 2.0f ? 90.0f / strong : 2.0f;
        iq[2u * i] = quantize(re * scale);
        iq[2u * i + 1u] = quantize(im * scale);
        const unsigned side = i >= lead && i < lead + on && ((air != AIR_REMOTE && air != AIR_LEAKY) || mark);
        if (!side && i >= lead) continue;
        sum[side] += (float)(iq[2u * i] * iq[2u * i] + iq[2u * i + 1u] * iq[2u * i + 1u]);
        count[side] += 1.0f;
    }
    /* What DISSECT hands over: the air before the burst, and for one that
       barely stands out of it a level between the two. */
    const float level = sum[1] / count[1];
    *floor_power = sum[0] / count[0];
    *noise_given = level >= 2.0f * *floor_power && level < 16.0f * *floor_power ? (uint32_t)sqrtf(*floor_power * level) : 0;
    *rate = out_rate;
    return pairs;
}

/* A light remote as an RTL-SDR read it: 32 bits of 400 us on and 1200 off or the
   other way round, a closing pulse, 10.7 kHz off, and the frame sent again. */
static void test_receivers(void)
{
    static const char *const rx_name[] = {"signs", "levelled", "linear"};
    static const char *const air_name[] = {"remote", "BPSK 5000", "FSK 2400", "carrier", "leaky remote"};
    static const float snr[] = {20.0f, 30.0f, 40.0f};
    enum { EACH = 4, ALL = EACH * COUNT(snr) };
    uint8_t unit[REMOTE_UNITS + REMOTE_GAP] = {0};
    uint32_t code = 0xb3a5c70eu;
    for (unsigned b = 0; b < REMOTE_BITS; ++b)
        for (unsigned k = 0; k < 4; ++k)
            unit[4u * b + k] = k == 0 || (k < 3 && (code >> (REMOTE_BITS - 1u - b) & 1u));
    unit[REMOTE_UNITS - 1] = 1;
    make_frame(frame, FRAME, 0x5a71u);
    for (unsigned rx = 0; rx < RX_KINDS; ++rx) for (unsigned air = 0; air < AIR_KINDS; ++air) {
        unsigned named[6] = {0}, right = 0, read = 0;
        for (unsigned trial = 0; trial < ALL; ++trial) {
            static const float bauds[] = {2500.0f, 5000.0f, 2400.0f, 0.0f, 2500.0f};
            uint32_t rate, given;
            float floor_power;
            const uint32_t n = receive(rx, air, snr[trial / EACH], unit, 7919u * (trial + 1u), &rate, &floor_power, &given);
            lap_sig_params_t p;
            const int r = lap_sig_estimate_level(iq, n, rate, floor_power, given, &ws, &p);
            if (r != LAP_SIG_OK || p.mod > LAP_SIG_CHIRP) { ++named[0]; continue; }
            ++named[p.mod];
            right += fabsf(p.baud - bauds[air]) < 0.01f * bauds[air];
            if (air != AIR_REMOTE && air != AIR_LEAKY) continue;
            lap_sig_msgs_t m = message_buffer();
            CHECK(lap_sig_demod(iq, n, rate, &p, &ws, &m) > 0);
            unsigned frames = 0;
            for (unsigned k = 0; k < m.nmsg; ++k)
                frames += rows[k].nbits == REMOTE_UNITS && !memcmp(decoded + rows[k].first_bit, unit, REMOTE_UNITS);
            read += frames == 2;
        }
        printf("%s, %s: none %u OOK %u ASK %u FSK %u PSK %u, rate %u, frames %u of %u\n", rx_name[rx], air_name[air],
               named[0], named[LAP_SIG_OOK], named[LAP_SIG_ASK], named[LAP_SIG_FSK], named[LAP_SIG_PSK], right, read, ALL);
        if (air == AIR_REMOTE) CHECK(named[LAP_SIG_OOK] == ALL && right == ALL && read == ALL);
        /* A one-bit receiver loses it where the leak is a few dB over the noise. */
        if (air == AIR_LEAKY) CHECK(named[LAP_SIG_OOK] >= (rx == RX_LINEAR ? ALL : rx == RX_SIGNS ? 7u : 10u));
        if (air == AIR_LEAKY && rx == RX_LINEAR) CHECK(right == ALL && read == ALL);
        if (air == AIR_BPSK) CHECK(named[LAP_SIG_PSK] == ALL && right == ALL);
        if (air == AIR_FSK) CHECK(named[LAP_SIG_FSK] == ALL && right == ALL);
        if (air == AIR_CARRIER) CHECK(named[LAP_SIG_PSK] == 0 && named[LAP_SIG_OOK] == 0);
    }
}

/* A long capture measured in slices: the same answer as in one go, also when
   an earlier measurement was given up half way in the same workspace. */
static void test_sliced(void)
{
    static const uint32_t lengths[] = {900, 8000, 56000, 250000};
    for (unsigned k = 0; k < COUNT(lengths); ++k) for (unsigned ook = 0; ook < 2; ++ook) {
        const uint32_t n = lengths[k];
        uint32_t seed = 77 + k;
        float phase = 0.0f;
        unsigned bit = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (i % 52 == 0) bit = uniform(&seed) > 0.0f;
            const bool on = i >= n / 16 && i < n - n / 16;
            phase += (bit ? 1.0f : -1.0f) * (ook ? 0.0f : 2.0f * LAP_SIG_PI * 3400.0f / 125000.0f);
            const float amp = on && (!ook || bit) ? 40.0f : 0.0f;
            iq[2u * i] = quantize(amp * cosf(phase) + 3.0f * uniform(&seed));
            iq[2u * i + 1] = quantize(amp * sinf(phase) + 3.0f * uniform(&seed));
        }
        lap_sig_params_t whole, sliced, untouched;
        const int want = lap_sig_estimate_floor(iq, n, 125000, 6.0f, &ws, &whole);
        CHECK(want == LAP_SIG_OK && whole.mod == (ook ? LAP_SIG_OOK : LAP_SIG_FSK));
        /* a handful of symbols has no speed worth checking */
        if (n >= 56000) CHECK(fabsf(whole.baud - 125000.0f / 52.0f) < 12.0f);
        memset(&sliced, 0x5a, sizeof(sliced));
        memcpy(&untouched, &sliced, sizeof(sliced));
        CHECK(lap_sig_estimate_begin(iq, n, 125000, 6.0f, 0, &ws) == LAP_SIG_OK);
        for (unsigned i = 0; i < 5; ++i) CHECK(lap_sig_estimate_step(&ws, n, &sliced) == LAP_SIG_MORE);
        CHECK(!memcmp(&sliced, &untouched, sizeof(sliced)));
        CHECK(lap_sig_estimate_begin(iq, n, 125000, 6.0f, 0, &ws) == LAP_SIG_OK);
        unsigned steps = 1;
        int r;
        while ((r = lap_sig_estimate_step(&ws, n, &sliced)) == LAP_SIG_MORE && steps < 1000) ++steps;
        CHECK(r == want && !memcmp(&sliced, &whole, sizeof(whole)));
        CHECK(steps >= 10 && steps < 200);
    }
    CHECK(lap_sig_estimate_begin(iq, 0, 125000, 0.0f, 0, &ws) == LAP_SIG_EINVAL);
    CHECK(lap_sig_estimate_step(NULL, 64, NULL) == LAP_SIG_EINVAL);
}

int main(int argc, char **argv)
{
    test_urh_integers();
    test_crc();
    test_coding();
    test_bursts();
    test_low_level_fsk();
    test_fsk_rates();
    test_uneven_capture("cc1101-fsk-ch1-t1-strong.iq");
    test_uneven_capture("cc1101-fsk-ch1-t1-weak.iq");
    test_swinging_remote("ook-remote-swing-short.iq", 1);
    test_swinging_remote("ook-remote-swing-long.iq", 2);
    test_keyed_capture("ook-signs-leak-a.iq", 125000, 14.94f, 0xA5C3F0u, 3);
    test_keyed_capture("ook-signs-leak-b.iq", 125000, 14.94f, 0xA5C3F0u, 3);
    test_keyed_capture("ook-signs-leak-c.iq", 125000, 14.94f, 0xA5C3F0u, 3);
    test_keyed_capture("ook-signs-off.iq", 125000, 14.94f, 0xA5C3F0u, 2);
    test_keyed_capture("ook-linear-tail.iq", 250000, 0.43f, 0xA5C3E1u, 2);
    test_keyed_capture("ook-linear-off.iq", 250000, 0.51f, 0xA5C3F0u, 5);
    test_known_clock();
    test_fsk_between_silence();
    test_receivers();
    if (argc > 1) test_rtl_file(argv[1]);
    test_continuous();
    test_chirps();
    test_messages_tx();
    test_fields();
    test_checksum_search();
    test_manual_and_trace();
    test_addresses();
    test_scratch();
    test_sliced();
    printf("lap_sig: %u failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
