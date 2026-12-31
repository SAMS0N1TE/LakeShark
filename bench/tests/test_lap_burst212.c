/* Test the production radio worker without board hardware. */
#define main phase1_unused_main
#include "test_lap_phase1.c"
#undef main
#include "ls_lap_radio_io.h"
#include "burst_trig.h"
#include "ls_lap_burst.h"
#include "bits_mod.h"
#include <math.h>

#define FIELD(type, member, offset) _Static_assert(offsetof(type, member) == offset, #member)
_Static_assert(sizeof(lap_burst_config_t) == 80, "burst config ABI");
FIELD(lap_burst_config_t, center_hz, 8);
FIELD(lap_burst_config_t, min_us, 36);
FIELD(lap_burst_config_t, file, 44);
_Static_assert(sizeof(lap_burst_status_t) == 96, "burst status ABI");
FIELD(lap_burst_status_t, center_hz, 16);
FIELD(lap_burst_status_t, floor_tenths_dbfs, 36);
FIELD(lap_burst_status_t, why, 60);
_Static_assert(sizeof(lap_burst_meta_t) == 56, "burst meta ABI");
FIELD(lap_burst_meta_t, start_us, 8);
FIELD(lap_burst_meta_t, trigger_pair, 32);
FIELD(lap_burst_meta_t, tx, 48);
_Static_assert(sizeof(lap_bits_config_t) == 40, "bits config ABI");
FIELD(lap_bits_config_t, frequency_hz, 8);
FIELD(lap_bits_config_t, modulation, 24);
FIELD(lap_bits_config_t, nbits, 32);
_Static_assert(sizeof(lap_bits_result_t) == 40, "bits result ABI");
FIELD(lap_bits_result_t, lead_bits, 6);
FIELD(lap_bits_result_t, frequency_millihz, 8);
FIELD(lap_bits_result_t, start_us, 24);

static burst_trig_event_t event;
static unsigned emitted;
static int window(void *ctx, uint64_t us) {
    (void)ctx;
    return us >= 6000 && us <= 6500 ? 17 : 0;
}
static bool emit(void *ctx, const burst_trig_event_t *metadata, const int8_t *iq) {
    (void)ctx;
    assert(iq[0] == -1);
    event = *metadata;
    ++emitted;
    return true;
}
static void tone(int8_t *iq, unsigned pairs, int amp) {
    for (unsigned n = 0; n < pairs; ++n) {
        iq[2 * n] = n % 2 ? amp : -amp;
        iq[2 * n + 1] = 25;
    }
}
static void trigger(void) {
    burst_trig_config_t c = { .rate = 100000, .pre_ms = 2, .hang_ms = 2,
        .max_ms = 6, .trigger_tenths_db = 60, .only_tx = true };
    int8_t scratch[1800], quiet[200], short_burst[200], loud[200];
    tone(quiet, 100, 1);
    memcpy(short_burst, quiet, sizeof(quiet));
    tone(short_burst, 50, 60);
    short_burst[0] = 127;
    tone(loud, 100, 60);

    burst_trig_t t;
    assert(burst_trig_init(&t, &c, scratch, sizeof(scratch), window, emit, NULL));
    for (unsigned i = 0; i < 3; ++i)
        burst_trig_feed(&t, quiet, 100, i * 1000);
    assert(t.floor_q8 == 256 && burst_trig_dbfs(t.floor_q8) < -400);
    burst_trig_feed(&t, short_burst, 100, 3000);
    assert(t.ignored == 1);
    burst_trig_feed(&t, quiet, 100, 4000);
    burst_trig_feed(&t, quiet, 100, 5000);
    burst_trig_feed(&t, short_burst, 100, 6000);
    burst_trig_feed(&t, quiet, 100, 7000);
    burst_trig_feed(&t, quiet, 100, 8000);
    assert(emitted == 1 && event.tx == 17 && event.pairs == 500 && event.trigger_pair == 200);
    assert(event.start_us == 4000 && event.flags == BURST_TRIG_CLIPPED);
    assert(event.peak_tenths_dbfs > event.floor_tenths_dbfs + 200);

    c.only_tx = false;
    c.min_us = 750;
    assert(burst_trig_init(&t, &c, scratch, sizeof(scratch), NULL, emit, NULL));
    for (unsigned i = 0; i < 3; ++i)
        burst_trig_feed(&t, quiet, 100, i * 1000);
    burst_trig_feed(&t, short_burst, 100, 3000);
    burst_trig_feed(&t, quiet, 100, 4000);
    burst_trig_feed(&t, quiet, 100, 5000);
    assert(t.ignored == 1 && emitted == 1);
    for (unsigned i = 6; i < 11; ++i)
        burst_trig_feed(&t, loud, 100, i * 1000);
    assert(emitted == 2 && event.pairs == 600 && (event.flags & BURST_TRIG_TRUNCATED));
}

