/* M5Stack Tab5 bring-up diagnostics. Lines go out with esp_rom_printf, which
   takes no lock, so a stuck task holding the console cannot silence them. */
#include "tab5_diag.h"
#include "sdkconfig.h"
#include "ls_board.h"

#if LS_HAS_USB_DIAG
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "../cmake/ls_usj_txfifo.h"
#include "ls_board.h"
#include "ls_errlog.h"
#include "ls_panel.h"
#include "ls_safe_mode.h"
#include "ls_touch.h"
#include "tui/ls_tui_touch.h"
#include "ls_version.h"

/* The boot must reach RUNNING in this time, or the run ends in a panic so
   the stuck step is logged and safe mode counts it. */
#define BOOT_WD_S 120

/* ROM printf reaches UART0 only; the Tab5's USB-C is the USB Serial/JTAG
   port. Copy it there, waiting at most 50 ms when no host reads, as the
   panic handler does. */
static int s_usj_wait;
static void IRAM_ATTR usj_putc(char c)
{
    while (!usb_serial_jtag_ll_txfifo_writable() && s_usj_wait < 500) {
        esp_rom_delay_us(100);
        s_usj_wait++;
    }
    if (!usb_serial_jtag_ll_txfifo_writable()) return;
    usb_serial_jtag_ll_write_txfifo((const uint8_t *)&c, 1);
    s_usj_wait = 0;
    if (c == '\n') usb_serial_jtag_ll_txfifo_flush();
}

/* Kept across a panic, watchdog or software reset (not a power cut). */
#define REC_MAGIC 0x54354447u
typedef struct {
    uint32_t magic;
    char     step[16];
    uint32_t step_ms;
    uint32_t up_s, frames, vsync;
    uint32_t touch_events, touch_fails;
    uint32_t int_free, int_big;
    uint32_t check;
} tab5_rec_t;
static RTC_NOINIT_ATTR tab5_rec_t s_rec;

static uint32_t rec_check(void)
{
    const uint32_t *w = (const uint32_t *)&s_rec;
    uint32_t c = 0x9E3779B9u;
    for (size_t i = 0; i < offsetof(tab5_rec_t, check) / 4; i++) c = (c ^ w[i]) * 16777619u;
    return c;
}
static void rec_seal(void) { s_rec.check = rec_check(); }

static volatile bool s_running;
static void boot_wd(void *arg)
{
    (void)arg;
    if (s_running) return;
    char line[80];
    snprintf(line, sizeof(line), "boot: stuck in step %.15s for %d s, restarting", s_rec.step, BOOT_WD_S);
    esp_rom_printf("E %s\n", line);
    ls_errlog_note(line);
    abort();
}

void tab5_diag_boot(bool safe)
{
    esp_rom_install_channel_putc(2, usj_putc);
    ls_version_info_t vi;
    ls_version_get(&vi);
    esp_rom_printf("\nLakeShark %s board=%s\n", vi.version, LS_BOARD_NAME);
    esp_rom_printf("build %s %s IDF %s\n", vi.date, vi.time, vi.idf);
    const ls_safe_boot_t *b = ls_safe_boot_result();
    char app[LS_SAFE_APP_MAX + 1];
    snprintf(app, sizeof(app), "%.*s", (int)LS_SAFE_APP_MAX, b->app[0] ? b->app : "-");
    esp_rom_printf("boot: reset=%s, last run reached %s, app %s, failed starts %u%s\n",
                   ls_safe_reset_name(b->reset), ls_safe_stage_name((ls_safe_stage_t)b->prev_stage),
                   app, (unsigned)b->faults, safe ? ", SAFE MODE" : "");
    if (s_rec.magic == REC_MAGIC && s_rec.check == rec_check()) {
        s_rec.step[sizeof(s_rec.step) - 1] = 0;
        esp_rom_printf("boot: last run: step %s at %u ms, up %u s, ui frames %u, vsync %u, "
                       "touch events %u fails %u, internal %u largest %u\n",
                       s_rec.step, (unsigned)s_rec.step_ms, (unsigned)s_rec.up_s, (unsigned)s_rec.frames,
                       (unsigned)s_rec.vsync, (unsigned)s_rec.touch_events, (unsigned)s_rec.touch_fails,
                       (unsigned)s_rec.int_free, (unsigned)s_rec.int_big);
    } else {
        esp_rom_printf("boot: no record of the last run (power on)\n");
    }
    memset(&s_rec, 0, sizeof(s_rec));
    s_rec.magic = REC_MAGIC;
    rec_seal();
    if (safe) return;
    static esp_timer_handle_t wd;
    const esp_timer_create_args_t a = { .callback = boot_wd, .name = "boot_wd" };
    if (esp_timer_create(&a, &wd) == ESP_OK) esp_timer_start_once(wd, (uint64_t)BOOT_WD_S * 1000000);
}

void tab5_diag_mark(const char *what)
{
    const uint32_t ms = (uint32_t)(esp_timer_get_time() / 1000);
    esp_rom_printf("boot: %s at %u ms\n", what, (unsigned)ms);
    snprintf(s_rec.step, sizeof(s_rec.step), "%s", what);
    s_rec.step_ms = ms;
    rec_seal();
}

void tab5_diag_running(void) { s_running = true; }

