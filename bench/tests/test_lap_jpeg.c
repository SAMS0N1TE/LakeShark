/* API 2.19, lap_jpeg_*: the size read from the header, pictures there and
 * back, scaling, odd edges, what is refused, and broken files. */
#include "ls_lap_api.h"
#include "ls_lap_jpeg.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint32_t ms(void) { return 1000; }
extern uint32_t (*ls_lap_api_host_clock)(void);
static unsigned checks;
#define OK(x) do { assert(x); checks++; } while (0)

static uint16_t rgb(int r, int g, int b) { return (uint16_t)(r >> 3 << 11 | g >> 2 << 5 | b >> 3); }
static int off(uint16_t a, uint16_t b)
{
    const int r = abs((a >> 11) - (b >> 11)) * 8, g = abs((a >> 5 & 63) - (b >> 5 & 63)) * 4, l = abs((a & 31) - (b & 31)) * 8;
    return r > g ? r > l ? r : l : g > l ? g : l;
}

int main(void)
{
    ls_lap_api_host_clock = ms;
    ls_lap_api_begin("jpegs", 1, 0);
    int w = 0, h = 0;
    uint8_t *jpg = NULL;
    OK(lap_jpeg_info("x", 1, &w, &h) == LAP_SYS_EINVAL);            /* not in a callback */
    ls_lap_api_callback(true);

    enum { W = 121, H = 67, CAP = 60000 };
    uint16_t *px = ls_lap_malloc(W * H * 2), *back = ls_lap_malloc(W * H * 2);
    jpg = ls_lap_malloc(CAP);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) px[y * W + x] = rgb(x * 2, y * 3, 255 - x - y);

    for (int q = 80; q <= 95; q += 15) {
        const int n = lap_jpeg_encode(px, W, H, q, jpg, CAP);
        OK(n > 500 && n < CAP && jpg[0] == 0xFF && jpg[1] == 0xD8 && jpg[n - 2] == 0xFF && jpg[n - 1] == 0xD9);
        OK(lap_jpeg_info(jpg, (size_t)n, &w, &h) == 0 && w == W && h == H);
        OK(lap_jpeg_decode(jpg, (size_t)n, back, W, H) == 0);
        int worst = 0;
        for (int i = 0; i < W * H; i++) if (off(px[i], back[i]) > worst) worst = off(px[i], back[i]);
        OK(worst <= 24);                                            /* the last column and row too */
        /* a third of the size: the mean of nine pixels, so nearer still */
        OK(lap_jpeg_decode(jpg, (size_t)n, back, W / 3, H / 3) == 0);
        for (int y = 0; y < H / 3; y++)
            for (int x = 0; x < W / 3; x++) OK(off(back[y * (W / 3) + x], px[(y * 3 + 1) * W + x * 3 + 1]) <= 24);
        /* and larger */
        uint16_t *big = ls_lap_malloc(W * 2 * H * 2);
        OK(lap_jpeg_decode(jpg, (size_t)n, big, W * 2, H) == 0 && off(big[W * 2 * 30 + 100], px[W * 30 + 50]) <= 24);
        ls_lap_free(big);
        OK(lap_jpeg_encode(px, W, H, q, jpg, 100) == LAP_SYS_ELIMIT);
    }
    /* one pixel is a picture */
    uint16_t one = rgb(200, 100, 40), got = 0;
    int n = lap_jpeg_encode(&one, 1, 1, 90, jpg, CAP);
    OK(n > 0 && lap_jpeg_info(jpg, (size_t)n, &w, &h) == 0 && w == 1 && h == 1);
    OK(lap_jpeg_decode(jpg, (size_t)n, &got, 1, 1) == 0 && off(one, got) <= 16);

    /* what is refused */
    OK(lap_jpeg_encode(px, 0, H, 80, jpg, CAP) == LAP_SYS_EINVAL);
    OK(lap_jpeg_encode(px, W, H, 0, jpg, CAP) == LAP_SYS_EINVAL);
    OK(lap_jpeg_encode(px, W, H, 101, jpg, CAP) == LAP_SYS_EINVAL);
    OK(lap_jpeg_encode(px, LAP_JPEG_MAX + 1, 1, 80, jpg, CAP) == LAP_SYS_EINVAL);
    OK(lap_jpeg_decode(jpg, (size_t)n, NULL, 1, 1) == LAP_SYS_EINVAL);
    OK(lap_jpeg_decode(jpg, 0, back, 1, 1) == LAP_SYS_EINVAL);
    OK(lap_jpeg_decode((void *)(uintptr_t)16, 100, back, 1, 1) == LAP_SYS_EINVAL);
    ls_jpeg_head_t k;
    OK(ls_jpeg_head(jpg, (size_t)n, &k));
    const size_t sof = k.size_at - 5;
    OK(jpg[sof + 1] == 0xC0);
    jpg[sof + 1] = 0xC2;
    OK(lap_jpeg_info(jpg, (size_t)n, &w, &h) == LAP_SYS_EUNSUPPORTED && w == 1);
    OK(lap_jpeg_decode(jpg, (size_t)n, back, 1, 1) == LAP_SYS_EUNSUPPORTED);
    jpg[sof + 1] = 0xC0;
    jpg[k.size_at + 2] = 0x20;
    OK(lap_jpeg_info(jpg, (size_t)n, &w, &h) == LAP_SYS_ELIMIT && w > LAP_JPEG_MAX);
    OK(lap_jpeg_decode(jpg, (size_t)n, back, 1, 1) == LAP_SYS_ELIMIT);
    jpg[k.size_at + 2] = 0;

    /* every cut and many changed bytes: an answer, never a fall */
    n = lap_jpeg_encode(px, W, H, 60, jpg, CAP);
    for (int cut = 1; cut < n; cut += cut < 700 ? 1 : 37) {
        char *part = malloc((size_t)cut);                          /* not the app's memory */
        OK(lap_jpeg_info(part, (size_t)cut, &w, &h) == LAP_SYS_EINVAL);
        free(part);
        uint8_t *mine = ls_lap_malloc((size_t)cut);
        memcpy(mine, jpg, (size_t)cut);
        const int rc = lap_jpeg_decode(mine, (size_t)cut, back, 20, 11);
        OK(rc == 0 || rc == LAP_SYS_EIO);
        ls_lap_free(mine);
    }
    unsigned seed = 7;
    uint8_t *bad = ls_lap_malloc((size_t)n);
    for (int i = 0; i < 3000; i++) {
        memcpy(bad, jpg, (size_t)n);
        for (int j = 0; j < 3; j++) { seed = seed * 1103515245u + 12345u; bad[(seed >> 8) % (i & 1 ? 700u : (unsigned)n)] = (uint8_t)(seed >> 3); }
        const int rc = lap_jpeg_decode(bad, (size_t)n, back, 20, 11);
        OK(rc == 0 || rc == LAP_SYS_EIO || rc == LAP_SYS_EUNSUPPORTED || rc == LAP_SYS_ELIMIT);
    }
    const lap_menu_t row = { "File", 0, 0, LAP_MENU_TITLE };
    OK(lap_menu_bar(&row, 1) == LAP_SYS_EINVAL || lap_menu_bar(&row, 1) == LAP_SYS_EUNSUPPORTED);      /* no draw, no desk */
    OK(lap_menu_is_open() == 0);
    ls_lap_api_callback(false);
    ls_lap_api_cleanup();
    OK(ls_lap_api_bytes() == 0 && ls_lap_api_bad_frees() == 0);
    printf("test_lap_jpeg: %u checks\n", checks);
    return 0;
}