enum { NORMAL_PAIRS = 576, SHAPE_TAPS = 63 };
typedef enum { NOISE, NARROW, WIDE } normalized_signal_t;

static float noise_sample(uint32_t *rng) {
    *rng = *rng * 1664525u + 1013904223u;
    return (int32_t)(*rng >> 16) / 32768.0f - 1.0f;
}

static void normalized_block(int8_t *iq, uint32_t *rng, normalized_signal_t signal) {
    const float pi = 3.14159265358979323846f;
    float noise[NORMAL_PAIRS + SHAPE_TAPS - 1][2];
    float samples[NORMAL_PAIRS][2], taps[SHAPE_TAPS];
    if (signal == WIDE) {
        for (int i = 0; i < SHAPE_TAPS; ++i) {
            int offset = i - SHAPE_TAPS / 2;
            float sinc = offset ? sinf(pi * 0.47f * offset) / (pi * offset) : 0.47f;
            taps[i] = sinc * (0.5f - 0.5f * cosf(2 * pi * i / (SHAPE_TAPS - 1)));
        }
    }
    for (unsigned i = 0; i < sizeof(noise) / sizeof(noise[0]); ++i) {
        noise[i][0] = noise_sample(rng);
        noise[i][1] = noise_sample(rng);
    }
    float si = 0, sq = 0, energy = 0;
    for (int i = 0; i < NORMAL_PAIRS; ++i) {
        float a = noise[i][0], b = noise[i][1];
        if (signal == NARROW) {
            float phase = 2 * pi * 89 * i / 512;
            a += 0.5f * cosf(phase);
            b += 0.5f * sinf(phase);
        } else if (signal == WIDE) {
            a = b = 0;
            for (int j = 0; j < SHAPE_TAPS; ++j) {
                a += taps[j] * noise[i + j][0];
                b += taps[j] * noise[i + j][1];
            }
        }
        samples[i][0] = a;
        samples[i][1] = b;
        si += a;
        sq += b;
        energy += a * a + b * b;
    }
    /* Equal I/Q variance keeps these fixtures below the power trigger. */
    const float di = si / NORMAL_PAIRS, dq = sq / NORMAL_PAIRS;
    const float scale = sqrtf(196 / (energy / NORMAL_PAIRS - di * di - dq * dq));
    for (int i = 0; i < NORMAL_PAIRS; ++i) {
        iq[2 * i] = (int8_t)lroundf((samples[i][0] - di) * scale);
        iq[2 * i + 1] = (int8_t)lroundf((samples[i][1] - dq) * scale);
    }
}

typedef struct {
    burst_trig_event_t event;
    unsigned kept;
} normalized_result_t;

static bool normalized_emit(void *ctx, const burst_trig_event_t *metadata, const int8_t *iq) {
    (void)iq;
    normalized_result_t *result = ctx;
    result->event = *metadata;
    ++result->kept;
    return true;
}

