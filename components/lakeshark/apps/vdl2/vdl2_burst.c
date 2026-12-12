#include "vdl2_priv.h"

#include <string.h>

#define RS_K 249
#define RS_N 255
#define GOOD_FCS 0xF0B8u
#define MIN_AVLC 11
#define HDR_BITS 25

static const uint32_t HROW[5] = {
    0b0000000011111111111110000u,
    0b0011111100001111111101000u,
    0b1100011100110000111100100u,
    0b1101101101010011001100010u,
    0b0110100111100101010100001u
};

static const uint32_t SYND[32] = {
    0b0000000000000000000000000u, 0b0000000000000000000000001u,
    0b0000000000000000000000010u, 0b0100000000000000000000100u,
    0b0000000000000000000000100u, 0b0100000000000000000000010u,
    0b1000000000000000000000000u, 0b0100000000000000000000000u,
    0b0000000000000000000001000u, 0b0010000000000000000000000u,
    0b0001000000000000000000000u, 0b0000100000000000000000000u,
    0b0000010000000000000000000u, 0b1000100000000000000000000u,
    0b0000001000000000000000000u, 0b0000000100000000000000000u,
    0b0000000000000000000010000u, 0b0000000010000000000000000u,
    0b0100000000100000000000000u, 0b0000000001000000000000000u,
    0b0100000001000000000000000u, 0b0000000000100000000000000u,
    0b0000000000010000000000000u, 0b1000000010000000000000000u,
    0b0000000000001000000000000u, 0b0000000000000100000000000u,
    0b0000000000000010000000000u, 0b0000000000000001000000000u,
    0b0000000000000000100000000u, 0b0000000000000000010000000u,
    0b0000000000000000001000000u, 0b0000000000000000000100000u
};

static int parity32(uint32_t v)
{
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return (int)(v & 1u);
}

static int fec_count(int len)
{
    if (len < 3) return 0;
    if (len < 31) return 2;
    if (len < 68) return 4;
    return 6;
}

static uint32_t rev_bits(uint32_t v, int n)
{
    uint32_t r = 0;
    for (int i = 0; i < n; i++) r |= ((v >> i) & 1u) << (n - 1 - i);
    return r;
}

int v2_header_decode(vdl2_t *v)
{
    uint32_t w = 0;
    for (int i = 0; i < HDR_BITS; i++) w = (w << 1) | v->bits[i];
    w &= (1u << 22) - 1u;
    uint32_t syn = 0;
    for (int i = 0; i < 5; i++) syn |= (uint32_t)parity32(w & HROW[i]) << (4 - i);
    w ^= SYND[syn];
    v->hdr_fixed = syn != 0;
    if (w & ~((1u << 22) - 1u)) return -1;
    const int len = (int)rev_bits((w >> 5) & 0x1FFFFu, 17);
    if (len <= 0 || len > 0x1FFF) return -1;
    v->datalen = len;
    return 0;
}

static int deint(const uint8_t *in, int len, int rows, uint8_t (*out)[RS_N], int fill, int offset)
{
    if (rows <= 0 || fill <= 0) return -1;
    int last = len % fill;
    if (last == 0) last = fill;
    if (fill + offset > RS_N) return -2;
    if (len > rows * fill) return -3;
    if (rows > 1 && len - last < (rows - 1) * fill) return -4;
    int row = 0, col = offset;
    last += offset;
    for (int i = 0; i < len; i++) {
        if (row == rows - 1 && col >= last) {
            out[row][col] = 0;
            row = 0;
            col++;
        }
        out[row++][col] = in[i];
        if (row == rows) {
            row = 0;
            col++;
        }
    }
    return 0;
}

static int next_frame(const uint8_t *src, int *pos, int end, uint8_t *dst, int cap)
{
    for (;;) {
        int ones = 0, j = 0, i = *pos;
        bool again = false;
        for (; i < end; i++) {
            const uint8_t b = src[i];
            if (b == 0 && ones == 5) {
                ones = 0;
                continue;
            }
            if (b == 1 && ++ones > 6) return -1;
            if (j >= cap) return -1;
            dst[j] = b;
            if (b == 0) {
                if (ones == 6) {
                    if (j == 7) {
                        *pos = i + 1;
                        again = true;
                        break;
                    }
                    if (j < 7) return -1;
                    *pos = i + 1;
                    return j - 7;
                }
                ones = 0;
            }
            j++;
        }
        if (!again) {
            *pos = end;
            return -2;
        }
    }
}

