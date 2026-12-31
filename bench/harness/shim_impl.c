/* Host implementations of the firmware primitives the decoders call. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "audio_player.h"
#include "esp_random.h"
#include "esp_heap_caps.h"

extern int ls_shim_log_enabled;

static int64_t s_now_us = 0;

#define LS_SHIM_HEAP_CALL_MAX 32
static unsigned s_heap_calls;
static unsigned s_heap_fail_from;
static unsigned s_heap_caps[LS_SHIM_HEAP_CALL_MAX];
static size_t s_heap_sizes[LS_SHIM_HEAP_CALL_MAX];
static unsigned s_heap_outstanding;
static size_t s_psram_largest = SIZE_MAX;

void ls_shim_psram_largest(size_t bytes) { s_psram_largest = bytes; }

static bool heap_should_fail(size_t size, unsigned caps)
{
    unsigned call = ++s_heap_calls;
    if (call <= LS_SHIM_HEAP_CALL_MAX) {
        s_heap_caps[call - 1] = caps;
        s_heap_sizes[call - 1] = size;
    }
    if ((caps & MALLOC_CAP_SPIRAM) && size > s_psram_largest) {
        printf("psram refused: %zu bytes (largest %zu)\n", size, s_psram_largest);
        return true;
    }
    return s_heap_fail_from != 0 && call >= s_heap_fail_from;
}

void *heap_caps_malloc(size_t size, unsigned caps)
{
    if (heap_should_fail(size, caps)) return NULL;
    void *ptr = malloc(size);
    if (ptr) ++s_heap_outstanding;
    return ptr;
}

void *heap_caps_calloc(size_t count, size_t size, unsigned caps)
{
    if (count != 0 && size > SIZE_MAX / count) return NULL;
    if (heap_should_fail(count * size, caps)) return NULL;
    void *ptr = calloc(count, size);
    if (ptr) ++s_heap_outstanding;
    return ptr;
}

void heap_caps_free(void *ptr)
{
    if (!ptr) return;
    free(ptr);
    if (s_heap_outstanding != 0) --s_heap_outstanding;
}

/* The simulator may stand in for the allocator (LSSIM_HEAP); which: 0 free,
   1 the largest block, 2 the lowest ever. NULL reports zeros, as below. */
size_t (*ls_shim_heap_report)(unsigned caps, int which);

/* Zeros: there is no heap here to report on, and a fabricated figure would be
   a measurement. LSSIM_HEAP asks the preview for the figures of a board at
   work, so the pages that draw them can be looked at. */
static void heap_shown(multi_heap_info_t *info, unsigned caps)
{
    static unsigned n;
    memset(info, 0, sizeof(*info));
    if (!getenv("LSSIM_HEAP")) return;
    const bool out = (caps & MALLOC_CAP_SPIRAM) != 0;
    const size_t k = 1024;
    info->total_free_bytes = out ? 14 * k * k : n < 8 ? (412 - (n > 1 ? 38 : 0) - (n > 2 ? 21 : 0) - (n > 3 ? 74 : 0) - (n > 4 ? 46 : 0) - (n > 5 ? 118 : 0) - (n > 6 ? 27 : 0)) * k : (62 + (n / 6 % 5) * 9 - (n / 30 % 2) * 21) * k;
    info->largest_free_block = out ? 11 * k * k : 31 * k;
    info->minimum_free_bytes = out ? 9 * k * k : 29 * k;
    info->total_allocated_bytes = (out ? 32 * k * k : 480 * k) - info->total_free_bytes;
    if (!out) n++;
}

size_t heap_caps_get_free_size(unsigned caps)
{
    if (ls_shim_heap_report) return ls_shim_heap_report(caps, 0);
    multi_heap_info_t i;
    heap_shown(&i, caps);
    return i.total_free_bytes;
}

size_t heap_caps_get_minimum_free_size(unsigned caps)
{
    multi_heap_info_t info;
    heap_caps_get_info(&info, caps);
    return info.minimum_free_bytes;
}