static void normalized_trigger(void) {
    const burst_trig_config_t c = { .rate = 576000, .pre_ms = 2, .hang_ms = 3,
        .max_ms = 80, .min_us = 500, .trigger_tenths_db = 60, .spectral = true };
    static const unsigned duration_ms[] = { [NOISE] = 0, [NARROW] = 50, [WIDE] = 20 };
    size_t bytes = burst_trig_bytes(&c);
    void *scratch = malloc(bytes);
    assert(scratch);
    for (normalized_signal_t signal = NOISE; signal <= WIDE; ++signal) {
        normalized_result_t result = {0};
        burst_trig_t t;
        assert(burst_trig_init(&t, &c, scratch, bytes, NULL, normalized_emit, &result));
        uint32_t rng = 2021;
        const unsigned start_ms = 100, end_ms = start_ms + duration_ms[signal];
        /* A steady carrier makes the wide case depend on the median drop. */
        const normalized_signal_t background = signal == WIDE ? NARROW : NOISE;
        int8_t iq[2 * NORMAL_PAIRS];
        for (unsigned ms = 0; ms < end_ms + 100; ++ms) {
            normalized_block(iq, &rng, ms >= start_ms && ms < end_ms ? signal : background);
            burst_trig_feed(&t, iq, NORMAL_PAIRS, ms * 1000);
            int16_t level = burst_trig_dbfs(t.level_q8);
            assert(level >= -194 && level <= -190);
        }
        burst_trig_finish(&t);
        assert(!t.ignored);
        assert(result.kept == (signal == NOISE ? 0 : 1));
        if (signal != NOISE) {
            assert(result.event.start_us == 98000 && result.event.trigger_pair == 2 * NORMAL_PAIRS);
            assert(result.event.pairs == (duration_ms[signal] + 5) * NORMAL_PAIRS);
            assert(!result.event.flags);
        }
    }
    free(scratch);
    puts("Normalized 576 kS/s I/Q: no noise trigger, 50 ms narrow and 20 ms wide bursts kept");
}

static int cross(const int8_t *iq, unsigned n) {
    return iq[2 * n] * iq[2 * n + 3] - iq[2 * n + 1] * iq[2 * n + 2];
}

static void modulator(void) {
    const uint8_t data[] = {0xA5, 0xC3, 0x80};
    int8_t iq[800], shaped[800];
    bits_mod_t c = { .rate = 50000, .bitrate = 1000, .deviation = 3000,
                     .modulation = BITS_MOD_FSK, .amplitude = 100 };
    assert(bits_mod_iq(&c, data, 8, iq, 400) == 400);
    for (unsigned i = 0; i < 399; ++i) {
        unsigned bit = (data[0] >> (7 - i / 50)) & 1;
        assert((cross(iq, i) > 0) == bit);
        assert(abs(cross(iq, i)) > 3450 && abs(cross(iq, i)) < 3900);
    }
    c.modulation = BITS_MOD_GFSK;
    c.bt_tenths = 3;
    assert(bits_mod_iq(&c, data, 8, iq, 400) == 400);
    c.bt_tenths = 10;
    assert(bits_mod_iq(&c, data, 8, shaped, 400) == 400);
    assert(abs(cross(iq, 40)) < abs(cross(shaped, 40)));
    assert(abs(cross(iq, 49)) < 500);
    c.modulation = BITS_MOD_OOK;
    assert(bits_mod_iq(&c, data, 8, iq, 400) == 400);
    for (unsigned i = 0; i < 400; ++i) {
        unsigned bit = (data[0] >> (7 - i / 50)) & 1;
        assert(iq[2 * i] == (bit ? 100 : 0) && !iq[2 * i + 1]);
    }
    uint32_t sync;
    uint8_t payload[2];
    assert(bits_mod_split(data, 17, 9, &sync, payload) == 1);
    assert(sync == 0xA5800000u && payload[0] == 0x87);
    uint8_t packed[9];
    bits_mod_lr_sync(sync, bits_mod_sync_len(17), packed);
    assert(!memcmp(packed, (uint8_t[]){0, 0, 0, 0, 0, 0, 1, 0x4b, 0x89}, sizeof(packed)));
}

