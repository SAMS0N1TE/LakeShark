/* The Wi-Fi coprocessor as a receiver, board side: messages over ESP-Hosted's
   custom data channel, who may be interrupted, and what pauses meanwhile.

   A coprocessor image without the receiver never answers; then this task asks
   less and less often and nothing else changes. */
#include "ls_hosted_sdr.h"
#include "sdkconfig.h"
#if CONFIG_LS_C6_SDR
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include "esp_heap_caps.h"
#include <string.h>
#include "ble_link.h"
#include "esp_attr.h"
#include "esp_hosted_misc.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ls_cast.h"
#include "ls_ota.h"
#include "ls_wifi.h"
#include "c6_sdr.h"
#include "c6_client.h"
#include "tui/ls_wireless.h"
#if !CONFIG_LS_LR2021_ONLY
#include "cell_c6.h"
#include "cell_monitor.h"
#endif

extern bool ls_hosted_promisc_on(void);      /* ls_hosted_promisc.c */

static SemaphoreHandle_t s_wake[2];
static StaticSemaphore_t s_wake_mem[2];

static uint64_t now_us(void *c) { (void)c; return (uint64_t)esp_timer_get_time(); }
static bool to_c6(void *c, const void *msg, size_t n)
{
    (void)c;
    if (ls_ota_working() && !ls_c6_sdr_pausing()) return false;
    return esp_hosted_send_custom_data(LS_C6SDR_TO_C6, msg, n) == ESP_OK;
}
static void on_message(uint32_t id, const uint8_t *data, size_t len, void *c)
{
    (void)id; (void)c;
    ls_c6_sdr_rx(data, len);
}
static void nap(void *c, int who, uint32_t ms) { (void)c; xSemaphoreTake(s_wake[who], pdMS_TO_TICKS(ms) + 1); }
static void nudge(void *c, int who) { (void)c; xSemaphoreGive(s_wake[who]); }

