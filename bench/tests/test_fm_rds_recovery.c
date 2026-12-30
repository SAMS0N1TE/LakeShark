/* Synthetic metadata by default. --capture accepts private, packed RDS
   data bits from bcast rdsbits. It emits counts and field presence only. */
#include "lap_fm_rds.h"
#include "wfm_mpx.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *reply;
static int action_status;

int lap_action(const char *name, const char *args, char *out, size_t cap)
{
    assert(!strcmp(name, "fm.broadcast") && !strcmp(args, "errors"));
    snprintf(out, cap, "%s", reply);
    return action_status;
}

static void sdk_counts(void)
{
    lap_fm_rds_errors_t errors;
    reply = "104 17 23";
    assert(lap_fm_rds_errors(&errors) == LAP_ACT_OK);
    assert(errors.clean == 104 && errors.corrected == 17 && errors.rejected == 23);
    reply = "4294967295 0 123";
    assert(lap_fm_rds_errors(&errors) == LAP_ACT_OK && errors.clean == UINT32_MAX);
    reply = "4294967296 0 123";
    assert(lap_fm_rds_errors(&errors) == LAP_ACT_FAILED && errors.clean == UINT32_MAX);
    reply = "0 123";
    assert(lap_fm_rds_errors(&errors) == LAP_ACT_FAILED);
    action_status = LAP_ACT_BUSY;
    assert(lap_fm_rds_errors(&errors) == LAP_ACT_BUSY);
}

static uint16_t pair(const char *text)
{
    return (uint16_t)((uint8_t)text[0] << 8 | (uint8_t)text[1]);
}

static void ps_segment(rds_t *rds, unsigned address, const char *text, uint8_t mask)
{
    const uint16_t group[] = {0x0001, (uint16_t)((9u << 5) | address), 0, pair(text)};
    rds_decode_group(rds, group, mask);
}

static void sparse_ps(void)
{
    rds_t rds;
    rds_init(&rds, NULL, NULL);
    rds.synced = true;
    ps_segment(&rds, 0, "BE", 15);
    ps_segment(&rds, 1, "NC", 7);
    ps_segment(&rds, 2, "H ", 15);
    ps_segment(&rds, 3, "PS", 15);
    assert(rds.info.pty == 9 && !rds.info.ps[0]);

    ps_segment(&rds, 0, "BE", 15);
    ps_segment(&rds, 1, "NC", 15);
    ps_segment(&rds, 2, "H ", 7);
    ps_segment(&rds, 3, "PS", 7);
    assert(!strcmp(rds.info.ps, "BENCH PS"));

    ps_segment(&rds, 2, "CC", 15);
    ps_segment(&rds, 0, "AA", 15);
    ps_segment(&rds, 0, "ZZ", 15);
    ps_segment(&rds, 1, "BB", 15);
    ps_segment(&rds, 3, "DD", 15);
    assert(!strcmp(rds.info.ps, "BENCH PS"));
    ps_segment(&rds, 2, "EE", 15);
    assert(!strcmp(rds.info.ps, "ZZBBEEDD"));
    rds_reset(&rds);
    assert(!rds.info.synced && !rds.info.ps[0] && !rds.ps_mask);
}

static void push_block(rds_t *rds, uint32_t word)
{
    for (int bit = 25; bit >= 0; --bit) rds_push_bit(rds, (word >> bit) & 1u);
}

static void sync_keeps_aligned_candidate(void)
{
    rds_t rds;
    rds_init(&rds, NULL, NULL);
    push_block(&rds, rds_block(1, RDS_BLK_A));
    /* The sliding check sees a B offset 18 bits later, inside this gap. */
    push_block(&rds, UINT32_C(0x2c47c37));
    assert(!rds.info.synced);
    push_block(&rds, rds_block(1, RDS_BLK_C2));
    assert(rds.info.synced && rds.info.blocks_ok == 1 && !rds.info.blocks_fixed);
    push_block(&rds, rds_block(0, RDS_BLK_D));
    assert(rds.info.blocks_ok == 2 && rds.info.groups == 1);
}