extern uint32_t (*ls_lap_api_host_clock)(void);
static uint32_t ms;
static uint32_t clock_ms(void) { return ms; }
static void pump(unsigned count) {
    ls_lap_api_callback(false);
    while (count--) {
        ms += 40;
        ls_lap_radio_service();
    }
    ls_lap_api_callback(true);
}

static lap_burst_config_t burst_config(void) {
    return (lap_burst_config_t){.size = sizeof(lap_burst_config_t), .version = 1,
        .center_hz = 915000000, .hang_ms = 3};
}
/* A 10 ms burst anywhere in a recording shows in the spectrum and on the
   meter, also when the app did not look until the end. */
static void short_burst_shows(void) {
    const char *path = "lap-sd-burst212/apps_data/burst212/short.sub";
    for (unsigned at = 0; at < 6; ++at) {
        FILE *sub = fopen(path, "w");
        assert(sub);
        fputs("Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 915000000\n"
              "Protocol: LR2021_IQ\nSampleRate: 125000\nSamples: 32000\n", sub);
        const unsigned start = 4000 + at * 4000;
        for (unsigned i = 0; i < 32000; ++i) {
            if (i % 16 == 0) fputs("IQ_Data: ", sub);
            const int level = i >= start && i < start + 1250 ? 80 : 1;
            const uint8_t sample = (uint8_t)(i % 2 ? level : -level);
            fprintf(sub, "00%02x00%02x%s", sample, sample, i % 16 == 15 ? "\n" : "");
        }
        fclose(sub);
        lap_burst_config_t c = burst_config();
        strcpy(c.file, "short.sub");
        int h = lap_burst_start(-1, &c);
        assert(h > 0);
        lap_burst_status_t status;
        lap_burst_meta_t meta;
        unsigned pumps = 0;
        do { pump(32); assert(!lap_burst_status(h, &status)); }
        while (status.state != LAP_BURST_DONE && ++pumps < 200);
        assert(status.state == LAP_BURST_DONE);
        float db[64], top = -200;
        uint32_t seq = 0;
        assert(lap_burst_spectrum(h, db, 64, &seq) == 64 && seq);
        for (unsigned i = 0; i < 64; ++i) if (db[i] > top) top = db[i];
        if (top < -20) printf("burst at %u: loudest bin %.0f dBFS, line %u\n", start, top, (unsigned)seq);
        assert(top > -20);
        assert(lap_burst_next(h, &meta) == 1);
        lap_burst_stop(h);
        pump(1);
    }
    remove(path);
}

