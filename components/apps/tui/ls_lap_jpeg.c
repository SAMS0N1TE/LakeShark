/* lap_jpeg_info, lap_jpeg_decode, lap_jpeg_encode. */
#include <string.h>

#include "ls_lap_api.h"
#include "ls_lap_jpeg.h"
#include "../../../app-sdk/include/lakeshark_app.h"

bool ls_jpeg_head(const uint8_t *d, size_t n, ls_jpeg_head_t *out)
{
    memset(out, 0, sizeof(*out));
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;
    size_t at = 2;
    while (at + 4 <= n) {
        if (d[at] != 0xFF) return false;
        const uint8_t m = d[at + 1];
        if (m == 0xFF) { at++; continue; }                          /* fill */
        if (m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { at += 2; continue; }
        if (m == 0xD9 || m == 0xDA) return false;                   /* the picture before its header */
        const size_t len = (size_t)d[at + 2] << 8 | d[at + 3];
        if (len < 2 || at + 2 + len > n) return false;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (len < 11) return false;
            const uint8_t *p = d + at + 4;
            out->size_at = at + 5;
            out->h = p[1] << 8 | p[2];
            out->w = p[3] << 8 | p[4];
            out->comps = p[5];
            out->across = p[7] >> 4;
            out->down = p[7] & 15;
            out->baseline = m == 0xC0 && p[0] == 8 && (p[5] == 1 || p[5] == 3);
            return out->w > 0 && out->h > 0;
        }
        at += 2 + len;
    }
    return false;
}

int lap_jpeg_info(const void *jpeg, size_t bytes, int *w, int *h)
{
    ls_jpeg_head_t k;
    if (!ls_lap_api_inside() || !bytes || !ls_lap_api_readable(jpeg, bytes) ||
        !ls_lap_api_readable(w, sizeof(*w)) || !ls_lap_api_readable(h, sizeof(*h))) return LAP_SYS_EINVAL;
    if (!ls_jpeg_head(jpeg, bytes, &k)) return LAP_SYS_EIO;
    *w = k.w;
    *h = k.h;
    return !k.baseline ? LAP_SYS_EUNSUPPORTED : k.w > LAP_JPEG_MAX || k.h > LAP_JPEG_MAX ? LAP_SYS_ELIMIT : 0;
}

/* The mean of the pixels under each new one; the nearest when it grows. */
static void fit(const uint16_t *src, int sw, int sh, int stride, uint16_t *out, int w, int h)
{
    for (int y = 0; y < h; y++) {
        const int y0 = (int)((int64_t)y * sh / h);
        int y1 = (int)((int64_t)(y + 1) * sh / h);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < w; x++) {
            const int x0 = (int)((int64_t)x * sw / w);
            int x1 = (int)((int64_t)(x + 1) * sw / w);
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0;
            for (int j = y0; j < y1; j++) {
                const uint16_t *row = src + (size_t)j * (size_t)stride;
                for (int i = x0; i < x1; i++) { r += row[i] >> 11; g += row[i] >> 5 & 63; b += row[i] & 31; }
            }
            const uint32_t n = (uint32_t)(x1 - x0) * (uint32_t)(y1 - y0), half = n / 2;
            out[(size_t)y * (size_t)w + (size_t)x] = (uint16_t)((r + half) / n << 11 | (g + half) / n << 5 | (b + half) / n);
        }
    }
}

int lap_jpeg_decode(const void *jpeg, size_t bytes, uint16_t *out, int w, int h)
{
    int pw, ph;
    if (w < 1 || h < 1 || w > LAP_JPEG_MAX || h > LAP_JPEG_MAX ||
        !ls_lap_api_readable(out, (size_t)w * (size_t)h * 2)) return LAP_SYS_EINVAL;
    const int rc = lap_jpeg_info(jpeg, bytes, &pw, &ph);
    if (rc) return rc;
    ls_jpeg_head_t k;
    ls_jpeg_head(jpeg, bytes, &k);
    int stride = 0;
    bool room = true;
    uint16_t *px = ls_jpeg_engine_decode(jpeg, bytes, &k, &stride, &room);
    if (!px) return room ? LAP_SYS_EIO : LAP_SYS_ELIMIT;
    if (w == k.w && h == k.h)
        for (int y = 0; y < h; y++) memcpy(out + (size_t)y * (size_t)w, px + (size_t)y * (size_t)stride, (size_t)w * 2);
    else fit(px, k.w, k.h, stride, out, w, h);
    ls_jpeg_free(px);
    return 0;
}

