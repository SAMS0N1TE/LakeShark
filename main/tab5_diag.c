/* M5Stack Tab5 bring-up diagnostics. Lines go out with esp_rom_printf, which
   takes no lock, so a stuck task holding the console cannot silence them. */
#include "tab5_diag.h"
#include "sdkconfig.h"

#if CONFIG_LS_BOARD_M5_TAB5
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "hal/usb_serial_jtag_ll.h"
#include "ls_board.h"
#include "ls_errlog.h"
#include "ls_panel.h"
#include "ls_safe_mode.h"
#include "ls_touch.h"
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
    static const char *const KIND[] = { "none", "gt911", "st71xx" };
    static uint32_t last_events;
    ls_touch_stats_t t;
    ls_touch_stats(&t);
    const uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    const uint32_t vsync = ls_panel_refresh_count();
    const unsigned ifree = (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const unsigned ibig = (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const unsigned pfree = (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    char line[240];
    /* c=contacts now (resting ones too) @ the first one's panel position, rest=contacts set aside */
    snprintf(line, sizeof(line),
             "hb up=%lus ui=%lu scr=%s vsync=%lu touch=%s ev=%lu(+%lu) rd=%lu fail=%lu open=%lu "
             "c=%u@%u,%u rest=%lu int=%u big=%u psram=%u",
             (unsigned long)up, (unsigned long)ui_frames, screen ? screen : "-", (unsigned long)vsync,
             KIND[t.kind < 3 ? t.kind : 0], (unsigned long)t.events, (unsigned long)(t.events - last_events),
             (unsigned long)t.reads, (unsigned long)t.fails, (unsigned long)t.opens,
             (unsigned)t.contacts, (unsigned)t.raw_x, (unsigned)t.raw_y, (unsigned long)t.rests,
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
#endif