static ls_c6_sdr_claim_t claim(void *c, char who[32])
{
    (void)c;
    const char *no = ls_ota_working() ? "an update" : ls_cast_active() ? "the Wi-Fi desk" :
        ls_wifi_running() ? "the hotspot" : ls_hosted_promisc_on() ? "a Wi-Fi capture" : NULL;
#if CONFIG_LS_BLE_HEAD
    if (!no) no = ble_link_radio_user();
#endif
    if (no) { snprintf(who, 32, "%s", no); return LS_C6_SDR_NO; }
    /* Somebody left a watch on. It must not go deaf without a person's yes. */
    const char *ask = ls_wireless_rid_watcher();
#if CONFIG_LS_BLE_HEAD
    if (!ask) {
        bool on, scanning, failed;
        ble_link_receiver(&on, &scanning, &failed);
        if (scanning) ask = "Bluetooth";
    }
#endif
    if (!ask) {
        int64_t seen = 0;
        ls_wifi_scan_cached(NULL, 0, &seen);
        if (seen && esp_timer_get_time() - seen < 20000000) ask = "Wi-Fi scan";
    }
    /* A longer run loses the network. It joins again by itself, but the
       person hears it in the same question. */
    const bool joined = ls_wifi_sta_connected();
    if (!ask && !joined) return LS_C6_SDR_FREE;
    if (!ask) snprintf(who, 32, "Wi-Fi, may drop for a moment");
    else snprintf(who, 32, "%s%s", ask, joined ? ", Wi-Fi may drop" : "");
    return LS_C6_SDR_ASK;
}
static void others_on(void *c);
static bool others_off(void *c)
{
    (void)c;
    if (!ls_wifi_sdr_hold(true)) return false;
    char who[32];
    if (claim(NULL, who) == LS_C6_SDR_NO) {
        ls_wifi_sdr_hold(false);
        return false;
    }
#if CONFIG_LS_BLE_HEAD
    ble_link_radio_hold(true);
    for (int i = 0; i < 25; i++) {       /* the host task ends the scan */
        bool on, scanning, failed;
        ble_link_receiver(&on, &scanning, &failed);
        if (!scanning && !ble_link_radio_user()) return true;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    others_on(NULL);
    return false;
#else
    return true;
#endif
}
static void others_on(void *c)
{
    (void)c;
#if CONFIG_LS_BLE_HEAD
    ble_link_radio_hold(false);
#endif
    ls_wifi_sdr_hold(false);
}

/* No flash and no NVS in here, so its stack may lie in PSRAM. */
static void service(void *arg)
{
    (void)arg;
    for (;;) {
        ls_c6_sdr_tick();
        bool busy = ls_c6_serve();
        vTaskDelay(busy ? 1 : pdMS_TO_TICKS(50) + 1);
    }
}

void ls_hosted_sdr_start(void)
{
    static const ls_c6_sdr_board_t BOARD = {.send = to_c6, .wait = nap, .wake = nudge, .now_us = now_us,
                                            .claim = claim, .pause = others_off, .resume = others_on};
    EXT_RAM_BSS_ATTR static StackType_t stack[4096];
    static StaticTask_t tcb;
    static bool begun;
    if (begun) return;
    for (int i = 0; i < 2; i++) if (!s_wake[i]) s_wake[i] = xSemaphoreCreateBinaryStatic(&s_wake_mem[i]);
    ls_c6_sdr_init(&BOARD);
    const esp_err_t e = esp_hosted_register_custom_callback(LS_C6SDR_TO_P4, on_message, NULL);
    if (e != ESP_OK) { ESP_LOGW("c6sdr", "no message channel: %s", esp_err_to_name(e)); return; }
    begun = true;
    xTaskCreateStatic(service, "c6_sdr", sizeof(stack), NULL, 3, stack, &tcb);
}

/* Explicit serial request, same arbitration, framing and reader as apps.
   No RF transmit. A single look is enough to check the whole path. */
static void sample(int argc, char **argv, bool raw)
{
    const unsigned n = argc > 1 ? strtoul(argv[1], NULL, 10) : raw ? LAP_C6_PAIRS : 4;
    const unsigned rate = argc > 2 ? strtoul(argv[2], NULL, 10) : 16;
    const unsigned khz = argc > 3 ? strtoul(argv[3], NULL, 10) : 2440000;
    const int gain = argc > 4 ? atoi(argv[4]) : -1;
    const unsigned count = !raw && argc > 5 ? strtoul(argv[5], NULL, 10) : 1;
    const unsigned step = !raw && argc > 6 ? strtoul(argv[6], NULL, 10) : 0;
    const int delay = !raw && argc > 7 ? atoi(argv[7]) : 0;
    const bool consent = !raw || (argc == 6 && !strcmp(argv[5], "pause"));
#if !CONFIG_LS_LR2021_ONLY
    if (raw && (argc < 4 || (argc > 5 && !consent) || khz > 2700000 || !cell_c6_lte_hz(khz * 1000u))) {
        puts("c6 sdr raw pairs MS/s downlink_kHz [gain [pause]]");
        return;
    }
#endif
    if (!n || n > LAP_C6_PAIRS || n % 4 || (rate != 16 && rate != 40 && rate != 80) ||
        khz < 1950000 || !count || count > 32 || khz + (uint64_t)step * (count - 1) > 2700000 ||
        gain < -1 || gain > 79 || delay < -500000 || delay > 500000) {
        puts(raw ? "c6 sdr raw pairs MS/s downlink_kHz [gain [pause]]" :
                   "c6 sdr sample [pairs [MS/s [kHz [gain [count [step_kHz [schedule_us]]]]]]]");
        return;
    }
    int16_t *iq = heap_caps_malloc(4 * n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!iq) { puts("c6 sdr: no sample buffer"); return; }
    ls_radio_session_t *h = NULL;
    const ls_radio_requirements_t req = {.required_caps=LS_RADIO_RX_IQ_LOOKS,
        .sample_rate_hz=rate*1000000, .preferred_endpoint_id=LS_RADIO_ENDPOINT_COPROCESSOR};
    ls_radio_iq_config_t cfg = {.center_hz=khz*1000u, .sample_rate_hz=req.sample_rate_hz,
        .gain_mode=gain < 0 ? LS_RADIO_GAIN_AUTO : LS_RADIO_GAIN_MANUAL, .gain_tenths_db=gain*10}, actual;
    int e = ls_radio_acquire("c6 console", &req, &h);
    if (!e) e = ls_radio_iq_configure(h, &cfg, &actual);
    if (!e && step) e = ls_radio_iq_sweep(h, cfg.center_hz, step*1000, count);
    if (!e) e = ls_c6_sdr_limit(n, count);
    if (!e) {
        if (consent) ls_c6_sdr_consent();
        e = ls_radio_iq_start(h);
    }
    uint32_t target = 0;
    bool have_raw = false;
    for (unsigned k = 0; !e && k < count + !!delay; ++k) {
        size_t got = 0;
        ls_radio_look_t l;
        e = ls_radio_iq_read_look(h, iq, n, 1000, &got, &l);
        if (e || got != n || got != l.pairs || l.first_pair) {
            if (!e) e = LS_RADIO_ERR_IO;
            break;
        }
        int lo = iq[0], hi = iq[0];
        unsigned changed = 0;
        int64_t power = 0;
        for (unsigned i = 0; i < 2*n; i++) {
            int x = iq[i];
            if (x < lo) lo = x;
            if (x > hi) hi = x;
            if (x != iq[i % 2]) changed++;
            power += (int64_t)x*x;
        }
        printf("sample kHz=%u rate=%u pairs=%u gain=%u clip=%u changed=%u min=%d max=%d power=%" PRId64
               " trigger=%" PRIu32 " arrival=%" PRIu64 " late=%ld lost=%lu\n",
               (unsigned)(l.center_hz/1000), rate, n, (unsigned)l.gain_step,
               !!(l.flags & LS_RADIO_LOOK_CLIPPED), changed, lo/64, hi/64, power/(n*4096),
               l.device_us, (uint64_t)l.arrival_us, target ? (long)(int32_t)(l.device_us-target) : 0L,
               (unsigned long)l.lost);
        if (delay && !k) {
            target = l.device_us + delay;
            e = ls_radio_iq_timing(h, true, target, count > 1 ? 100000 : 0, 0);
        } else if (target) target += 100000;
        have_raw = raw;
    }
    if (h) ls_radio_release(h);
    if (have_raw) {
        const uint8_t *bytes = (const uint8_t *)iq;
        const unsigned length = n * 4;
        printf("C6RAW BEGIN %u %08" PRIx32 "\n", length, esp_rom_crc32_le(0, bytes, length));
        static const char hex[] = "0123456789abcdef";
        for (unsigned at = 0; at < length;) {
            char line[129];
            unsigned chunk = length-at < 64 ? length-at : 64;
            for (unsigned i = 0; i < chunk; i++) {
                unsigned b = bytes[at+i];
                line[2*i] = hex[b>>4];
                line[2*i+1] = hex[b&15];
            }
            line[2*chunk] = '\0';
            printf("C6RAW %u %s\n", at, line);
            at += chunk;
        }
        puts("C6RAW END");
    }
    heap_caps_free(iq);
    printf("sample result=%d\n", e);
}

void ls_hosted_sdr_console(int argc, char **argv)
{
    const char *word = argc ? argv[0] : "";
    if (!strcmp(word, "sample")) sample(argc, argv, false);
#if !CONFIG_LS_LR2021_ONLY
    if (!strcmp(word, "raw")) {
        sample(argc, argv, true);
        return;
    }
    if (!strcmp(word, "lte")) {
        if (argc == 2 && !strcmp(argv[1], "stop")) cell_monitor_c6_trial_stop();
        else if (argc == 2 || (argc == 3 && !strcmp(argv[2], "pause"))) {
            char *end;
            unsigned long khz = strtoul(argv[1], &end, 10);
            bool started = false;
            if (*argv[1] && !*end && khz >= 1950000 && khz <= 2700000) {
                cell_monitor_init();
                started = cell_monitor_c6_trial(khz * 1000u, argc == 3);
            }
            printf("C6 trial started=%d\n", started);
        }
        printf("C6 trial busy=%d\n", cell_monitor_c6_trial_busy());
        return;
    }
#endif
    if (!strcmp(word, "keep")) {
        const ls_radio_err_t e = ls_c6_sdr_confirm();
        printf("c6 sdr: %s\n", e == LS_RADIO_OK ? "this coprocessor image stays" : "not confirmed, the old image comes back");
        return;
    }
    ls_c6_sdr_status_t s;
    ls_c6_sdr_status(&s);
    printf("c6 sdr: %s%s%s\n", s.answers ? s.image : "the coprocessor image has no receiver",
           s.older ? ", older than this firmware" : s.newer ? ", newer than this firmware" : "", s.trial ? ", on trial" : "");
    if (!s.answers) return;
    printf("c6 sdr: %s, looks %lu lost %lu skipped %lu bad pieces %lu, coprocessor restarts %lu%s%s\n",
           s.running ? "running" : s.registered ? "ready" : "takes no looks", (unsigned long)s.looks, (unsigned long)s.lost,
           (unsigned long)s.skipped, (unsigned long)s.bad_pieces, (unsigned long)s.restarts, s.why[0] ? ", last: " : "", s.why);
    printf("P4 pieces=%lu complete=%lu reads=%lu app=%lu last_span_us=%lu\n",
           (unsigned long)s.pieces, (unsigned long)s.looks, (unsigned long)s.reads,
           (unsigned long)ls_c6_delivered(), (unsigned long)s.transfer_us);
    ls_c6sdr_stats_t a;
    if (ls_c6_sdr_stats(&a) == LS_RADIO_OK) {
        printf("C6 runs=%u tuned=%u triggers=%u done=%u stale=%u overrun=%u valid=%u varied=%u "
               "queued=%u refused=%u sent=%u dump_us=%u queue_us=%u reg=%08x late_us=%d err=%d\n",
               (unsigned)a.runs, (unsigned)a.tuned, (unsigned)a.triggers, (unsigned)a.done,
               (unsigned)a.stale, (unsigned)a.overrun, (unsigned)a.valid, (unsigned)a.varied,
               (unsigned)a.queued, (unsigned)a.refused, (unsigned)a.sent, (unsigned)a.dump_us,
               (unsigned)a.queue_us, (unsigned)a.dump_reg, (int)a.late_us, (int)a.error);
    }
    ls_c6sdr_memory_t m;
    if (ls_c6_sdr_memory(&m) != LS_RADIO_OK) { printf("c6 sdr: no memory report\n"); return; }
    printf("c6 sdr: free %lu, lowest %lu, largest block %lu, static data ends at 0x%08lx\n", (unsigned long)m.free_now,
           (unsigned long)m.free_lowest, (unsigned long)m.largest, (unsigned long)m.static_end);
    printf("c6 sdr: capture bank holds %lu bytes in %lu blocks, 64 KiB block: ", (unsigned long)m.bank_used, (unsigned long)m.bank_blocks);
    if (m.buffer_at) printf("0x%08lx\n", (unsigned long)m.buffer_at);
    else printf("not to be had\n");
}
#else
#include <stdio.h>
void ls_hosted_sdr_start(void) {}
void ls_hosted_sdr_console(int argc, char **argv) { (void)argc; (void)argv; printf("c6 sdr: not in this build\n"); }
#endif
