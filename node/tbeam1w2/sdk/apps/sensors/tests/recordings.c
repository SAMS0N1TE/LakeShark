/* Decoder cases from bench/tests/test_exp_lr433.c, using its recorded fixtures. */
#include "ls_test.h"
#include "s4_dec.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "exp_lr433_vectors.h"

#define N_VECS ((int)(sizeof(VECS) / sizeof(VECS[0])))

static lr433_work_t W;

/* A vector's frame with its trailing zeros put back. */
static uint8_t s_frame[256];

static lr433_capture_t capture_of(const lr433_vec_t *v)
{
    memset(s_frame, 0, sizeof(s_frame));
    memcpy(s_frame, v->data, (size_t)v->len);
    const lr433_capture_t c = {
        .kind = v->kind, .rate = v->rate, .lead = v->lead, .lead_bits = v->lead_bits,
        .data = s_frame, .bits = v->bits,
    };
    return c;
}

static const lr433_msg_t *find_msg(const lr433_msg_t *m, int n, const lr433_vec_t *v)
{
    for (int i = 0; i < n; i++)
        if (!strncmp(m[i].model, v->model, strlen(v->model)) && !strcmp(m[i].id, v->id)) return &m[i];
    return NULL;
}

/* -------------------------------------------------------------- decoders -- */

LS_CASE(weather_frames_retain_wind_and_rain)
{
    bool wh24 = false, acurite = false;
    for (int i = 0; i < N_VECS; i++) {
        const lr433_vec_t *v = &VECS[i];
        if (strcmp(v->model, "Fineoffset-WH24") && strcmp(v->model, "Acurite-5n1")) continue;
        const lr433_capture_t c = capture_of(v);
        lr433_msg_t m[8]; int n = lr433_decode(&c, &W, m, 8);
        const lr433_msg_t *got = find_msg(m, n, v);
        LS_CHECK(got != NULL); if (!got) continue;
        LS_CHECK(isfinite(got->wind_ms)); LS_CHECK(isfinite(got->rain_mm));
        if (!strcmp(v->model, "Fineoffset-WH24")) {
            /* The upstream recording describes 1.12 m/s and 22.2 mm. */
            LS_NEAR(got->wind_ms, 1.12, .001); LS_NEAR(got->rain_mm, 22.2, .001); wh24 = true;
            /* A longer WH65 preamble uses the smaller cup and wind scales. */
            uint8_t long_frame[256] = {0};
            memset(long_frame, 0x0f, 4);
            memcpy(long_frame + 4, v->data, (size_t)v->len);
            lr433_capture_t longer = c; longer.data = long_frame; longer.bits = c.bits + 32;
            n = lr433_decode(&longer, &W, m, 8); got = find_msg(m, n, v);
            LS_CHECK(got != NULL);
            if (got) { LS_NEAR(got->wind_ms, .51, .001); LS_NEAR(got->rain_mm, 18.796, .001); }
        } else acurite = true;
    }
    LS_CHECK(wh24 && acurite);
}

LS_CASE(every_recording_decodes_to_what_rtl_433_said_of_it)
{
    LS_CHECK(N_VECS >= 20);
    for (int i = 0; i < N_VECS; i++) {
        const lr433_vec_t *v = &VECS[i];
        const lr433_capture_t c = capture_of(v);
        lr433_msg_t m[8];
        const int n = lr433_decode(&c, &W, m, 8);
        const lr433_msg_t *got = find_msg(m, n, v);
        LS_CHECK_MSG(got != NULL, "%s: no %s %s among %d decoded", v->source, v->model, v->id, n);
        if (!got) continue;
        if (isnan(v->kpa)) LS_CHECK_MSG(isnan(got->kpa), "%s: pressure where none was sent", v->source);
        else LS_CHECK_MSG(fabs(got->kpa - v->kpa) < 0.05, "%s: %.2f kPa, want %.2f", v->source, got->kpa, v->kpa);
        if (!isnan(v->temp_c))
            LS_CHECK_MSG(fabs(got->temp_c - v->temp_c) < 0.05, "%s: %.2f C, want %.2f", v->source, got->temp_c,
                         v->temp_c);
        if (!isnan(v->humidity))
            LS_CHECK_MSG(fabs(got->humidity - v->humidity) < 0.01, "%s: %.0f %%, want %.0f", v->source,
                         got->humidity, v->humidity);
        LS_CHECK_MSG(got->consumption == v->consumption, "%s: consumption %lld, want %lld", v->source,
                     (long long)got->consumption, v->consumption);
    }
}

LS_CASE(the_protocols_cover_tpms_sensors_and_meters)
{
    bool seen[LR433_P_COUNT] = { false };
    for (int i = 0; i < N_VECS; i++) {
        const lr433_capture_t c = capture_of(&VECS[i]);
        lr433_msg_t m[8];
        const int n = lr433_decode(&c, &W, m, 8);
        for (int k = 0; k < n; k++) seen[m[k].proto] = true;
    }
    LS_CHECK(seen[LR433_P_SCHRADER] && seen[LR433_P_SCHRADER_EG53MA4] && seen[LR433_P_SCHRADER_SMD3MA4]);
    LS_CHECK(seen[LR433_P_GM_AFTERMARKET] && seen[LR433_P_FORD] && seen[LR433_P_TOYOTA]);
    LS_CHECK(seen[LR433_P_PMV107J] && seen[LR433_P_CITROEN] && seen[LR433_P_ELANTRA2012]);
    LS_CHECK(seen[LR433_P_ACURITE_TOWER] && seen[LR433_P_ACURITE_5N1] && seen[LR433_P_LACROSSE_TX141]);
    LS_CHECK(seen[LR433_P_AMBIENT_F007TH] && seen[LR433_P_FINEOFFSET_WH2]);
    LS_CHECK(seen[LR433_P_AMBIENT_WH31E] && seen[LR433_P_FINEOFFSET_WH24]);
    LS_CHECK(seen[LR433_P_ERT_SCM] && seen[LR433_P_ERT_SCMPLUS] && seen[LR433_P_ERT_IDM]);
    for (int p = 0; p < LR433_P_COUNT; p++) LS_CHECK(strlen(lr433_proto_label(p)) <= 9);
}

