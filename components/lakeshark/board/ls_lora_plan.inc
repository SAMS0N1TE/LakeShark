/* ------------------------------------------------------------ ladder -- */

/* The SX126x LoRa bandwidth ladder, once. The sweep plan below is built on it
   and so is the SX126x backend; the LR20xx has its own filter table. */

const ls_lora_bw_rung_t ls_lora_sx126x_bw_ladder[] = {
    {   7810, 0x00 }, {  10420, 0x08 }, {  15630, 0x01 }, {  20830, 0x09 },
    {  31250, 0x02 }, {  41670, 0x0A }, {  62500, 0x03 }, { 125000, 0x04 },
    { 250000, 0x05 }, { 500000, 0x06 },
};
const int ls_lora_sx126x_bw_ladder_n =
    (int)(sizeof(ls_lora_sx126x_bw_ladder) / sizeof(ls_lora_sx126x_bw_ladder[0]));
#define BW_LADDER   ls_lora_sx126x_bw_ladder
#define BW_LADDER_N ls_lora_sx126x_bw_ladder_n

/* -------------------------------------------------------- sweep plan -- */

/* At 500 kHz, which is the case it was measured in and the case it
   stays the figure for. The plan below adds to it as the filter narrows. */
#define SCAN_SETTLE_US   300
#define SCAN_BW_WIDEST   500000u

/* Preserve the measured wideband acquisition interval in filter samples.
   The former additive 8/BW estimate read 41.67kHz before RSSI was ready. */
uint32_t ls_lora_scan_settle_us(uint32_t bw_hz)
{
    if (!bw_hz || bw_hz>SCAN_BW_WIDEST)bw_hz=SCAN_BW_WIDEST;
    return (SCAN_SETTLE_US*SCAN_BW_WIDEST+bw_hz-1)/bw_hz;
}

void ls_lora_scan_plan(uint32_t min_hz, uint32_t max_hz, int n,
                       ls_lora_scan_plan_t *out)
{
    if (!out) return;
    out->bw_hz = SCAN_BW_WIDEST;
    out->looks = 1;
    /* A single bin or an empty band has no spacing to plan from, and gets
       what every sweep got before: the widest filter and one look. */
    if (n > 1 && max_hz > min_hz) {
        const uint64_t span = (uint64_t)(max_hz - min_hz);
        const uint64_t gaps = (uint64_t)(n - 1);

        for (int r = 0; r < BW_LADDER_N; r++) {
            if ((uint64_t)BW_LADDER[r].hz * gaps >= span) {
                out->bw_hz = BW_LADDER[r].hz;
                break;
            }
        }
        const uint64_t covered = (uint64_t)out->bw_hz * gaps;
        if (covered < span) {
            uint64_t looks = (span + covered - 1) / covered;
            if (looks > LS_LORA_SCAN_LOOKS_MAX) looks = LS_LORA_SCAN_LOOKS_MAX;
            out->looks = (int)looks;
        }
    }
    out->settle_us = ls_lora_scan_settle_us(out->bw_hz);
}

uint32_t ls_lora_scan_look_hz(uint32_t min_hz, uint32_t max_hz, int n, int i,
                              int looks, int k)
{
    if (looks <= 1 || n <= 1 || max_hz <= min_hz)
        return ls_lora_scan_bin_hz(min_hz, max_hz, n, i);
    if (i < 0) i = 0;
    if (i >= n) i = n - 1;
    if (k < 0) k = 0;
    if (k >= looks) k = looks - 1;
    /* Bin i owns the slice from half a spacing below its centre to half a spacing above, and look k sits in the middle of the k-th of `looks` equal parts of it: */

    const int64_t span = (int64_t)(max_hz - min_hz);
    const int64_t num  = 2LL * looks * i - looks + 2LL * k + 1;
    const int64_t den  = 2LL * looks * (n - 1);
    int64_t off = (span * num) / den;
    if (off < 0)    off = 0;
    if (off > span) off = span;
    return min_hz + (uint32_t)off;
}

/* Arithmetic only, so every board has it. It sat inside the fitted-radio
   half, and rec_watch_runtime.c calls it on every board: the five boards
   without an SX1262 stopped linking. An LR20xx has a filter table of its own,
   used only while one is bound; every other board, with a part or without,
   gets the SX126x ladder below. */
uint32_t ls_lora_fsk_bw_snap(uint32_t hz)
{
#if LR20XX_BACKEND_BUILT
    if (ls_lora_chip() == LS_LORA_CHIP_LR20XX) return lr20xx_fsk_rx_bw(hz).hz;
#endif
    static const uint32_t RUNG[] = {
        4800,5800,7300,9700,11700,14600,19500,23400,29300,39000,46900,
        58600,78200,93800,117300,156200,187200,234300,312000,373600,467000
    };
    for (size_t i = 0; i < sizeof(RUNG)/sizeof(RUNG[0]); i++)
        if (RUNG[i] >= hz) return RUNG[i];
    return RUNG[sizeof(RUNG)/sizeof(RUNG[0]) - 1];
}

/* See ls_lora.h. Both pure, both used once per bin. They describe the SX126x
   synthesiser step and the evenly spaced bin grid, with or without a part on
   the board, so they stay out of the conditional. */
uint32_t ls_lora_freq_steps(uint32_t hz)
{
    return (uint32_t)(((uint64_t)hz << 25) / 32000000ull);
}

uint32_t ls_lora_scan_bin_hz(uint32_t min_hz, uint32_t max_hz, int n, int i)
{
    if (n <= 0) return min_hz;
    if (i < 0) i = 0;
    if (i >= n) i = n - 1;
    if (n == 1 || max_hz <= min_hz) return min_hz;

    const uint64_t span = (uint64_t)(max_hz - min_hz);
    return min_hz + (uint32_t)((span * (uint64_t)i) / (uint64_t)(n - 1));
}
