/* TRIAL: see ls_slide_big.h. */
#include "ls_slide_big.h"
#if defined(LS_SWIPE_TRIAL)
uint32_t ls_big_first[5];
uint32_t ls_big_looked, ls_big_stray;
/* Along a row a picture moves by whole words: twice as fast by the CPU. */
static int ls_big_even(const ls_slide_pic_t *p, int pos)
{
    pos = pos < 0 ? 0 : pos > p->extent ? p->extent : pos;
    return p->side >= LS_SLIDE_LEFT ? pos & ~1 : pos;
}
#endif

#if defined(LS_SWIPE_TRIAL)
#include <string.h>
#include "ls_panel.h"
static int s_w, s_h;                 /* the panel */
static struct {
    bool on, flip;
    bool old;                        /* something drew on the glass since the spare was copied */
    tui_rect win;
    uint16_t *fb[2];                 /* [1] is where the apps draw */
    int shown;                       /* the frame the panel was last given */
    int at[2];                       /* the position each frame holds */
    uint32_t flipped_at;             /* refresh count when it was given */
} B;
#endif

#if defined(LS_SWIPE_TRIAL) && !defined(ESP_PLATFORM)
/* The preview on a PC: the same two frames, copied by hand. */
ls_big_mode_t ls_big_mode = { .engine = LS_BIG_CPU, .flip = true };
bool ls_big_start(void)
{
    ls_panel_fb_t fb;
    if (!ls_panel_fb(&fb) || !fb.pixels) return false;
    s_w = fb.width; s_h = fb.height;
    return true;
}
void ls_big_copy(uint16_t *dst, const uint16_t *src, int sx, int sy, int dx, int dy, int w, int h)
{
    for (int y = 0; y < h && w > 0; y++) memmove(dst + (size_t)(dy + y) * s_w + dx, src + (size_t)(sy + y) * s_w + sx, (size_t)w * 2);
}
void ls_big_copy_go(uint16_t *dst, const uint16_t *src, int sx, int sy, int dx, int dy, int w, int h) { ls_big_copy(dst, src, sx, sy, dx, dy, w, h); }
void ls_big_copy_wait(void) { }
static void wrote(uint16_t *fb, int y, int rows) { (void)fb; (void)y; (void)rows; }
static bool landed(void) { return true; }
static uint32_t refreshed(void) { return 0; }
static void nap(void) { }
static void clock_reset(void) { }
static void clock_turn(void) { }
static void clock_start(void) { }
static void clock_drawn(int y0, int y1) { (void)y0; (void)y1; }
static void clock_shown(int y0, int y1) { (void)y0; (void)y1; }
static void clock_stop(void) { }
bool ls_big_pace(void) { return false; }
void ls_big_sample(int64_t received) { (void)received; }
void ls_big_reset(void) { ls_big_looked = ls_big_stray = 0; }
void ls_big_print(void) { }
#elif defined(LS_SWIPE_TRIAL)
#include <stdio.h>
#include "driver/ppa.h"
#include "esp_async_fbcpy.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_attr.h"

ls_big_mode_t ls_big_mode = { .engine = LS_BIG_DMA, .flip = true, .poll_ms = 4 };

static ppa_client_handle_t s_ppa;
static esp_async_fbcpy_handle_t s_dma;
static SemaphoreHandle_t s_dma_done;
static bool IRAM_ATTR dma_done(esp_async_fbcpy_handle_t h, esp_async_fbcpy_event_data_t *e, void *arg)
{
    (void)h; (void)e;
    BaseType_t woke = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)arg, &woke);
    return woke == pdTRUE;
}
/* what a run did */
static struct {
    ls_slide_ring_t copy, light, wait;
    uint32_t moves, torn, shown, refreshes, ppa_fail, late_flip;
    uint64_t bytes, drag_us, idle_us[2];
    uint32_t idle_from[2];
    int64_t t_begin;
    uint32_t r_begin;
    int64_t received, done;          /* of the newest move */
    int64_t pend_received, pend_done;
    int mid;                         /* the row `light` is judged at */
} N;