LS_CASE(a_message_repeated_in_one_capture_is_one_message)
{
    /* The 592TXR sends each message three times in a row. */
    for (int i = 0; i < N_VECS; i++) {
        if (strcmp(VECS[i].source, "acurite/Acurite_592TXR/acurite-592txr-003")) continue;
        const lr433_capture_t c = capture_of(&VECS[i]);
        lr433_msg_t m[8];
        LS_EQ_INT(lr433_decode(&c, &W, m, 8), 1);
        LS_EQ_INT(m[0].channel, 'C');
        LS_EQ_INT(m[0].battery_ok, 1);
        return;
    }
    LS_CHECK_MSG(0, "the 592TXR recording is missing");
}

LS_CASE(fsk_decodes_whichever_way_round_the_chip_puts_the_tones)
{
    int tried = 0;
    for (int i = 0; i < N_VECS; i++) {
        const lr433_vec_t *v = &VECS[i];
        if (v->kind != LR433_IN_FSK) continue;
        lr433_capture_t c = capture_of(v);
        for (int k = 0; k < v->bits / 8; k++) s_frame[k] = (uint8_t)~s_frame[k];
        c.lead = ~c.lead & ((1u << c.lead_bits) - 1u);
        lr433_msg_t m[8];
        const int n = lr433_decode(&c, &W, m, 8);
        LS_CHECK_MSG(find_msg(m, n, v) != NULL, "%s inverted: not decoded", v->source);
        tried++;
    }
    LS_CHECK(tried >= 7);
}

LS_CASE(noise_decodes_as_nothing)
{
    static const struct { lr433_in_t kind; uint32_t rate, lead; uint8_t lead_bits; int bytes; } S[] = {
        { LR433_IN_OOK, 40000, 0x00F, 12, 252 }, { LR433_IN_OOK, 16000, 0x00F, 12, 252 },
        { LR433_IN_FSK, 76800, 0x0F0F, 16, 128 }, { LR433_IN_FSK, 40000, 0xFFFFFF0, 28, 72 },
        { LR433_IN_FSK, 68966, 0x0F0F, 16, 112 }, { LR433_IN_ERT, 32768, 0x2665, 14, 252 },
    };
    uint32_t x = 0x12345678u;
    int false_hits = 0;
    for (size_t s = 0; s < sizeof(S) / sizeof(S[0]); s++) {
        for (int frame = 0; frame < 200; frame++) {
            /* Runs of random length, as a receiver keyed by noise gives. */
            int bit = 0, k = 0;
            memset(s_frame, 0, sizeof(s_frame));
            while (k < S[s].bytes * 8) {
                x = x * 1664525u + 1013904223u;
                int run = 1 + (int)((x >> 24) % 9);
                for (; run > 0 && k < S[s].bytes * 8; run--, k++)
                    if (bit) s_frame[k / 8] |= (uint8_t)(0x80 >> (k % 8));
                bit ^= 1;
            }
            const lr433_capture_t c = { .kind = S[s].kind, .rate = S[s].rate, .lead = S[s].lead,
                                        .lead_bits = S[s].lead_bits, .data = s_frame, .bits = S[s].bytes * 8 };
            lr433_msg_t m[8];
            false_hits += lr433_decode(&c, &W, m, 8);
        }
    }
    LS_EQ_INT(false_hits, 0);
}

LS_CASE(the_check_values_are_the_catalogued_ones)
{
    static const uint8_t digits[] = "123456789";
    LS_EQ_UINT(lr433_crc8(digits, 9, 0x07, 0x00), 0xF4);    /* CRC-8/SMBUS  */
    LS_EQ_UINT(lr433_crc16(digits, 9, 0x1021, 0x0000), 0x31C3); /* XMODEM */
    LS_EQ_UINT(lr433_crc16(digits, 9, 0x1021, 0xFFFF), 0x29B1); /* CCITT-FALSE */
}

LS_CASE(pulses_start_at_the_first_high_with_the_lead_put_back)
{
    /* Lead 0b0000_0000_1111 (the OOK detector), then 1100 0011 1000 0000. */
    static const uint8_t data[2] = { 0xC3, 0x80 };
    const lr433_capture_t c = { .kind = LR433_IN_OOK, .rate = 40000, .lead = 0x00F, .lead_bits = 12,
                                .data = data, .bits = 16 };
    static lr433_pulses_t p;
    LS_EQ_INT(lr433_pulses(&c, false, &p), 2);
    LS_EQ_INT(p.pulse[0], 6);   /* four from the lead, two from the frame */
    LS_EQ_INT(p.gap[0], 4);
    LS_EQ_INT(p.pulse[1], 3);
    LS_EQ_INT(p.gap[1], 0xFFFF);  /* the capture ended in it: the end of the message */
    LS_EQ_INT(p.rate, 40000);

    /* Inverted, the first high is the lead's quiet. */
    LS_EQ_INT(lr433_pulses(&c, true, &p), 3);
    LS_EQ_INT(p.pulse[0], 8);
    LS_EQ_INT(p.gap[0], 6);
}

/* The bench runner resets its diagnostic sink between pure decoder cases. */
void ls_diag_clear(void) {}