static void push_group(rds_t *rds, const uint16_t group[4], uint8_t repairs)
{
    for (int block = 0; block < 4; ++block) {
        const int offset = block == RDS_BLK_C && (group[1] & 0x0800) ? RDS_BLK_C2 : block;
        uint32_t word = rds_block(group[block], offset);
        if (repairs & (1u << block)) word ^= 1u;
        push_block(rds, word);
    }
}

static void push_ps_word(rds_t *rds, unsigned address, const char *text, bool repaired)
{
    const uint16_t group[] = {0x0001, (uint16_t)((9u << 5) | address), 0, pair(text)};
    push_group(rds, group, repaired ? 8 : 0);
}

static void ps_confirms_repaired_words(void)
{
    rds_t rds;
    rds_init(&rds, NULL, NULL);
    push_ps_word(&rds, 0, "AA", false);
    push_ps_word(&rds, 1, "BB", false);
    push_ps_word(&rds, 2, "CC", false);
    /* This is the word a false repair would produce, with just enough
       corruption for the CRC decoder to mark it as corrected. */
    push_ps_word(&rds, 3, "XX", true);
    assert(rds.info.synced && rds.info.blocks_fixed == 1 && !rds.info.ps[0]);
    push_ps_word(&rds, 3, "DD", false);
    assert(!strcmp(rds.info.ps, "AABBCCDD"));

    push_ps_word(&rds, 0, "AA", false);
    push_ps_word(&rds, 1, "BB", false);
    push_ps_word(&rds, 2, "CC", false);
    push_ps_word(&rds, 3, "EE", true);
    assert(!strcmp(rds.info.ps, "AABBCCDD"));
    push_ps_word(&rds, 3, "EE", true);
    assert(!strcmp(rds.info.ps, "AABBCCEE"));
}

static void rt_segment(rds_t *rds, unsigned flags, const char *text, uint8_t mask)
{
    const uint16_t group[] = {0x0001, (uint16_t)(0x2000u | flags), pair(text), pair(text + 2)};
    rds_decode_group(rds, group, mask);
}

static void sparse_rt(void)
{
    rds_t rds;
    rds_init(&rds, NULL, NULL);
    rds.synced = true;
    rt_segment(&rds, 2, "RLD\r", 15);
    rt_segment(&rds, 0, "HELL", 15);
    assert(!strcmp(rds.info.rt, "HELL") && !rds.info.rt_complete);
    rt_segment(&rds, 1, "O WO", 11);
    assert(!strcmp(rds.info.rt, "HELL") && !rds.info.rt_complete);
    rt_segment(&rds, 1, "O WO", 7);
    assert(!strcmp(rds.info.rt, "HELLO WORLD") && rds.info.rt_complete);

    /* 2B can start with the same A/B flag as 2A. A header alone cannot
       replace the current RadioText, even if its flag changes. */
    rt_segment(&rds, 0x810, "    ", 3);
    assert(!strcmp(rds.info.rt, "HELLO WORLD") && rds.info.rt_complete);
    rt_segment(&rds, 0x801, "  \r ", 15);
    assert(!rds.info.rt[0] && !rds.info.rt_complete);
    rt_segment(&rds, 0x800, "  OK", 15);
    assert(!strcmp(rds.info.rt, "OK") && rds.info.rt_complete);
    rt_segment(&rds, 0x810, "  YE", 15);
    assert(!strcmp(rds.info.rt, "YE") && !rds.info.rt_complete);
    rt_segment(&rds, 0x811, "  S\r", 15);
    assert(!strcmp(rds.info.rt, "YES") && rds.info.rt_complete);
}

