/* core/ls_random.c: the noise is read once at boot inside one window that is
   always closed again, and from then on every number carries it, whatever the
   chip's own generator gives. */
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_bad;
#define CHECK(c) do { if (!(c)) { s_bad++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static char s_log[64];
static void say(char c) { const size_t n = strlen(s_log); if (n + 1 < sizeof(s_log)) s_log[n] = c; }
static bool s_noise, s_isr, s_no_cache;
static uint32_t s_seed = 1;
void bootloader_random_enable(void) { say('('); s_noise = true; }
void bootloader_random_disable(void) { say(')'); s_noise = false; }
int xPortInIsrContext(void) { return s_isr; }
bool spi_flash_cache_enabled(void) { return !s_no_cache; }
static int64_t s_now;
int64_t esp_timer_get_time(void) { return s_now; }
#define vTaskDelay(t) say('.')
#define pdMS_TO_TICKS(m) (m)
#include "../../components/lakeshark/core/ls_random.c"

/* The chip at its worst: always the same word, except inside the window. */
uint32_t __real_esp_random(void) { return 0xA5A5A5A5u; }
void __real_esp_fill_random(void *b, size_t n)
{
    if (s_noise) say(n == 64 ? '#' : '?');
    for (size_t i = 0; i < n; i++) ((uint8_t *)b)[i] = s_noise ? (uint8_t)((s_seed = s_seed * 1103515245u + 12345u) >> 16) : 0xA5;
}

enum { N = 20000, T = 4 };
static uint64_t s_got[T][N];
static void *many(void *arg)
{
    uint64_t *o = arg;
    for (int i = 0; i < N; i++) __wrap_esp_fill_random(&o[i], 8);
    return NULL;
}
static int cmp(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

int main(void)
{
    /* RFC 8439, 2.3.2 */
    uint32_t key[8], out[16];
    for (int i = 0; i < 32; i++) ((uint8_t *)key)[i] = (uint8_t)i;
    const uint32_t tail[4] = { 1, 0x09000000, 0x4a000000, 0 };
    static const uint32_t WANT[16] = { 0xe4e7f110, 0x15593bd1, 0x1fdd0f50, 0xc47120a3, 0xc7f4d1c7, 0x0368c033, 0x9aaa2204, 0x4e6cd4c3,
                                       0x466482d2, 0x09aa9f07, 0x05d7c214, 0xa2028bd9, 0xd19c12b5, 0xb94e16de, 0xe883d0cb, 0x4e3c50a2 };
    block(key, tail, out);
    CHECK(!memcmp(out, WANT, sizeof(WANT)));

    /* before boot has read the noise: the chip's word, untouched */
    uint8_t a[200], b[200], plain[200];
    memset(plain, 0xA5, sizeof(plain));
    __wrap_esp_fill_random(a, sizeof(a));
    CHECK(!memcmp(a, plain, sizeof(a)) && __wrap_esp_random() == 0xA5A5A5A5u);

    /* one window, 64 bytes inside it, closed, and never opened again */
    ls_random_boot();
    CHECK(!strcmp(s_log, "(.#)") && !s_noise);
    ls_random_boot();
    CHECK(!strcmp(s_log, "(.#)"));

    /* a stuck chip, the clock standing still: no two answers alike, no tail left plain, nothing written past the end */
    for (size_t n = 1; n <= 130; n++) {
        memset(a, 0x11, sizeof(a)); memset(b, 0x11, sizeof(b));
        __wrap_esp_fill_random(a, n); __wrap_esp_fill_random(b, n);
        CHECK(a[n] == 0x11 && a[n + 1] == 0x11);
        if (n >= 8) CHECK(memcmp(a, b, n) && memcmp(a, plain, n) && memcmp(a + n - 8, plain, 8));
        if (n >= 128) CHECK(memcmp(a, a + 64, 64));
    }
    /* the chip's own word stays in it: XOR, so a good generator is never made worse */
    s_calls = 77; __wrap_esp_fill_random(a, 32);
    const uint32_t t77[4] = { 0, 77, 0, 0 };
    block(s_key, t77, out);
    for (int i = 0; i < 32; i++) CHECK(a[i] == (uint8_t)(0xA5 ^ ((uint8_t *)out)[i]));
    /* the count comes round: the time keeps it apart */
    s_calls = 77; s_now = 5; __wrap_esp_fill_random(b, 32);
    CHECK(memcmp(a, b, 32));

    /* another boot, other noise, another stream */
    uint32_t first[8];
    memcpy(first, s_key, 32);
    s_ready = false; ls_random_boot();
    CHECK(memcmp(first, s_key, 32) && !strcmp(s_log, "(.#)(.#)"));

    /* where flash cannot be read it stays the chip's */
    CHECK(__wrap_esp_random() != 0xA5A5A5A5u);
    s_isr = true; CHECK(__wrap_esp_random() == 0xA5A5A5A5u); s_isr = false;
    s_no_cache = true; CHECK(__wrap_esp_random() == 0xA5A5A5A5u); s_no_cache = false;

    /* four tasks at once */
    pthread_t t[T];
    for (int i = 0; i < T; i++) pthread_create(&t[i], NULL, many, s_got[i]);
    for (int i = 0; i < T; i++) pthread_join(t[i], NULL);
    qsort(s_got, T * N, 8, cmp);
    int same = 0, ones = 0;
    for (int i = 0; i < T * N; i++) {
        const uint64_t v = ((uint64_t *)s_got)[i];
        same += i && v == ((uint64_t *)s_got)[i - 1];
        ones += __builtin_popcountll(v);
    }
    CHECK(!same && ones > T * N * 32 - 10000 && ones < T * N * 32 + 10000);
    printf("test_ls_random: %d failed\n", s_bad);
    return s_bad != 0;
}