int lap_jpeg_encode(const uint16_t *pixels, int w, int h, int quality, void *out, size_t cap)
{
    if (!ls_lap_api_inside() || w < 1 || h < 1 || w > LAP_JPEG_MAX || h > LAP_JPEG_MAX || quality < 1 || quality > 100 ||
        !cap || !ls_lap_api_readable(pixels, (size_t)w * (size_t)h * 2) || !ls_lap_api_readable(out, cap)) return LAP_SYS_EINVAL;
    /* Whole blocks: the edge is repeated, and the header then says the real size. */
    const bool full = quality >= 90;
    const int m = full ? 8 : 16, pw = (w + m - 1) / m * m, ph = (h + m - 1) / m * m;
    const size_t room = (size_t)pw * (size_t)ph * (full ? 3 : 2) + 4096;
    uint16_t *px = ls_jpeg_alloc((size_t)pw * (size_t)ph * 2);
    uint8_t *jpg = ls_jpeg_alloc(room);
    int rc = LAP_SYS_ELIMIT;
    if (px && jpg) {
        for (int y = 0; y < ph; y++) {
            uint16_t *row = px + (size_t)y * (size_t)pw;
            memcpy(row, pixels + (size_t)(y < h ? y : h - 1) * (size_t)w, (size_t)w * 2);
            for (int x = w; x < pw; x++) row[x] = row[w - 1];
        }
        const size_t n = ls_jpeg_engine_encode(px, pw, ph, quality, full, jpg, room);
        ls_jpeg_head_t k;
        if (!n || !ls_jpeg_head(jpg, n, &k)) rc = LAP_SYS_EIO;
        else if (n <= cap) {
            uint8_t *s = jpg + k.size_at;
            s[0] = (uint8_t)(h >> 8); s[1] = (uint8_t)h;
            s[2] = (uint8_t)(w >> 8); s[3] = (uint8_t)w;
            memcpy(out, jpg, n);
            rc = (int)n;
        }
    }
    ls_jpeg_free(px);
    ls_jpeg_free(jpg);
    return rc;
}

#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
#include "driver/jpeg_decode.h"
#include "driver/jpeg_encode.h"
#include "esp_heap_caps.h"

/* The codec wants its output on whole cache lines. */
void *ls_jpeg_alloc(size_t n) { return heap_caps_aligned_calloc(128, 1, (n + 127) & ~(size_t)127, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
void ls_jpeg_free(void *p) { heap_caps_free(p); }

/* An engine for the length of one picture: the screen cast and LAKE TV keep
   their own, and the driver takes turns between them. */
uint16_t *ls_jpeg_engine_decode(const uint8_t *d, size_t n, const ls_jpeg_head_t *h, int *stride, bool *room)
{
    const int mx = h->comps == 1 ? 8 : h->across * 8, my = h->comps == 1 ? 8 : h->down * 8;
    const int pw = (h->w + 15) / 16 * 16, ph = (h->h + 15) / 16 * 16;
    if (mx > 16 || my > 16 || mx < 8 || my < 8) return NULL;
    const size_t cap = (size_t)pw * (size_t)ph * 2;
    uint16_t *px = ls_jpeg_alloc(cap);
    *room = px != NULL;
    if (!px) return NULL;
    jpeg_decode_engine_cfg_t ec = { .timeout_ms = 200 };
    jpeg_decoder_handle_t dec = NULL;
    const jpeg_decode_cfg_t cfg = { .output_format = JPEG_DECODE_OUT_FORMAT_RGB565,
                                    .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR, .conv_std = JPEG_YUV_RGB_CONV_STD_BT601 };
    uint32_t used = 0;
    const bool ok = jpeg_new_decoder_engine(&ec, &dec) == ESP_OK &&
                    jpeg_decoder_process(dec, &cfg, d, (uint32_t)n, (uint8_t *)px, (uint32_t)((cap + 127) & ~(size_t)127), &used) == ESP_OK && used;
    if (dec) jpeg_del_decoder_engine(dec);
    if (!ok) { ls_jpeg_free(px); return NULL; }
    *stride = (h->w + mx - 1) / mx * mx;
    return px;
}

size_t ls_jpeg_engine_encode(const uint16_t *px, int w, int h, int quality, bool full, uint8_t *out, size_t cap)
{
    jpeg_encode_engine_cfg_t ec = { .timeout_ms = 200 };
    jpeg_encoder_handle_t enc = NULL;
    jpeg_encode_cfg_t cfg = { .width = (uint32_t)w, .height = (uint32_t)h, .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
                              .sub_sample = full ? JPEG_DOWN_SAMPLING_YUV444 : JPEG_DOWN_SAMPLING_YUV420, .image_quality = (uint32_t)quality };
    uint32_t n = 0;
    if (jpeg_new_encoder_engine(&ec, &enc) != ESP_OK) return 0;
    if (jpeg_encoder_process(enc, &cfg, (const uint8_t *)px, (uint32_t)w * (uint32_t)h * 2, out, (uint32_t)(cap & ~(size_t)127), &n) != ESP_OK) n = 0;
    jpeg_del_encoder_engine(enc);
    return n;
}
#endif