void tab5_diag_beat(uint32_t ui_frames, const char *screen)
{
    static const char *const KIND[] = { "none", "gt911", "st71xx", "cst3530" };
    static uint32_t last_events;
    ls_touch_stats_t t;
    ls_touch_stats(&t);
    const uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    const uint32_t vsync = ls_panel_refresh_count();
    const unsigned ifree = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const unsigned ibig = (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const unsigned pfree = (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    uint32_t taps = 0;
    ls_tui_touch_stats(NULL, &taps, NULL, NULL);
    char line[320];
    /* c=contacts now (resting ones too) @ the first one's panel position, rest=contacts set aside */
    snprintf(line, sizeof(line),
             "hb up=%lus ui=%lu scr=%s vsync=%lu touch=%s ev=%lu(+%lu) rd=%lu fail=%lu open=%lu "
             "c=%u@%u,%u rest=%lu st_down=%lu st_up=%lu ui_taps=%lu int=%u big=%u psram=%u",
             (unsigned long)up, (unsigned long)ui_frames, screen ? screen : "-", (unsigned long)vsync,
             KIND[t.kind < 4 ? t.kind : 0], (unsigned long)t.events, (unsigned long)(t.events - last_events),
             (unsigned long)t.reads, (unsigned long)t.fails, (unsigned long)t.opens,
             (unsigned)t.contacts, (unsigned)t.raw_x, (unsigned)t.raw_y, (unsigned long)t.rests,
             (unsigned long)t.presses, (unsigned long)t.releases, (unsigned long)taps,
             ifree, ibig, pfree);
    last_events = t.events;
    esp_rom_printf("%s\n", line);
    s_rec.up_s = up;
    s_rec.frames = ui_frames;
    s_rec.vsync = vsync;
    s_rec.touch_events = t.events;
    s_rec.touch_fails = t.fails;
    s_rec.int_free = ifree;
    s_rec.int_big = ibig;
    rec_seal();
}

/* Commands typed on the USB-C port. The REPL reads UART0, which the Tab5
   brings out on internal pads only, so a console on the USB-C port could
   read but not type. This polls the USB Serial/JTAG receive FIFO directly
   (no driver: the secondary console's writes stay as they are), echoes,
   and runs each line as the REPL would. A full receive FIFO holds the host
   back, so a line may be as long as `line` below. Reading the FIFO from an
   interrupt instead faulted on the bus (load access fault on USB_SERIAL_JTAG
   EP1, rev v3.2, 2026-12-22): do not. Both read lines into the same
   esp_console, so typing on the internal UART at the same moment is not
   supported. */
static char s_usj_prompt[32];

static void usj_run(char *line)
{
    int ret = 0;
    const esp_err_t err = esp_console_run(line, &ret);
    if (err == ESP_ERR_NOT_FOUND) printf("Unrecognized command\n");
    else if (err == ESP_OK && ret != ESP_OK) printf("Command returned non-zero error code: 0x%x (%s)\n", ret, esp_err_to_name(ret));
    else if (err != ESP_OK && err != ESP_ERR_INVALID_ARG) printf("Internal error: %s\n", esp_err_to_name(err));
}

static void usj_console_task(void *arg)
{
    (void)arg;
    char line[256];
    size_t n = 0;
    enum { TEXT, ESC, CSI } st = TEXT;    /* arrow keys and the like are dropped */
    bool after_cr = false;
    for (;;) {
        uint8_t b[64];
        const int got = usb_serial_jtag_ll_rxfifo_data_available() ? usb_serial_jtag_ll_read_rxfifo(b, sizeof b) : 0;
        if (got <= 0) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        for (int i = 0; i < got; i++) {
            const char c = (char)b[i];
            if (st == ESC) { st = c == '[' ? CSI : TEXT; continue; }
            if (st == CSI) { if (c >= 0x40 && c <= 0x7E) st = TEXT; continue; }
            if (c == 0x1B) { st = ESC; continue; }
            if (c == '\n' && after_cr) { after_cr = false; continue; }
            after_cr = c == '\r';
            if (c == '\r' || c == '\n') {
                line[n] = 0;
                fputs("\n", stdout);
                if (n) usj_run(line);
                n = 0;
                fputs(s_usj_prompt, stdout);
                fflush(stdout);
            } else if (c == 0x08 || c == 0x7F) {
                if (n) { n--; fputs("\b \b", stdout); fflush(stdout); }
            } else if (c == 0x03) {                    /* Ctrl-C drops the line */
                n = 0;
                fputs("^C\n", stdout);
                fputs(s_usj_prompt, stdout);
                fflush(stdout);
            } else if (c >= 0x20 && c < 0x7F && n < sizeof line - 1) {
                line[n++] = c;
                putchar(c);
                fflush(stdout);
            }
        }
    }
}

void tab5_diag_console(const char *prompt, uint32_t stack_bytes)
{
    static bool started;
    if (started) return;
    snprintf(s_usj_prompt, sizeof s_usj_prompt, "%s ", prompt ? prompt : ">");
    /* Internal stack: commands write NVS and flash. */
    if (xTaskCreatePinnedToCore(usj_console_task, "usj_con", stack_bytes, NULL, 2, NULL, tskNO_AFFINITY) == pdPASS) {
        started = true;
        esp_rom_printf("console: commands can be typed on this USB-C port\n");
    } else {
        ESP_LOGW("tab5", "USB-C console: no stack (%u bytes)", (unsigned)stack_bytes);
    }
}
#endif