static void run_service(void) {
    remove("lap-sd-burst212/apps_data/burst212/burst.lsr");
    ls_lap_api_host_clock = clock_ms;
    ls_lap_sys_host()->hardware = LAP_HW_SD;
    begin("burst212", 1);
    lap_app_t app = { .id = "burst212", .flags = LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX };
    ls_lap_radio_begin(&app);
    pump(1);
    lap_burst_config_t c = burst_config();
    int h = lap_burst_start(0, &c);
    assert(h > 0 && lap_burst_start(0, &c) == LAP_RX_EBUSY);
    pump(1);
    assert(lap_burst_read(h, 0, NULL, 0) == LAP_RX_EAGAIN);
    for (unsigned i = 0; i < 9; ++i)
        assert(ls_lap_io_sim_command("burst=fsk,915,1000,5000,A5C3"));
    pump(1);
    lap_burst_status_t status;
    assert(!lap_burst_status(h, &status) && status.waiting == 8 && status.bursts == 8 && status.dropped == 1);
    float spectrum[16];
    uint32_t seq;
    assert(lap_burst_spectrum(h, spectrum, 16, &seq) == 16 && seq);
    lap_burst_meta_t meta;
    assert(lap_burst_next(h, &meta) == 1 && meta.seq == 1 && meta.flags == LAP_BURST_SYNTHETIC);
    assert(meta.rate_hz == 250000 && meta.trigger_pair == 500);
    int8_t part[200], overlap[100];
    assert(lap_burst_read(h, meta.trigger_pair, part, 100) == 100);
    assert(lap_burst_read(h, meta.trigger_pair + 50, overlap, 50) == 50);
    assert(!memcmp(part + 100, overlap, sizeof(overlap)));
    assert(lap_burst_read(h, meta.pairs, part, 100) == 0);
    int job = lap_burst_save(h, (char[]){"burst.lsr"});
    assert(job > 0);
    assert(lap_burst_next(h, &meta) == 1 && meta.seq == 2);
    lap_burst_stop(h);
    pump(30);
    lap_io_status_t io;
    assert(!lap_io_status(job, &io) && io.state == LAP_IO_DONE);
    strcpy(c.file, "burst.lsr");
    int file = lap_burst_start(-1, &c);
    assert(file > 0);
    pump(35);
    assert(!lap_burst_status(file, &status) && status.state == LAP_BURST_DONE);
    assert(lap_burst_next(file, &meta) == 1 && meta.flags == LAP_BURST_FROM_FILE);
    assert(lap_burst_read(file, meta.trigger_pair, overlap, 50) == 50);
    assert(!memcmp(part, overlap, sizeof(overlap)));
    lap_burst_stop(file);
    pump(1);

    short_burst_shows();

    const char *sub_path = "lap-sd-burst212/apps_data/burst212/input.sub";
    FILE *sub = fopen(sub_path, "w");
    assert(sub);
    fputs("Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: 915000000\n"
          "Protocol: LR2021_IQ\nSampleRate: 125000\nSamples: 640\n", sub);
    for (unsigned i = 0; i < 640; ++i) {
        if (i % 16 == 0) fputs("IQ_Data: ", sub);
        int level = i >= 128 && i < 256 ? 80 : 1;
        uint8_t sample = i % 2 ? level : -level;
        fprintf(sub, "00%02x0000", sample);
        if (i % 16 == 15) fputc('\n', sub);
    }
    assert(!fclose(sub));
    strcpy(c.file, "input.sub");
    file = lap_burst_start(-1, &c);
    assert(file > 0);
    pump(50);
    assert(lap_burst_next(file, &meta) == 1 && meta.rate_hz == 125000 &&
           meta.flags == LAP_BURST_FROM_FILE);
    lap_burst_stop(file);
    pump(1);
    remove(sub_path);

    c = burst_config();
    c.max_ms = 2000;
    h = lap_burst_start(0, &c);
    assert(h > 0);
    pump(1);
    char step[500] = "burst=fsk,915,1000,5000,";
    for (unsigned i = 0; i < 150; ++i) strcat(step, "A5");
    for (unsigned i = 0; i < 4; ++i) assert(ls_lap_io_sim_command(step));
    pump(1);
    assert(!lap_burst_status(h, &status) && status.waiting == 3 && status.dropped == 1);
    assert(lap_burst_next(h, &meta) == 1 && meta.seq == 1 && meta.pairs > 300000);

    uint8_t bits = 0xA5;
    lap_bits_config_t tx = { .size = sizeof(tx), .version = 1, .frequency_hz = 915000000,
        .bitrate = 1000, .deviation_hz = 5000, .modulation = LAP_BITS_FSK, .nbits = 8 };
    tx.nbits = LAP_BITS_MAX + 1;
    assert(lap_tx_bits(0, &tx, &bits) == LAP_IO_ESIZE);
    tx.nbits = 8;
    tx.port = LAP_PORT_RX_ONLY;
    assert(lap_tx_bits(0, &tx, &bits) == LAP_IO_ERXPORT);
    tx.port = LAP_PORT_AUTO;
    tx.bt_tenths = 9;
    assert(lap_tx_bits(0, &tx, &bits) == LAP_RX_EINVAL);
    tx.bt_tenths = 0;
    tx.bitrate = 0;
    assert(lap_tx_bits(0, &tx, &bits) == LAP_RX_ERANGE);
    tx.bitrate = 1000;
    tx.repeat = 2;
    tx.gap_ms = 100;
    int send = lap_tx_bits(0, &tx, &bits);
    lap_bits_result_t result;
    assert(send > 0 && lap_tx_bits_result(send, &result) == LAP_RX_EAGAIN);
    pump(1);
    assert(!lap_burst_status(h, &status) && status.state == LAP_BURST_PAUSED);
    pump(9);
    assert(!lap_tx_bits_result(send, &result) && result.airtime_us == 16000);
    assert(result.end_us >= result.start_us + result.airtime_us + 100000);
    assert(!lap_burst_status(h, &status) && status.state == LAP_BURST_LISTENING);
    end();
    pump(1);
}