bool ls_big_start(void)
{
    ls_panel_fb_t fb;
    if (!ls_panel_fb(&fb) || !fb.pixels) return false;
    s_w = fb.width; s_h = fb.height;
    if (!s_ppa) {
        const ppa_client_config_t c = { .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1,
                                        .data_burst_length = PPA_DATA_BURST_LENGTH_128 };
        if (ppa_register_client(&c, &s_ppa) != ESP_OK) s_ppa = NULL;
    }
    if (!s_dma) {
        const esp_async_fbcpy_config_t c = { };
        s_dma_done = xSemaphoreCreateBinary();
        if (!s_dma_done || esp_async_fbcpy_install(&c, &s_dma) != ESP_OK) s_dma = NULL;
    }
    return true;
}

static void by_hand(uint16_t *dst, const uint16_t *src, int sx, int sy, int dx, int dy, int w, int h)
{
    uint16_t *o = dst + (size_t)dy * s_w + dx;
    const uint16_t *i = src + (size_t)sy * s_w + sx;
    if (w == s_w) memcpy(o, i, (size_t)w * h * 2);
    else for (int y = 0; y < h; y++, o += s_w, i += s_w) memcpy(o, i, (size_t)w * 2);
    (void)esp_cache_msync(dst + (size_t)dy * s_w, (size_t)s_w * h * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* The copy the engine has now; one at a time. The UI task starts them before
   it hands a finger over, the touch task after: never both. */
static struct { bool on; uint16_t *dst; const uint16_t *src; int sx, sy, dx, dy, w, h; } s_out;
void ls_big_copy_wait(void)
{
    if (!s_out.on) return;
    s_out.on = false;
    if (xSemaphoreTake(s_dma_done, pdMS_TO_TICKS(100)) == pdTRUE) return;
    N.ppa_fail++;
    by_hand(s_out.dst, s_out.src, s_out.sx, s_out.sy, s_out.dx, s_out.dy, s_out.w, s_out.h);
}
void ls_big_copy(uint16_t *dst, const uint16_t *src, int sx, int sy, int dx, int dy, int w, int h)
{
    ls_big_copy_go(dst, src, sx, sy, dx, dy, w, h);
    ls_big_copy_wait();
}

void ls_big_copy_go(uint16_t *dst, const uint16_t *src, int sx, int sy, int dx, int dy, int w, int h)
{
    ls_big_copy_wait();
    if (w <= 0 || h <= 0) return;
    N.bytes += (uint64_t)w * h * 2;
    if (ls_big_mode.engine == LS_BIG_DMA && s_dma && w >= 4 && w * h > 4096) {
        /* Whole rows both sides: the source written back, and nothing of the
           target's rows left in the cache to be written over it later. */
        (void)esp_cache_msync((void *)(src + (size_t)sy * s_w), (size_t)s_w * h * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        const uintptr_t a = (uintptr_t)(dst + (size_t)dy * s_w) & ~(uintptr_t)127;
        const uintptr_t b = ((uintptr_t)(dst + (size_t)(dy + h) * s_w) + 127) & ~(uintptr_t)127;
        (void)esp_cache_msync((void *)a, b - a, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        esp_async_fbcpy_trans_desc_t t = {
            .src_buffer = src, .dst_buffer = dst,
            .src_buffer_size_x = s_w, .src_buffer_size_y = s_h, .dst_buffer_size_x = s_w, .dst_buffer_size_y = s_h,
            .src_offset_x = sx, .src_offset_y = sy, .dst_offset_x = dx, .dst_offset_y = dy,
            .copy_size_x = w, .copy_size_y = h,
            .pixel_format_unique_id = { .color_space = COLOR_SPACE_RGB, .pixel_format = COLOR_PIXEL_RGB565 },
        };
        (void)xSemaphoreTake(s_dma_done, 0);         /* a late one from a copy given up on */
        if (esp_async_fbcpy(s_dma, &t, dma_done, s_dma_done) == ESP_OK) {
            s_out.dst = dst; s_out.src = src; s_out.sx = sx; s_out.sy = sy; s_out.dx = dx; s_out.dy = dy; s_out.w = w; s_out.h = h;
            s_out.on = true;
            return;
        }
        N.ppa_fail++;
    }
    if (ls_big_mode.engine == LS_BIG_PPA && s_ppa && w >= 4 && w * h > 4096) {
        const ppa_srm_oper_config_t op = {
            .in = { .buffer = src, .pic_w = s_w, .pic_h = s_h, .block_w = w, .block_h = h,
                    .block_offset_x = sx, .block_offset_y = sy, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
            .out = { .buffer = dst, .buffer_size = (uint32_t)s_w * s_h * 2, .pic_w = s_w, .pic_h = s_h,
                     .block_offset_x = dx, .block_offset_y = dy, .srm_cm = PPA_SRM_COLOR_MODE_RGB565 },
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_0, .scale_x = 1, .scale_y = 1,
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        if (ppa_do_scale_rotate_mirror(s_ppa, &op) == ESP_OK) return;
        N.ppa_fail++;
    }
    by_hand(dst, src, sx, sy, dx, dy, w, h);
}

/* What the two cores had to spare while a finger dragged. */
static void idle_now(uint32_t out[2])
{
    for (int c = 0; c < 2; c++) {
        TaskStatus_t t = { 0 };
        vTaskGetInfo(xTaskGetIdleTaskHandleForCore(c), &t, pdFALSE, eRunning);
        out[c] = (uint32_t)t.ulRunTimeCounter;
    }
}

/* ------------------------------------------------------------- the beam */

/* When the scan passes row y, in the frame that began `n` after the last one
   ended; the panel counts the end of each frame's fetch. */
static int64_t pass(int y, int n)
{
    ls_panel_scan_t s;
    ls_panel_scan(&s);
    return s.end_us + (int64_t)n * s.frame_us + (int64_t)(s.blank_lines + y) * s.frame_us / s.lines;
}

/* Rows y0..y1 written in order between t0 and t1: did one refresh show some
   of them new and some old? */
static bool tears(int y0, int y1, int64_t t0, int64_t t1)
{
    for (int n = -2; n <= 1; n++)
        if ((pass(y0, n) >= t0) != (pass(y1, n) >= t1)) return true;
    return false;
}

/* The move before this one reached the eye if the scan crossed the middle of
   the moving part while it was the newest. */
static void judge(int64_t until)
{
    if (!N.pend_done) return;
    for (int n = -2; n <= 2; n++) {
        const int64_t t = pass(N.mid, n);
        if (t >= N.pend_done && t < until) {
            if (N.pend_received) ls_slide_ring_add(&N.light, t - N.pend_received);
            N.shown++;
            break;
        }
    }
    N.pend_done = 0;
}

void ls_big_sample(int64_t received) { N.received = received; }

static bool landed(void) { return ls_panel_refresh_count() != B.flipped_at; }
static uint32_t refreshed(void) { return ls_panel_refresh_count(); }
static void wrote(uint16_t *fb, int y, int rows)
{
    (void)esp_cache_msync(fb + (size_t)y * s_w, (size_t)s_w * rows * 2, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* The stopwatch round a move. */
static int64_t s_from, s_until;
static uint32_t s_refresh;
static void clock_reset(void) { N.t_begin = 0; N.pend_done = 0; N.mid = s_h / 4; }
static void clock_turn(void)                     /* the frame to draw in is still on the glass */
{
    const int64_t w0 = esp_timer_get_time();
    while (!landed() && esp_timer_get_time() - w0 < 60000) vTaskDelay(1);
    ls_slide_ring_add(&N.wait, esp_timer_get_time() - w0);
}
static void clock_start(void)
{
    s_from = esp_timer_get_time();
    if (!N.t_begin) { N.t_begin = s_from; N.r_begin = refreshed(); idle_now(N.idle_from); }
    s_refresh = refreshed();
}
static void clock_drawn(int y0, int y1)
{
    s_until = esp_timer_get_time();
    ls_slide_ring_add(&N.copy, s_until - s_from);
    N.moves++;
    if (!N.pend_done) N.mid = (y0 + y1) / 2;
}
static void clock_shown(int y0, int y1)
{
    if (B.flip) {
        if (B.flipped_at != s_refresh) N.late_flip++;
        /* shown whole from the next frame on */
        judge(pass(s_h, 0));
        N.pend_received = N.received; N.pend_done = pass(0, 1) - 1;
    } else {
        if (tears(y0, y1, s_from, s_until)) N.torn++;
        judge(s_until);
        N.pend_received = N.received; N.pend_done = s_until;
    }
    N.mid = (y0 + y1) / 2;
}
static void clock_stop(void)
{
    if (!N.t_begin) return;
    judge(INT64_MAX);
    N.drag_us += esp_timer_get_time() - N.t_begin;
    N.refreshes += refreshed() - N.r_begin;
    uint32_t i[2];
    idle_now(i);
    for (int c = 0; c < 2; c++) N.idle_us[c] += i[c] - N.idle_from[c];
}
static void nap(void) { vTaskDelay(1); }

bool ls_big_pace(void)
{
    if (!B.on || !B.flip) return false;
    for (int i = 0; i < 60 && !landed(); i++) vTaskDelay(1);
    ls_panel_scan_t s;
    ls_panel_scan(&s);
    /* The copy and the read, and some to spare, before the fetch ends. */
    const int64_t need = ls_slide_ring_pct(&N.copy, 95) + 4000;
    int64_t left = s.end_us + s.frame_us - need - esp_timer_get_time();
    if (left > s.frame_us) left = s.frame_us;
    vTaskDelay(left > 1000 ? pdMS_TO_TICKS(left / 1000) : 1);
    return true;
}

void ls_big_reset(void) { memset(&N, 0, sizeof(N)); memset(ls_big_first, 0, sizeof(ls_big_first)); ls_big_looked = ls_big_stray = 0; }

void ls_big_print(void)
{
    const struct { const char *name; const ls_slide_ring_t *r; } ROW[] = {
        { "copy", &N.copy }, { "finger to light", &N.light }, { "wait for flip", &N.wait } };
    printf("big: %s %s poll=%d panel %dx%d ppa=%d dma=%d\n", ls_big_mode.engine == LS_BIG_PPA ? "ppa" : ls_big_mode.engine == LS_BIG_DMA ? "dma" : "cpu", ls_big_mode.flip ? "flip" : "straight",
           ls_big_mode.poll_ms, s_w, s_h, s_ppa != NULL, s_dma != NULL);
    for (unsigned i = 0; i < sizeof(ROW) / sizeof(ROW[0]); i++)
        printf("big: %-16s n=%u p50=%lu p95=%lu max=%lu us\n", ROW[i].name, ROW[i].r->n, (unsigned long)ls_slide_ring_pct(ROW[i].r, 50),
               (unsigned long)ls_slide_ring_pct(ROW[i].r, 95), (unsigned long)ROW[i].r->max);
    printf("big: first touch, at worst: copy %lu blur %lu edge %lu us; whole sheet %lu us, finger held back %lu px\n", (unsigned long)ls_big_first[0],
           (unsigned long)ls_big_first[1], (unsigned long)ls_big_first[2], (unsigned long)ls_big_first[3], (unsigned long)ls_big_first[4]);
    printf("big: beside a closing sheet: %lu of %lu pixels were not the app's\n", (unsigned long)ls_big_stray, (unsigned long)ls_big_looked);
    const unsigned ms = (unsigned)(N.drag_us / 1000);
    printf("big: moves=%lu seen=%lu refreshes=%lu in %u ms: moves/s=%lu seen/s=%lu missed=%ld torn=%lu lateflip=%lu ppafail=%lu MB=%lu MB/s=%lu busy=%d%%/%d%%\n",
           (unsigned long)N.moves, (unsigned long)N.shown, (unsigned long)N.refreshes, ms,
           ms ? (unsigned long)((uint64_t)N.moves * 1000 / ms) : 0, ms ? (unsigned long)((uint64_t)N.shown * 1000 / ms) : 0,
           (long)N.refreshes - (long)N.shown, (unsigned long)N.torn, (unsigned long)N.late_flip, (unsigned long)N.ppa_fail,
           (unsigned long)(N.bytes / 1000000), ms ? (unsigned long)(N.bytes / 1000 / ms) : 0,
           N.drag_us ? 100 - (int)(N.idle_us[0] * 100 / N.drag_us) : 0, N.drag_us ? 100 - (int)(N.idle_us[1] * 100 / N.drag_us) : 0);
}
#endif

#if defined(LS_SWIPE_TRIAL)
static int mini(int a, int b) { return a < b ? a : b; }
static int maxi(int a, int b) { return a > b ? a : b; }

/* Bring frame `i`, that holds position q, to position p. */
static void compose(int i, const ls_slide_pic_t *pic, int q, int p, int *y0, int *y1)
{
    uint16_t *fb = B.fb[i];
    *y0 = *y1 = 0;
    if (p == q && !(pic->tray && pic->hem && (pic->travel || p == pic->extent))) return;
    if (pic->swell) {                            /* a corner of the glass: by hand, app and all */
        int x, w, h;
        ls_slide_swell_box(pic, &x, y0, &w, &h);
        *y1 = *y0 + h;
        for (int y = *y0; y < *y1; y++) ls_slide_swell_row(pic, fb + (size_t)y * s_w, y, p);
        wrote(fb, *y0, h);
        return;
    }
    if (pic->hem) {                              /* where a bar was or is */
        ls_hem_t *was = &pic->hem[i], *now = &pic->hem[2];
        ls_slide_hem(pic, now, p);
        const int lo = pic->top + mini(was->lo, now->lo), hi = mini(pic->top + maxi(was->hi, now->hi), s_h);
        *y0 = pic->side == LS_SLIDE_TOP ? lo : pic->side == LS_SLIDE_BOTTOM ? s_h - hi : 0;
        *y1 = pic->side == LS_SLIDE_TOP ? hi : pic->side == LS_SLIDE_BOTTOM ? s_h - lo : s_h;
        for (int y = *y0; y < *y1; y++) ls_slide_hem_row(pic, fb + (size_t)y * s_w, y, now, was);
        *was = *now;
        wrote(fb, *y0, *y1 - *y0);
        return;
    }
    if (pic->push) {
        const tui_rect r = B.win;
        const uint16_t *page = pic->sheet, *here = pic->under;
        switch (pic->side) {
        case LS_SLIDE_LEFT:
            ls_big_copy(fb, page, r.x + r.w - p, r.y, r.x, r.y, p, r.h);
            ls_big_copy(fb, here, r.x, r.y, r.x + p, r.y, r.w - p, r.h);
            break;
        case LS_SLIDE_RIGHT:
            ls_big_copy(fb, here, r.x + p, r.y, r.x, r.y, r.w - p, r.h);
            ls_big_copy(fb, page, r.x, r.y, r.x + r.w - p, r.y, p, r.h);
            break;
        case LS_SLIDE_TOP:
            ls_big_copy(fb, page, r.x, r.y + r.h - p, r.x, r.y, r.w, p);
            ls_big_copy(fb, here, r.x, r.y, r.x, r.y + p, r.w, r.h - p);
            break;
        default:
            ls_big_copy(fb, here, r.x, r.y + p, r.x, r.y, r.w, r.h - p);
            ls_big_copy(fb, page, r.x, r.y, r.x, r.y + r.h - p, r.w, p);
            break;
        }
        *y0 = r.y; *y1 = r.y + r.h;
    }
}

void ls_big_ahead(const ls_slide_pic_t *p)
{
    uint16_t *spare = ls_big_mode.flip ? ls_panel_fb_spare() : NULL;
    if (spare) ls_big_copy_go(spare, p->glass, 0, 0, 0, 0, s_w, s_h);
}

void ls_big_begin(const ls_slide_pic_t *p, tui_rect win, bool ahead)
{
    B.on = true;
    B.old = false;
    B.flip = ls_big_mode.flip && !p->fixed_under;
    B.win = win;
    B.fb[1] = p->glass;
    B.fb[0] = ls_panel_fb_spare();
    if (!B.fb[0]) B.flip = false;
    B.at[0] = B.at[1] = p->pos;
    if (p->hem) { ls_slide_hem(p, &p->hem[0], p->pos); p->hem[1] = p->hem[0]; }
    B.shown = 1;
    B.flipped_at = refreshed() - 1;
    if (B.flip && !ahead) ls_big_ahead(p);
    clock_reset();
}

/* Else the frames take turns between what was drawn and what it drew over. */
void ls_big_drew(void) { B.old = true; }

void ls_big_place(ls_slide_pic_t *p, int pos)
{
    pos = ls_big_even(p, pos);
    if (pos == p->pos && !(p->tray && p->hem && (p->travel || pos == p->extent))) return;
    if (B.on && B.old && !p->push) ls_big_end(p);
    if (!B.on) ls_big_begin(p, tui_rect_make(0, 0, 0, 0), false);
    ls_big_copy_wait();
    const int to = B.flip ? !B.shown : 1;
    if (B.flip && !landed()) clock_turn();
    int y0, y1;
    clock_start();
    compose(to, p, B.at[to], pos, &y0, &y1);
    clock_drawn(y0, y1);
    B.at[to] = pos;
    p->pos = pos;
    if (B.flip) {
        B.flipped_at = refreshed();
        ls_panel_fb_show(to);
        B.shown = to;
    }
    clock_shown(y0, y1);
}

void ls_big_look(const ls_slide_pic_t *p)
{
    if (!B.on || p->push) return;
    const uint16_t *fb = B.fb[B.shown];
    int bx = 0, by = 0, bw = 0, bh = 0;
    if (p->swell) ls_slide_swell_box(p, &bx, &by, &bw, &bh);
    const int out = p->hem ? p->top + p->hem[B.shown].hi : 0;
    for (int y = 9; y < s_h; y += 41)
        for (int x = 5; x < s_w; x += 37) {
            const int in = p->side == LS_SLIDE_TOP ? y : p->side == LS_SLIDE_BOTTOM ? s_h - 1 - y : p->side == LS_SLIDE_LEFT ? x : s_w - 1 - x;
            if (in < out || (x >= bx && x < bx + bw && y >= by && y < by + bh)) continue;
            const size_t i = (size_t)y * s_w + x;
            ls_big_looked++;
            ls_big_stray += fb[i] != p->under[i];
        }
}

void ls_big_end(const ls_slide_pic_t *p)
{
    ls_big_copy_wait();
    if (!B.on) return;
    clock_stop();
    if (B.flip && B.shown == 0) {
        int y0, y1;
        for (int i = 0; i < 60 && !landed(); i++) nap();
        compose(1, p, B.at[1], p->pos, &y0, &y1);
        ls_panel_fb_show(1);
        B.shown = 1;
    }
    B.on = false;
}
#endif