size_t heap_caps_get_largest_free_block(unsigned caps)
{
    if (ls_shim_heap_report) return ls_shim_heap_report(caps, 1);
    multi_heap_info_t i;
    heap_shown(&i, caps);
    return i.largest_free_block;
}

size_t heap_caps_get_total_size(unsigned caps)
{
    multi_heap_info_t i;
    heap_shown(&i, caps);
    return i.total_free_bytes + i.total_allocated_bytes;
}

void heap_caps_get_info(multi_heap_info_t *info, unsigned caps)
{
    if (!info) return;
    heap_shown(info, caps);
    if (ls_shim_heap_report) {
        info->total_free_bytes = ls_shim_heap_report(caps, 0);
        info->largest_free_block = ls_shim_heap_report(caps, 1);
        info->minimum_free_bytes = ls_shim_heap_report(caps, 2);
    }
}

void ls_shim_heap_reset(void)
{
    s_heap_calls = 0;
    s_heap_fail_from = 0;
    memset(s_heap_caps, 0, sizeof(s_heap_caps));
    memset(s_heap_sizes, 0, sizeof(s_heap_sizes));
    s_heap_outstanding = 0;
}

void ls_shim_heap_fail_from(unsigned call_index)
{
    s_heap_fail_from = call_index;
}

unsigned ls_shim_heap_call_count(void) { return s_heap_calls; }
unsigned ls_shim_heap_call_caps(unsigned call_index)
{
    return call_index > 0 && call_index <= s_heap_calls &&
           call_index <= LS_SHIM_HEAP_CALL_MAX
               ? s_heap_caps[call_index - 1] : 0;
}
size_t ls_shim_heap_call_size(unsigned call_index)
{
    return call_index > 0 && call_index <= s_heap_calls &&
           call_index <= LS_SHIM_HEAP_CALL_MAX
               ? s_heap_sizes[call_index - 1] : 0;
}
unsigned ls_shim_heap_outstanding(void) { return s_heap_outstanding; }

/* See esp_timer.h. Frozen unless something asks for a live clock. */
static int s_time_live;

#if defined(_WIN32)
#include <windows.h>
static int64_t host_us(void)
{
    LARGE_INTEGER f, c;
    if (!QueryPerformanceFrequency(&f) || f.QuadPart == 0) return 0;
    QueryPerformanceCounter(&c);
    /* Whole seconds first: counter * 1e6 overflows int64 after 10.7 days of
       uptime at 10 MHz, which the sanitizer build traps as undefined. */
    return (int64_t)(c.QuadPart / f.QuadPart) * 1000000LL
         + (int64_t)((c.QuadPart % f.QuadPart) * 1000000LL / f.QuadPart);
}
#else
#include <time.h>
static int64_t host_us(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}
#endif

int64_t esp_timer_get_time(void)
{
    return s_time_live ? host_us() : s_now_us;
}
void    ls_shim_time_set(int64_t us)  { s_now_us = us; }
void    ls_shim_time_advance(int64_t us) { s_now_us += us; }
void    ls_shim_time_live(int on)     { s_time_live = on ? 1 : 0; }

/* The ROM busy-wait. Real on the board, nothing on the host: the
   bench has no synthesiser to wait for and a test that actually slept would
   spend its time proving the host can sleep. */
uint32_t ls_shim_delay_longest_us;           /* since a test set it to 0 */
void esp_rom_delay_us(uint32_t us) { if (us > ls_shim_delay_longest_us) ls_shim_delay_longest_us = us; }

void esp_fill_random(void *buffer, size_t bytes)
{
    uint8_t *out = (uint8_t *)buffer;
    uint32_t state = 0x6c735478u;
    for (size_t i = 0; i < bytes; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        out[i] = (uint8_t)state;
    }
}

/* diag.c drags in UART and FreeRTOS, so the bench substitutes it. */
#define DIAG_CAP_LINES 512
#define DIAG_CAP_LEN   256

static char s_diag[DIAG_CAP_LINES][DIAG_CAP_LEN];
static int  s_diag_n;