static void rt_confirms_repaired_words(void)
{
    rds_t rds;
    rds_init(&rds, NULL, NULL);
    uint16_t group[] = {1, 0x2800, 1, pair("AB")};
    push_group(&rds, group, 0);
    assert(!strcmp(rds.info.rt, "AB") && !rds.info.rt_complete);
    group[1] = 0x2801;
    group[3] = pair("X\r");
    push_group(&rds, group, 8);
    assert(!strcmp(rds.info.rt, "AB") && !rds.info.rt_complete);
    group[3] = pair("C\r");
    push_group(&rds, group, 8);
    assert(!strcmp(rds.info.rt, "AB") && !rds.info.rt_complete);
    push_group(&rds, group, 8);
    assert(!strcmp(rds.info.rt, "ABC") && rds.info.rt_complete);
    group[1] = 0x2810;
    group[3] = pair("D\r");
    push_group(&rds, group, 2);
    assert(!strcmp(rds.info.rt, "ABC") && rds.info.rt_complete);
    push_group(&rds, group, 0);
    assert(!strcmp(rds.info.rt, "D") && rds.info.rt_complete);
}

static void check_bit(void *user, int bit)
{
    unsigned *received = user;
    ++received[0];
    received[1] = (received[1] << 1) | (unsigned)bit;
}

static void phase_switches_keep_symbol_order(void)
{
    wfm_mpx_t mpx;
    const unsigned expected[] = {1, 0, 1, 1, 0, 0, 1, 0};
    unsigned received[2] = {0, 0}, packed = 0;
    int sym = 0;
    const int16_t zero = 0;
    wfm_mpx_init(&mpx);
    mpx.on_rds_bit = check_bit;
    mpx.rds_bit_user = received;
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        /* At 16 kHz these adjacent hypotheses can finish the same
           symbol together. Force a change of winner at that sample. */
        const int winner = i & 1 ? 0 : WFM_RDS_PHASES - 1;
        sym ^= expected[i];
        packed = (packed << 1) | expected[i];
        for (int k = 0; k < WFM_RDS_PHASES; ++k) {
            float q = 0.93f - (float)k / WFM_RDS_PHASES;
            mpx.prevq[k] = q < 0.0f ? q + 1.0f : q;
            mpx.acc[k] = sym ? 1.0f : -1.0f;
            mpx.en[k] = k == winner ? 1.0f : 0.0f;
        }
        mpx.cycles = (i + 1) * 16 - 1;
        mpx.ph = 0.98f;
        mpx.pos = WFM_MPX_DECIM - 1;
        wfm_mpx_process(&mpx, &zero, 1, NULL, NULL, 0);
        assert(mpx.best == winner);
        assert(received[0] == i + 1 && received[1] == packed);
        assert(mpx.rds.nbits == received[0] && mpx.rds.reg == received[1]);
    }
}

static int replay_capture(const char *path)
{
    FILE *capture = fopen(path, "rb");
    if (!capture) return 1;
    rds_t rds;
    rds_init(&rds, NULL, NULL);
    bool ps = false, partial = false, rt = false;
    unsigned bytes = 0, locked = 0, acquisitions = 0;
    for (int c; (c = fgetc(capture)) != EOF; ++bytes) {
        for (int i = 7; i >= 0; --i) {
            const bool was_locked = rds.info.synced;
            rds_push_bit(&rds, (c >> i) & 1);
            locked += rds.info.synced;
            acquisitions += !was_locked && rds.info.synced;
            ps |= rds.info.ps[0] != '\0';
            partial |= rds.info.rt[0] != '\0';
            rt |= rds.info.rt_complete;
        }
    }
    const bool read_error = ferror(capture);
    fclose(capture);
    printf("bytes=%u sync=%u PS=%u RT=%u groups=%lu ok=%lu fixed=%lu bad=%lu"
           " locked_bits=%u acquisitions=%u partial_RT=%u\n",
           bytes, locked != 0, ps, rt, (unsigned long)rds.info.groups,
           (unsigned long)rds.info.blocks_ok, (unsigned long)rds.info.blocks_fixed,
           (unsigned long)rds.info.blocks_bad, locked, acquisitions, partial);
    return read_error || !bytes || !locked;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--capture")) return replay_capture(argv[2]);
    if (argc != 1) return 2;
    sdk_counts();
    sync_keeps_aligned_candidate();
    sparse_ps();
    ps_confirms_repaired_words();
    sparse_rt();
    rt_confirms_repaired_words();
    phase_switches_keep_symbol_order();
    puts("FM RDS recovery: 7 passed");
    return 0;
}
