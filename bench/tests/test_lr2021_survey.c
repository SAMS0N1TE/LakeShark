#include "ls_lora_lr20xx.h"
#include "lr2021_survey.h"
#include "esp_heap_caps.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef NDEBUG
#include <assert.h>

static int64_t now;
static unsigned holds, releases, restores, cad_calls;
static bool mesh_busy, locked, radio_taken;
static unsigned refusals;
static esp_err_t failure;
static atomic_bool s_iq_live_active;
static lr20xx_info_t s_info = {.lr2021 = true, .fw_major = 1, .fw_minor = 24};
static bool s_bound = true;
static struct { bool rx_mode, rearm, programmed; } lr;
static ls_lora_chip_t chip = LS_LORA_CHIP_LR20XX;

#define EXT_RAM_BSS_ATTR
#define pdMS_TO_TICKS(ms) (ms)
static int64_t esp_timer_get_time(void) { return now; }
static void esp_rom_delay_us(unsigned us) { now += us; }
static void vTaskDelay(unsigned ms) { now += ms * 1000; }
ls_lora_chip_t ls_lora_chip(void) { return chip; }
/* Another receiver may hold the radio for its whole session: then both waits
   end with false and nothing is held. Giving back a lock never got is
   harmless on the board, so it is here, but only right after a refusal. */
static bool take_radio(void)
{
    assert(!locked);
    if (radio_taken) { refusals++; return false; }
    return locked = true;
}
static bool ls_lora_hw_lock_wait(void) { return take_radio(); }
static bool ls_lora_hw_lock_live(void) { return take_radio(); }
static void ls_lora_hw_unlock(void) { assert(locked || radio_taken); locked = false; }
static bool mesh_hold(bool on)
{
    if (on) holds++;
    else releases++;
    return !mesh_busy;
}
static bool (*ls_mesh_radio_hold)(bool) = mesh_hold;
static esp_err_t cop_state_ok_locked(void) { assert(locked); return ESP_OK; }
static esp_err_t setup_radio(uint8_t type, uint32_t hz) { assert(locked); return ESP_OK; }
static esp_err_t cop_finish_locked(bool rx, const char *why) { restores++; return ESP_OK; }
static esp_err_t step_lr(esp_err_t err, const char *why) { return err; }
lr20xx_rx_bw_t lr20xx_fsk_rx_bw(uint32_t hz) { return (lr20xx_rx_bw_t){.hz = hz}; }
esp_err_t lr20xx_gfsk_set_modulation(uint32_t rate, uint8_t shape, uint8_t bw, uint32_t dev) { return ESP_OK; }
esp_err_t lr20xx_set_rx(uint32_t timeout) { return ESP_OK; }
static uint32_t tuned_hz;
esp_err_t lr20xx_set_rf_frequency(uint32_t hz) { tuned_hz = hz; return ESP_OK; }
static esp_err_t get_rssi_inst_locked(float *dbm)
{
    now += 50;
    int64_t packet = now * 150 / 1000000;
    uint32_t carrier = 902250000 + (packet * 7 % 52) * 500000;
    bool on = now - packet * 1000000 / 150 < 850;
    *dbm = on && tuned_hz == carrier ? -55 : -110;
    return ESP_OK;
}

esp_err_t lr20xx_chip_cad_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_cad_sink_t sink,
                               void *ctx, lr20xx_chip_result_t *out)
{
    assert(cfg->n <= 8 && cfg->cad_flags == 0x10);
    assert(cfg->chans[0].bw_hz == 500000 && holds > releases);
    cad_calls++;
    if (failure) return failure;
    /* An FCC SF7 transmitter hops every four packets at 100 Hz. */
    for (;;) {
        unsigned packet = now / 10000;
        uint32_t hz = 903500000 + (packet / 4 * 7 % 40) * 600000;
        int hit = -1;
        for (unsigned i = 0; i < cfg->n; i++)
            if (cfg->chans[i].sf == 7 && cfg->chans[i].hz == hz) hit = (int)i;
        now += 10000;
        if (!sink(ctx, hit < 0 ? cfg->n : (unsigned)hit + 1, hit, now)) return ESP_OK;
    }
}

static esp_err_t cop_sweep(const lr20xx_chip_sweep_cfg_t *cfg, float *dbm, lr20xx_chip_result_t *out,
                           bool (*sink)(void *, int64_t), void *ctx)
{
    assert(holds > releases && atomic_load(&s_iq_live_active));
    assert(cfg->points == LR_READER_BINS && cfg->start_hz == LR_READER_FIRST_HZ);
    if (failure) return failure;
    unsigned frame = 0;
    do {
        for (int i = 0; i < LR_READER_BINS; i++) dbm[i] = -106;
        dbm[3 + 2 * ((frame++ / 5) % 50)] = -55;
        now += 25000;
    } while (sink(ctx, now));
    return ESP_OK;
}

void *heap_caps_malloc(size_t n, unsigned caps) { assert(caps & MALLOC_CAP_SPIRAM); return malloc(n); }
static bool probe_number(const char *arg, uint32_t limit, uint32_t *value)
{
    char *end;
    unsigned long n = strtoul(arg, &end, 10);
    *value = (uint32_t)n;
    return *arg && !*end && n <= limit;
}

#include "lr2021_survey.inc"