void  diag_init(void) {}
void  diag_emit_periodic(void) {}
void  diag_count_sync_attempt(int matched_exact, int best_hd) { (void)matched_exact; (void)best_hd; }
void  diag_count_bch_result(int ok, int ec) { (void)ok; (void)ec; }
void  diag_count_frame(const char *duid) { (void)duid; }
float diag_uptime_s(void) { return (float)s_now_us / 1e6f; }

void diag_dump_nid(const char *tag, const int *dibits33, int nac_raw,
                   const char *duid_raw, int ec, int verdict_ok,
                   const char *reason)
{
    (void)tag; (void)dibits33; (void)nac_raw; (void)duid_raw;
    (void)ec;  (void)verdict_ok; (void)reason;
}

void diag_vline(const char *tag, const char *fmt, va_list ap)
{
    char body[DIAG_CAP_LEN - 64];
    vsnprintf(body, sizeof(body), fmt, ap);
    if (s_diag_n < DIAG_CAP_LINES)
        snprintf(s_diag[s_diag_n++], DIAG_CAP_LEN, "%s: %s", tag, body);
    if (ls_shim_log_enabled)
        fprintf(stderr, "[diag] %s: %s\n", tag, body);
}

void diag_line(const char *tag, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    diag_vline(tag, fmt, ap);
    va_end(ap);
}

void        ls_diag_clear(void)  { s_diag_n = 0; }
int         ls_diag_count(void)  { return s_diag_n; }
const char *ls_diag_line(int i)  { return (i >= 0 && i < s_diag_n) ? s_diag[i] : ""; }

int ls_diag_contains(const char *needle)
{
    for (int i = 0; i < s_diag_n; i++)
        if (strstr(s_diag[i], needle)) return 1;
    return 0;
}

/* Audio player state - a test writes to it, the code under test reads it. */
static audio_player_state_t s_audio_state = AUDIO_PLAYER_STATE_IDLE;

audio_player_state_t audio_player_get_state(void)         { return s_audio_state; }
void ls_shim_audio_state_set(audio_player_state_t state)  { s_audio_state = state; }

/* Host one-shot timer model; tests run synchronously with virtual time. */
struct ls_shim_timer {
    esp_timer_create_args_t args;
    int64_t due;
    bool armed;
};
static esp_timer_handle_t s_wait_timer;
static void (*s_wait_hook)(void);
static int64_t s_wait_late;
static unsigned s_timer_count;
void ls_shim_timer_wait_hook(void (*hook)(void), int64_t late_us)
{ s_wait_hook = hook; s_wait_late = late_us; }
unsigned ls_shim_timer_count(void) { return s_timer_count; }
int64_t ls_shim_timer_wait_remaining(void)
{
    if (!s_wait_timer) return 0;
    int64_t d = s_wait_timer->due - esp_timer_get_time();
    return d > 0 ? d : 0;
}
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    *out = calloc(1, sizeof(**out));
    if (!*out) return ESP_ERR_NO_MEM;
    (*out)->args = *args; ++s_timer_count;
    return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t t, uint64_t us)
{
    if (!t || t->armed || s_wait_timer) return ESP_ERR_INVALID_STATE;
    t->due = esp_timer_get_time() + us; t->armed = true; s_wait_timer = t;
    return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t t)
{
    if (!t) return ESP_ERR_INVALID_ARG;
    t->armed = false;
    if (s_wait_timer == t) s_wait_timer = NULL;
    return ESP_OK;
}
esp_err_t esp_timer_delete(esp_timer_handle_t t)
{ esp_timer_stop(t); free(t); --s_timer_count; return ESP_OK; }
void esp_timer_isr_dispatch_need_yield(void) {}
bool ls_shim_timer_notify_wait(void)
{
    esp_timer_handle_t t = s_wait_timer;
    if (!t) return false;
    if (s_wait_hook) s_wait_hook();
    int64_t delta = t->due - esp_timer_get_time();
    if (delta > 0) ls_shim_time_advance(delta);
    t->armed = false; s_wait_timer = NULL;
    t->args.callback(t->args.arg);
    ls_shim_time_advance(s_wait_late);
    return true;
}