static void emit_frame(vdl2_t *v, int nbits)
{
    if (nbits % 8 != 0) return;
    const int n = nbits / 8;
    if (n < MIN_AVLC || n > VDL2_MAX_FRAME) return;
    for (int i = 0; i < n; i++) {
        uint8_t b = 0;
        for (int k = 0; k < 8; k++) b |= (uint8_t)((v->fbits[8 * i + k] & 1u) << k);
        v->fbuf[i] = b;
    }
    if (vdl2_crc16(v->fbuf, (size_t)n, 0xFFFFu) != GOOD_FCS) {
        v->st.bad_fcs++;
        return;
    }
    v->st.frames++;
    vdl2_avlc_parse(v, v->fbuf, n - 2);
}

static void data_decode(vdl2_t *v)
{
    const int dbytes = v->datalen_octets;
    const int fbytes = v->fec_octets;
    uint8_t data[1060], fec[40];
    const uint8_t *bp = v->bits + HDR_BITS;
    for (int i = 0; i < dbytes; i++) {
        uint8_t b = 0;
        for (int k = 0; k < 8; k++) b |= (uint8_t)((bp[8 * i + k] & 1u) << k);
        data[i] = b;
    }
    bp += 8 * dbytes;
    for (int i = 0; i < fbytes; i++) {
        uint8_t b = 0;
        for (int k = 0; k < 8; k++) b |= (uint8_t)((bp[8 * i + k] & 1u) << k);
        fec[i] = b;
    }
    memset(v->rs_tab, 0, sizeof(v->rs_tab));
    if (deint(data, dbytes, v->num_blocks, v->rs_tab, RS_K, 0) < 0) return;
    int fec_rows = v->num_blocks;
    if (fec_count(v->last_len) == 0) fec_rows--;
    if (deint(fec, fbytes, fec_rows, v->rs_tab, RS_N - RS_K, RS_K) < 0) return;

    int nb = 0;
    for (int r = 0; r < v->num_blocks; r++) {
        const int nf = (r == v->num_blocks - 1) ? fec_count(v->last_len) : RS_N - RS_K;
        if (nf > 0) {
            int er[6];
            int ne = 0;
            for (int e = 0; e < RS_N - RS_K - nf; e++) er[ne++] = RS_K + nf + e;
            const int c = vdl2_rs_decode(v->rs_tab[r], er, ne);
            if (c < 0) {
                v->st.blocks_bad++;
                return;
            }
            v->st.blocks_ok++;
            if (c > ne) v->st.corrected += (uint32_t)(c - ne);
        }
        const int take = (r == v->num_blocks - 1) ? v->last_len : RS_K;
        for (int i = 0; i < take; i++)
            for (int k = 0; k < 8; k++) v->hb[nb++] = (v->rs_tab[r][i] >> k) & 1u;
    }
    if (nb > v->datalen) nb = v->datalen;

    int pos = 0;
    for (;;) {
        const int n = next_frame(v->hb, &pos, nb, v->fbits, V2_FRAME_BITS);
        if (n == -1) {
            v->st.other++;
            return;
        }
        if (n < 0) return;
        emit_frame(v, n);
        if (pos >= nb) return;
    }
}

static void burst_reset(vdl2_t *v)
{
    v->state = V2_SEARCH;
    v->dec_state = V2_DEC_HEADER;
    v->nbits = 0;
    v->need_bits = 27;
    v->sk = 0;
    v->pherr[1] = v->pherr[2] = 1000.0f;
}

void v2_burst_decode(vdl2_t *v)
{
    if (v->dec_state == V2_DEC_HEADER) {
        if (v2_header_decode(v) < 0) {
            v->st.bad_header++;
            burst_reset(v);
            return;
        }
        v->st.headers++;
        v->datalen_octets = (v->datalen + 7) / 8;
        v->num_blocks = v->datalen_octets / RS_K;
        v->fec_octets = v->num_blocks * (RS_N - RS_K);
        v->last_len = v->datalen_octets % RS_K;
        if (v->last_len != 0) v->num_blocks++;
        v->fec_octets += fec_count(v->last_len);
        if (v->last_len == 0) v->last_len = RS_K;
        if (v->num_blocks > V2_MAX_BLOCKS || v->fec_octets == 0) {
            v->st.bad_header++;
            burst_reset(v);
            return;
        }
        v->need_bits = HDR_BITS + 8 * (v->datalen_octets + v->fec_octets);
        if (v->need_bits > V2_BITS_CAP) {
            v->st.bad_header++;
            burst_reset(v);
            return;
        }
        v->dec_state = V2_DEC_DATA;
        if (v->nbits < v->need_bits) return;
    }
    data_decode(v);
    v2_afc_update(v);
    burst_reset(v);
}
