/* C6 PROOF: can this P4 reach its C6's ROM by itself? Reads and tells, writes
   nothing: no write, erase or fuse call of the flasher library is used here,
   and proof_check.py fails the build's map if one got in.

   It restarts the C6 in download mode, loads a helper into the C6's RAM, reads
   the flash, and starts the C6 again as it was. What it found is printed again
   every ten seconds, so nobody has to catch the start. */
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "c6_inspect.h"
#include "c6_port.h"
#include "esp_loader.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

/* The linker puts these in place of the library's own (CMakeLists.txt). */
esp_loader_error_t __wrap_loader_write_reg_cmd(void);
esp_loader_error_t __wrap_loader_write_reg_cmd(void) { return ESP_LOADER_ERROR_UNSUPPORTED_FUNC; }
esp_loader_error_t __wrap_loader_flash_begin_cmd(void);
esp_loader_error_t __wrap_loader_flash_begin_cmd(void) { return ESP_LOADER_ERROR_UNSUPPORTED_FUNC; }

static char s_said[6000];
static unsigned s_len;
static uint8_t s_page[4096];

static void line(void *ctx, const char *text)
{
    (void)ctx;
    printf("C6PROOF %s\n", text);
    s_len += (unsigned)snprintf(s_said + s_len, sizeof(s_said) - s_len, "C6PROOF %s\n", text);
    if (s_len >= sizeof(s_said)) s_len = sizeof(s_said) - 1;
}
static void say(const char *fmt, ...)
{
    char l[160];
    va_list a;
    va_start(a, fmt);
    vsnprintf(l, sizeof(l), fmt, a);
    va_end(a);
    line(NULL, l);
}

static bool rd(void *ctx, uint32_t at, void *out, uint32_t n)
{
    (void)ctx;
    /* whole words, through a buffer the P4's SDIO can use */
    const uint32_t from = at & ~3u, len = (at + n - from + 3) & ~3u;
    if (len > sizeof(s_page) || esp_loader_flash_read(c6_port_loader(), s_page, from, len) != ESP_LOADER_SUCCESS) return false;
    memcpy(out, s_page + (at - from), n);
    return true;
}
static bool sha(void *ctx, uint32_t at, uint32_t n, char hex[65])
{
    (void)ctx;
    mbedtls_sha256_context c;
    uint8_t d[32];
    bool ok = true;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    for (uint32_t off = 0; ok && off < n;) {
        const uint32_t k = n - off < sizeof(s_page) ? n - off : sizeof(s_page);
        ok = esp_loader_flash_read(c6_port_loader(), s_page, at + off, (k + 3) & ~3u) == ESP_LOADER_SUCCESS;
        if (ok) mbedtls_sha256_update(&c, s_page, k);
        off += k;
        vTaskDelay(1);
    }
    mbedtls_sha256_finish(&c, d);
    mbedtls_sha256_free(&c);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
    return ok;
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    vTaskDelay(pdMS_TO_TICKS(1500));
    say("START %s, no flash or fuse writes; loads a helper into the C6's RAM", c6_port_board);
    if (!c6_port_boot_wired) {
        say("Hold C6 BOOT now. Release it when the helper answers.");
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    if (!c6_port_begin()) say("RESULT no: this board's lines did not come up");
    else {
        bool found = false, ok = false;
        for (int t = 1; t <= 5 && !found; t++) {
            const int64_t t0 = esp_timer_get_time();
            found = c6_port_connect();
            say("try %d: %s (%d), %d ms", t, c6_port_got_to(), (int)c6_port_error(), (int)((esp_timer_get_time() - t0) / 1000));
        }
        if (!c6_port_boot_wired) say("Release C6 BOOT now");
        if (found) {
            const c6_inspect_t io = {.read = rd, .sha256 = sha, .line = line};
            const int64_t t0 = esp_timer_get_time();
            ok = c6_inspect(&io, 4u * 1024u * 1024u);
            say("read in %d ms", (int)((esp_timer_get_time() - t0) / 1000));
        }
        if (!c6_port_boot_wired) vTaskDelay(pdMS_TO_TICKS(3000));
        c6_port_close();
        c6_port_run();
        /* Its own firmware brings up the SDIO side; a second is plenty. */
        bool back = false;
        for (int t = 0; t < 5 && !back; t++) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            back = c6_port_answers();
        }
        /* An answer means power and SDIO are up. That it is ESP-Hosted shows
           when the P4's normal firmware next starts and names it. */
        say("BOOT let go, C6 restarted from its own flash: %s (%d), all lines released",
            back ? "it answers on SDIO" : "NO ANSWER", (int)c6_port_error());
        say("flash: read only, 0 writes (this program has no write, erase or fuse call in it)");
        say("RESULT %s", !back ? "FAILED: the C6 did not come back by itself" : !found ? "no: the ROM did not take the helper"
            : ok ? "yes: ROM and flash read, compare hashes" : "half: read or layout check failed");
    }
    say("END");
    for (;;) { vTaskDelay(pdMS_TO_TICKS(10000)); printf("\n%s", s_said); }
}
