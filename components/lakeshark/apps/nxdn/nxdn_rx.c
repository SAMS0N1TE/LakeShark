#include "nxdn.h"

#include <stdlib.h>
#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#define NXDN_WORK EXT_RAM_BSS_ATTR
#else
#define NXDN_WORK
#endif

static NXDN_WORK int8_t s_soft[2 * NXDN_BODY_SYMS];

void nxdn_rx_reset(nxdn_rx_t *rx)
{
    if (!rx) return;
    nxdn_voice_fn voice = rx->voice;
    void *ctx = rx->ctx;
    memset(rx, 0, sizeof(*rx));
    rx->ran = -1;
    rx->sf_next = -1;
    rx->voice = voice;
    rx->ctx = ctx;
}

static bool lich(const int8_t *soft, nxdn_lich_t *out)
{
    if (nxdn_lich_decode(soft, out)) return true;
    int8_t fix[16];
    memcpy(fix, soft, sizeof(fix));
    static const uint8_t COVERED[5] = {0, 1, 2, 3, 7};
    int weak = 0, sum = 0;
    for (int k = 0; k < 5; k++) {
        const int i = COVERED[k];
        sum += abs(fix[2 * i]);
        if (abs(fix[2 * i]) < abs(fix[2 * weak])) weak = i;
    }
    if (abs(fix[2 * weak]) * 5 * 3 > sum) return false;
    fix[2 * weak] = (int8_t)(fix[2 * weak] > 0 ? -1 : 1);
    return nxdn_lich_decode(fix, out);
}

static unsigned layer3(nxdn_rx_t *rx, const uint8_t *m, int len)
{
    unsigned got = 0;
    rx->last_msg = m[0] & 0x3Fu;
    nxdn_call_t c;
    if (nxdn_l3_call(m, len, &c)) {
        if (c.msg == NXDN_MSG_TX_REL || c.msg == NXDN_MSG_TX_REL_EX) {
            if (rx->call_live) got |= NXDN_GOT_REL;
            rx->call_live = false;
        } else if (c.msg == NXDN_MSG_VCALL || c.msg == NXDN_MSG_DCALL_HDR) {
            if (!rx->call_live || rx->call.src != c.src || rx->call.dst != c.dst ||
                rx->call.group != c.group)
                rx->calls++;
            rx->call = c;
            rx->call_live = true;
            got |= NXDN_GOT_CALL;
        } else {
            rx->call = c;
            got |= NXDN_GOT_CALL;
        }
    }
    nxdn_site_t s;
    if (nxdn_l3_site(m, len, &s)) {
        rx->site = s;
        got |= NXDN_GOT_SITE;
    }
    return got;
}

static void put_bits(uint8_t *dst, int at, const uint8_t *src, int from, int n)
{
    for (int i = 0; i < n; i++) {
        const int sb = from + i, db = at + i;
        if (src[sb >> 3] & (0x80u >> (sb & 7))) dst[db >> 3] |= (uint8_t)(0x80u >> (db & 7));
        else dst[db >> 3] &= (uint8_t)~(0x80u >> (db & 7));
    }
}

static unsigned sacch(nxdn_rx_t *rx, bool superframe)
{
    uint8_t w[4];
    if (!nxdn_sacch_decode(s_soft + 16, w)) {
        rx->sacch_bad++;
        return 0;
    }
    rx->sacch_ok++;
    const uint8_t sr = (uint8_t)(w[0] >> 6), ran = (uint8_t)(w[0] & 0x3Fu);
    rx->ran = ran;
    unsigned got = NXDN_GOT_SACCH;
    if (!superframe) return got;
    if (sr == 3) {
        memset(rx->sf_buf, 0, sizeof(rx->sf_buf));
        put_bits(rx->sf_buf, 0, w, 8, 18);
        rx->sf_next = 2;
        rx->sf_ran = ran;
    } else if (rx->sf_next == (int8_t)sr && rx->sf_ran == ran) {
        put_bits(rx->sf_buf, (3 - sr) * 18, w, 8, 18);
        if (sr == 0) {
            rx->sf_next = -1;
            rx->superframes++;
            got |= layer3(rx, rx->sf_buf, 9);
        } else {
            rx->sf_next = (int8_t)(sr - 1);
        }
    } else {
        rx->sf_next = -1;
    }
    return got;
}

static unsigned facch(nxdn_rx_t *rx, int half)
{
    uint8_t m[10];
    if (!nxdn_facch1_decode(s_soft + 76 + 144 * half, m)) {
        rx->facch_bad++;
        return 0;
    }
    rx->facch_ok++;
    return NXDN_GOT_FACCH | layer3(rx, m, 10);
}

static void voice(nxdn_rx_t *rx, int half)
{
    for (int k = 2 * half; k < 2 * half + 2; k++) {
        uint8_t d[NXDN_VCW_DIBITS];
        const int8_t *s = s_soft + 2 * (38 + NXDN_VCW_DIBITS * k);
        for (int i = 0; i < NXDN_VCW_DIBITS; i++)
            d[i] = (uint8_t)(((s[2 * i] > 0) << 1) | (s[2 * i + 1] > 0));
        rx->voice_cw++;
        if (rx->voice) rx->voice(rx->ctx, d);
    }
}

unsigned nxdn_rx_frame(nxdn_rx_t *rx, const int8_t soft[2 * NXDN_BODY_SYMS])
{
    if (!rx || !soft) return 0;
    rx->frames++;
    memcpy(s_soft, soft, sizeof(s_soft));
    nxdn_descramble_soft(s_soft, NXDN_BODY_SYMS);
    nxdn_lich_t li;
    if (!lich(s_soft, &li)) {
        rx->lich_bad++;
        return 0;
    }
    rx->lich = li;
    unsigned got = NXDN_GOT_LICH;
    if (li.rfct == NXDN_RFCT_RCCH) {
        if (li.fct == 0 && li.outbound) {
            uint8_t m[19];
            if (nxdn_cac_decode(s_soft + 16, m)) {
                rx->cac_ok++;
                rx->ran = m[0] & 0x3Fu;
                got |= NXDN_GOT_CAC | layer3(rx, m + 1, 18);
            } else {
                rx->cac_bad++;
            }
        }
        return got;
    }
    if (li.fct == NXDN_USC_UDCH) {
        uint8_t m[23];
        if (nxdn_udch_decode(s_soft + 16, m)) {
            rx->udch_ok++;
            rx->ran = m[0] & 0x3Fu;
            got |= NXDN_GOT_UDCH | layer3(rx, m + 1, 22);
        } else {
            rx->udch_bad++;
        }
        return got;
    }
    got |= sacch(rx, li.fct != NXDN_USC_SACCH_NS);
    if (li.fct == NXDN_USC_SACCH_IDLE) return got;
    switch (li.option) {
    case NXDN_STEAL_NONE:
        voice(rx, 0);
        voice(rx, 1);
        got |= NXDN_GOT_VOICE;
        break;
    case NXDN_STEAL_FACCH1_1:
        got |= facch(rx, 0);
        voice(rx, 1);
        got |= NXDN_GOT_VOICE;
        break;
    case NXDN_STEAL_FACCH1_2:
        voice(rx, 0);
        got |= NXDN_GOT_VOICE | facch(rx, 1);
        break;
    default: {
        const unsigned a = facch(rx, 0);
        got |= a;
        if (!a || memcmp(s_soft + 76, s_soft + 220, 144)) got |= facch(rx, 1);
        break;
    }
    }
    return got;
}