/* Exercise the real mailbox, byte padding, route decision and repeat worker. */
extern const ls_lap_io_backend_t *ls_lap_io_test_backend;
static uint32_t chip_rate;
static uint64_t first_key, last_key;
static unsigned iq_calls, packet_calls;
static int expected_radio, expected_modulation;

static int lr_list(lap_radio_info_t *out, int max) {
    assert(max >= 2);
    out[0] = (lap_radio_info_t){ .present = true, .kind = LAP_RADIO_KIND_LR2021,
        .min_hz = 150000000, .max_hz = 960000000 };
    strcpy(out[0].name, "LR2021 A");
    out[1] = out[0];
    strcpy(out[1].name, "LR2021 B");
    return 2;
}

static int check_iq(int radio, const lap_packet_config_t *cfg, int format, const void *data,
                    size_t bytes, uint32_t rate, unsigned vga, bool amp, int tx, uint64_t *key) {
    assert(radio == 0 && tx > 0 && key && format == LAP_RECORD_IQ16);
    assert(cfg->modulation == LAP_MOD_LORA && cfg->frequency_hz == 915000000 && cfg->power_dbm == -3);
    assert(!vga && !amp);
    /* 2500 has an exact multiple at 125000. 2857 needs fractional timing. */
    assert(rate == (chip_rate == 2500 ? 125000u : 19200u));
    const unsigned ends[] = {1, 2, 3, 5, 6, 7, 9, 16};
    const int8_t *iq = data;
    size_t pos = 0;
    for (unsigned run = 0; run < sizeof(ends) / sizeof(ends[0]); ++run) {
        const size_t before = pos;
        while (pos < bytes / 2 && iq[2 * pos] == (run % 2 ? 0 : 48)) {
            assert(iq[2 * pos + 1] == 0);
            ++pos;
        }
        assert(pos > before);
        const uint32_t ideal = ends[run] * rate;
        assert(pos * chip_rate >= ideal && pos * chip_rate < ideal + chip_rate);
    }
    assert(2 * pos == bytes);
    *key = (uint64_t)ms * 1000 - 16000;
    if (!iq_calls++) first_key = *key;
    last_key = *key;
    return 0;
}

static int check_long_iq(int radio, const lap_packet_config_t *cfg, int format, const void *data,
                         size_t bytes, uint32_t rate, unsigned vga, bool amp, int tx, uint64_t *key) {
    (void)radio; (void)cfg; (void)format; (void)data; (void)vga; (void)amp; (void)tx;
    /* 125000 gives exact chips but needs 102000 pairs. 19200 fits in tx_work. */
    assert(rate == 19200 && bytes == 2 * 15668);
    *key = (uint64_t)ms * 1000;
    return 0;
}

static int check_packet(int radio, int tx, const lap_bits_config_t *cfg, const uint8_t *bits,
                        lap_bits_result_t *result) {
    assert(radio == expected_radio && tx > 0 && cfg->modulation == expected_modulation);
    assert(bits[0] == 0xa5 && bits[1] == 0x80);
    ++packet_calls;
    result->start_us = (uint64_t)ms * 1000;
    result->backend = LAP_BITS_BY_PACKET;
    return 0;
}

