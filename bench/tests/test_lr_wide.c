/* The LR2021's wide looks put side by side: every column is filled, a carrier
 * stands in its own column, and the converter's own zero never gets in. */
#include "ls_test.h"
#include "../../components/lakeshark/board/lr_wide.h"
#include <string.h>

static float power[256], acc[256];
static void fill(uint8_t *b, uint8_t floor)
{
    memset(b, floor, 256);
    for (int k = -87; k <= -84; k++) b[k & 255] = (uint8_t)(floor + 56);    /* 28 dB, as measured */
}
static void row(uint32_t lo, uint32_t hi, int n, uint32_t tone)
{
    const int looks = lr_wide_looks(lo, hi);
    uint8_t b[256];
    memset(acc, 0, sizeof(acc));
    for (int k = 0; k < looks; k++) {
        fill(b, 60);
        const int64_t off = (int64_t)tone - lr_wide_look_hz(lo, hi, looks, k);
        const int bin = (int)floor((double)off / LR_WIDE_BIN_HZ + 0.5);
        if (tone && bin >= -88 && bin <= 88) b[bin & 255] = 140;
        lr_wide_add(acc, n, lo, hi, looks, k, b, power);
    }
}

LS_CASE(a_band_from_the_looks)
{
    for (int i = 0; i < 256; i++) power[i] = powf(10.0f, (float)i / 20.0f);
    LS_EQ_INT(lr_wide_looks(902000000u, 928000000u), 5);
    LS_EQ_INT(lr_wide_look_hz(902000000u, 928000000u, 5, 0), 904600000);
    LS_EQ_INT(lr_wide_look_hz(902000000u, 928000000u, 5, 4), 925400000);
    LS_EQ_INT(lr_wide_looks(915000000u, 916000000u), 0);
    LS_EQ_INT(lr_wide_looks(863000000u, 870000000u), 2);
    LS_EQ_INT(lr_wide_looks(2400000000u, 2483500000u), 17);
    LS_EQ_INT(lr_wide_looks(150000000u, 960000000u), 0);
    static const uint32_t BAND[][2] = { { 902000000u, 928000000u }, { 863000000u, 873000000u }, { 420000000u, 450000000u }, { 2400000000u, 2483500000u } };
    static const int COLS[] = { 256, 128, 64 };
    for (unsigned b = 0; b < 4; b++) for (unsigned c = 0; c < 3; c++) {
        const uint32_t lo = BAND[b][0], hi = BAND[b][1];
        const int n = COLS[c];
        row(lo, hi, n, 0);
        for (int i = 0; i < n; i++) LS_CHECK(fabsf(acc[i] - power[60]) < 1);      /* each column once, and flat */
        for (int i = 0; i < n; i += 7) {
            row(lo, hi, n, lr_wide_col_hz(lo, hi, n, i));
            int best = 0;
            for (int j = 1; j < n; j++) if (acc[j] > acc[best]) best = j;
            LS_CHECK(best >= i - 1 && best <= i + 1);
            LS_CHECK(acc[best] > 8 * power[60]);
        }
    }
}
