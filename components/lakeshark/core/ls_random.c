/* See ls_random.h. */
#include "ls_random.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "bootloader_random.h"
#include "esp_attr.h"
#include "esp_private/cache_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

void __real_esp_fill_random(void *buf, size_t len);
uint32_t __real_esp_random(void);

static uint32_t s_key[8];
static uint32_t s_calls;
static volatile bool s_ready;

#define ROTL(v, n) ((v) << (n) | (v) >> (32 - (n)))
#define QUARTER(a, b, c, d) do { a += b; d = ROTL(d ^ a, 16); c += d; b = ROTL(b ^ c, 12); \
                                 a += b; d = ROTL(d ^ a, 8);  c += d; b = ROTL(b ^ c, 7); } while (0)

/* One ChaCha20 block, RFC 8439. */
static void block(const uint32_t key[8], const uint32_t tail[4], uint32_t out[16])
{
    uint32_t in[16] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 };
    memcpy(in + 4, key, 32);
    memcpy(in + 12, tail, 16);
    uint32_t x[16];
    memcpy(x, in, sizeof(x));
    for (int i = 0; i < 10; i++) {
        for (int c = 0; c < 4; c++) QUARTER(x[c], x[4 + c], x[8 + c], x[12 + c]);
        for (int c = 0; c < 4; c++) QUARTER(x[c], x[4 + ((c + 1) & 3)], x[8 + ((c + 2) & 3)], x[12 + ((c + 3) & 3)]);
    }
    for (int i = 0; i < 16; i++) out[i] = x[i] + in[i];
}

void ls_random_boot(void)
{
    if (s_ready) return;
    uint32_t seed[16], mixed[16];
    bootloader_random_enable();
    vTaskDelay(pdMS_TO_TICKS(10));
    __real_esp_fill_random(seed, sizeof(seed));
    bootloader_random_disable();
    block(seed, seed + 8, mixed);                       /* all 64 bytes go into the key */
    for (int i = 0; i < 8; i++) s_key[i] = mixed[i] ^ seed[8 + i];
    memset(seed, 0, sizeof(seed));
    memset(mixed, 0, sizeof(mixed));
    __asm__ volatile("" : : "r"(seed), "r"(mixed) : "memory");
    s_ready = true;
}

void __wrap_esp_fill_random(void *buf, size_t len)
{
    __real_esp_fill_random(buf, len);
    if (!s_ready) return;
    /* no two calls share this: a count, and the time for when the count comes round */
    const uint64_t now = (uint64_t)esp_timer_get_time();
    uint32_t tail[4] = { 0, __atomic_fetch_add(&s_calls, 1, __ATOMIC_RELAXED), (uint32_t)now, (uint32_t)(now >> 32) };
    uint8_t *b = buf;
    while (len) {
        uint32_t stream[16];
        block(s_key, tail, stream);
        tail[0]++;
        const size_t n = len < sizeof(stream) ? len : sizeof(stream);
        for (size_t i = 0; i < n; i++) b[i] ^= ((const uint8_t *)stream)[i];
        b += n;
        len -= n;
    }
}

/* IDF keeps this one callable from anywhere, so where flash cannot be read or
   an interrupt runs, it stays IDF's. */
uint32_t IRAM_ATTR __wrap_esp_random(void)
{
    if (!s_ready || xPortInIsrContext() || !spi_flash_cache_enabled()) return __real_esp_random();
    uint32_t v;
    __wrap_esp_fill_random(&v, sizeof(v));
    return v;
}