static void lr_routes(void) {
    ls_lap_io_backend_t backend = *ls_lap_io_backend();
    backend.tx = check_iq;
    backend.bits = check_packet;
    ls_lap_io_test_backend = &backend;
    const ls_lap_rx_backend_t radios = {.list = lr_list};
    ls_lap_radio_set_backend(&radios);
    begin("lr-bits", 2);
    lap_app_t app = {.id = "lr-bits", .flags = LAP_CAP_RADIO_TX};
    ls_lap_radio_begin(&app);
    pump(1);
    uint8_t data[255] = {0xa5, 0xff};
    lap_bits_config_t cfg = {.size = sizeof(cfg), .version = 1, .frequency_hz = 915000000,
        .power_dbm = -3, .modulation = LAP_BITS_OOK, .nbits = 9, .bitrate = 2857,
        .repeat = 2, .gap_ms = 100};
    lap_bits_result_t r;
    chip_rate = cfg.bitrate;
    int tx = lap_tx_bits(0, &cfg, data);
    pump(10);
    assert(tx > 0 && !lap_tx_bits_result(tx, &r) && r.backend == LAP_BITS_BY_IQ);
    assert(iq_calls == 2 && !packet_calls && !r.lead_bits && r.airtime_us == 2 * 5625);
    assert(r.start_us == first_key && r.end_us == last_key + 5625);
    assert(last_key >= first_key + 5625 + 100000);
    assert(r.bitrate_millibaud == 2857000 && r.frequency_millihz == UINT64_C(915000000000));

    cfg.repeat = 1;
    chip_rate = cfg.bitrate = 2500;
    tx = lap_tx_bits(0, &cfg, data);
    pump(3);
    assert(tx > 0 && !lap_tx_bits_result(tx, &r) && r.airtime_us == 6400 && iq_calls == 3);

    cfg.nbits = 2040;
    backend.tx = check_long_iq;
    tx = lap_tx_bits(0, &cfg, data);
    pump(3);
    assert(tx > 0 && !lap_tx_bits_result(tx, &r) && r.airtime_us == 816042);
    cfg.bitrate = 600;
    assert(lap_tx_bits(0, &cfg, data) == LAP_IO_ESIZE);
    cfg.nbits = 9;
    cfg.bitrate = 2857;
    for (unsigned i = 0; i < 3; ++i) {
        expected_radio = i == 0;
        expected_modulation = i == 0 ? LAP_BITS_OOK : i == 1 ? LAP_BITS_GFSK : LAP_BITS_FSK;
        cfg.modulation = expected_modulation;
        cfg.deviation_hz = i ? 1000 : 0;
        tx = lap_tx_bits(expected_radio, &cfg, data);
        pump(3);
        assert(tx > 0 && !lap_tx_bits_result(tx, &r) && r.backend == LAP_BITS_BY_PACKET);
    }
    assert(iq_calls == 3 && packet_calls == 3);

    backend.tx = check_iq;
    cfg.modulation = LAP_BITS_OOK;
    cfg.deviation_hz = 0;
    cfg.repeat = 2;
    chip_rate = cfg.bitrate;
    tx = lap_tx_bits(0, &cfg, data);
    assert(tx > 0);
    pump(2);
    lap_tx_cancel(tx);
    pump(10);
    assert(lap_tx_bits_result(tx, &r) == LAP_IO_ECANCELLED && iq_calls == 4);
    end();
    pump(1);
    ls_lap_radio_set_backend(NULL);
    ls_lap_io_test_backend = NULL;
}