static int64_t yield_at;
static bool keep_lease(void) { return now < yield_at; }

static void sliced_links(void)
{
    lr_link_cursor_t cursor = {0};
    lr_link_detect_t evidence;
    lr_link_window_t window;
    bool cad = false, burst = false;
    for (unsigned i = 0; i < 35 + 2*ENERGY_WINDOWS; i++) {
        now += 2000000; /* Other sources own the intervening turns. */
        assert(mesh_hold(true));
        unsigned prior_holds = holds, prior_releases = releases;
        int64_t end = now + 500000;
        yield_at = end;
        assert(lr20xx_link_window(&evidence,&cursor,end,keep_lease,&window) == ESP_OK);
        assert(now <= end + 10000 && holds == prior_holds && releases == prior_releases);
        if (window.result.kind == LR_LINK_HOPPING) {
            assert(window.seen_us <= now && window.hz && window.channel_hits);
            cad |= window.sf == 7 && window.result.rate_hz == 100;
            burst |= window.result.type == LR_LINK_CROSSFIRE_BURST && window.result.rate_hz == 150;
        }
        mesh_hold(false);
    }
    assert(cursor.bank == 0 && cursor.profile == 0 && cursor.band == 0 && cad && burst);
    assert(mesh_hold(true));
    yield_at = now + 20000;
    assert(lr20xx_link_window(&evidence,&cursor,now+500000,keep_lease,&window) == ESP_OK);
    assert(now == yield_at);
    mesh_hold(false);
}

/* LAKE TV or a capture has the radio: every survey says so, touches nothing,
   and the next one starts as if nothing had been asked. */
static void radio_in_use(void)
{
    static lr_link_survey_t link;
    lr_reader_detect_t reader;
    unsigned held = holds, given = releases, put_back = restores, cads = cad_calls;
    uint32_t hz = tuned_hz;
    lr.rx_mode = true;
    radio_taken = true;
    refusals = 0;
    assert(lr20xx_detect_readers(5, &reader) == ESP_ERR_TIMEOUT);
    assert(lr20xx_detect_links(5, &link) == ESP_ERR_TIMEOUT);
    assert(refusals == 2 && holds == held && releases == given);

    /* The burst window, entered with the mesh already held by its caller. */
    lr_link_cursor_t cursor = {.profile = 5};
    lr_link_detect_t evidence;
    lr_link_window_t window;
    assert(lr20xx_link_window(&evidence, &cursor, now + 500000, NULL, &window) == ESP_ERR_TIMEOUT);
    assert(refusals == 3 && cursor.bank == 0 && lr.rx_mode);
    assert(restores == put_back && cad_calls == cads && tuned_hz == hz);
    assert(!locked && !atomic_load(&s_iq_live_active));
    radio_taken = lr.rx_mode = false;
    assert(lr20xx_detect_readers(5, &reader) == ESP_OK && holds == releases);
}

int main(void)
{
    lr_link_survey_t link;
    lr_reader_detect_t reader;
    char *bad_duration[] = {"lora", "elrs", "0"};
    assert(lr20xx_detect_command(3, bad_duration) == 1 && holds == 0);
    char *rfid_command[] = {"lora", "rfid", "1"};
    chip = LS_LORA_CHIP_NONE;
    assert(lr20xx_detect_command(3, rfid_command) == 1 && holds == 0);
    assert(lr20xx_detect_readers(2, &reader) == ESP_ERR_NOT_SUPPORTED && holds == 0);
    chip = LS_LORA_CHIP_LR20XX;
    mesh_busy = true;
    assert(lr20xx_detect_links(3, &link) == ESP_ERR_TIMEOUT && releases == 1 && cad_calls == 0);
    holds = releases = 0;
    mesh_busy = false;
    failure = ESP_ERR_INVALID_RESPONSE;
    assert(lr20xx_detect_links(20, &link) == failure && releases == 1);
    assert(lr20xx_detect_readers(5, &reader) == failure && releases == 2);
    assert(!atomic_load(&s_iq_live_active));
    atomic_store(&s_iq_live_active, true);
    assert(lr20xx_detect_readers(5, &reader) == ESP_ERR_INVALID_STATE && atomic_load(&s_iq_live_active));
    atomic_store(&s_iq_live_active, false);
    failure = ESP_OK;
    assert(lr20xx_detect_readers(5, &reader) == ESP_OK);
    assert(lr_reader_result(&reader).kind == LR_READER_HOPPING);
    assert(lr20xx_detect_links(60, &link) == ESP_OK);
    lr_link_result_t r = lr_link_result(&link.cad[0][2]);
    assert(r.kind == LR_LINK_HOPPING && r.rate_hz == 100);
    assert(link.cad[0][2].probes[39] && link.cad[1][4].probes[12]);
    r = lr_link_result(&link.energy[0]);
    assert(r.kind == LR_LINK_HOPPING && r.rate_hz == 150);
    assert(link.energy[0].probes[51] && link.energy[1].probes[13]);
    assert(holds == releases && restores == 2 && !locked && !atomic_load(&s_iq_live_active));
    assert(lr20xx_detect_command(3, rfid_command) == 0 && holds == releases);
    sliced_links();
    radio_in_use();
    puts("survey: absent radio, radio in use, mesh refusal, faults, busy owner, complete banks and handback passed");
}