/* An SX1262: FSK bits as samples of a steady level, OOK bits as edges. */
static int sx_list(lap_radio_info_t *out, int max) {
    (void)max;
    out[0] = (lap_radio_info_t){ .present = true, .kind = LAP_RADIO_KIND_SX1262,
        .features = LAP_RXF_BURST, .min_hz = 150000000, .max_hz = 960000000 };
    return 1;
}
static unsigned sx_calls;
static int sx_format;
static int check_sx(int radio, const lap_packet_config_t *c, int format, const void *data,
                    size_t bytes, uint32_t rate, unsigned vga, bool amp, int tx, uint64_t *started) {
    (void)vga; (void)amp; (void)tx;
    assert(!radio && c->frequency_hz == 433920000 && format == sx_format);
    if (format == LAP_RECORD_EDGES) {
        /* 1010 0101 1 at 1000 a second: the last "on" ends it. */
        static const int32_t want[] = { 1000, -1000, 1000, -2000, 1000, -1000, 2000 };
        assert(bytes == sizeof(want) && !memcmp(data, want, bytes));
    } else {
        const int8_t *iq = data;
        assert(rate >= 4u * 4800 && rate % 1200 == 0 && bytes / 2 == (uint64_t)9 * rate / 1200);
        for (size_t i = 0; i < bytes / 2; ++i) {
            const int power = iq[2 * i] * iq[2 * i] + iq[2 * i + 1] * iq[2 * i + 1];
            assert(power > 108 * 108 && power < 112 * 112);
        }
    }
    *started = (uint64_t)ms * 1000;
    ++sx_calls;
    return 0;
}
static void sx_routes(void) {
    uint8_t data[2] = { 0xA5, 0x80 };
    const ls_lap_rx_backend_t radios = { .list = sx_list };
    ls_lap_radio_set_backend(&radios);
    ls_lap_io_backend_t backend = *ls_lap_io_backend();
    backend.tx = check_sx;
    backend.bits = NULL;
    ls_lap_io_test_backend = &backend;
    begin("burst212sx", 3);
    lap_app_t app = {.id = "burst212sx", .flags = LAP_CAP_RADIO_TX};
    ls_lap_radio_begin(&app);
    pump(1);
    lap_bits_config_t cfg = {.size = sizeof(cfg), .version = 1, .frequency_hz = 433920000, .power_dbm = -9,
        .modulation = LAP_BITS_FSK, .nbits = 9, .bitrate = 1200, .deviation_hz = 4800};
    lap_bits_result_t r;
    sx_format = LAP_RECORD_IQ16;
    int tx = lap_tx_bits(0, &cfg, data);
    pump(3);
    assert(tx > 0 && !lap_tx_bits_result(tx, &r) && sx_calls == 1 && r.backend == LAP_BITS_BY_IQ);
    cfg.bitrate = 20000;                       /* too fast to follow by its frequency */
    assert(lap_tx_bits(0, &cfg, data) == LAP_RX_ERANGE);
    cfg.bitrate = 1200; cfg.deviation_hz = 60000;
    assert(lap_tx_bits(0, &cfg, data) == LAP_RX_ERANGE);
    cfg.frequency_hz = 2440000000u; cfg.deviation_hz = 4800;
    assert(lap_tx_bits(0, &cfg, data) == LAP_RX_ERANGE);
    cfg.frequency_hz = 433920000; cfg.modulation = LAP_BITS_OOK; cfg.deviation_hz = 0; cfg.bitrate = 1000;
    sx_format = LAP_RECORD_EDGES;
    tx = lap_tx_bits(0, &cfg, data);
    pump(3);
    assert(tx > 0 && !lap_tx_bits_result(tx, &r) && sx_calls == 2);
    end();
    pump(1);
    ls_lap_radio_set_backend(NULL);
    ls_lap_io_test_backend = NULL;
}

static void idle_before_first_start(void) {
    char line[160] = "";
    ls_lap_burst_trig_stats(line, sizeof(line));
    assert(strstr(line, "trig none"));
    assert(!ls_lap_burst_radio_busy(0) && !ls_lap_burst_radio_busy(LAP_RADIOS_MAX - 1));
    int8_t iq[8] = {0};
    ls_lap_burst_sim_iq(0, 0, 915000000, 250000, iq, 4, 0);
    assert(ls_lap_burst_sim_step("burst=fsk,915,1000,5000,A5C3"));
}

int main(void) {
    idle_before_first_start();
    trigger();
    normalized_trigger();
    modulator();
    run_service();
    lr_routes();
    sx_routes();
    puts("API 2.12 trigger, waveform, and burst service passed");
    return 0;
}
