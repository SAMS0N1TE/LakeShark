/* The FCC and EU tables in ExpressLRS src/lib/FHSS/FHSS.cpp. */
#include "lr2021_survey.h"

typedef struct {
    const char *name;
    uint32_t first, step, energy_first;
    unsigned channels, energy_channels;
} survey_band_t;
static const survey_band_t survey_bands[] = {
    {"FCC915", 903500000, 600000, 902250000, 40, 52},
    {"EU868", 863275000, 525000, 863250000, 13, 14},
};

typedef struct {
    lr_link_detect_t *link;
    unsigned first, tried;
    int64_t end;
    lr_survey_keep_t keep;
} cad_window_t;

static bool survey_cad_pass(void *ctx, unsigned tried, int hit, int64_t us)
{
    cad_window_t *w = ctx;
    if (tried > w->tried) w->tried = tried;
    for (unsigned i = 0; i < tried; i++) w->link->probes[w->first + i]++;
    if (hit >= 0) lr_link_hit(w->link, w->first + (unsigned)hit, us);
    return us < w->end && (!w->keep || w->keep());
}

typedef struct {
    lr_reader_detect_t *reader;
    float row[LR_READER_BINS];
    int64_t end;
    lr_survey_keep_t keep;
} reader_window_t;

static bool survey_reader_row(void *ctx, int64_t us)
{
    reader_window_t *w = ctx;
    lr_reader_frame(w->reader, us, w->row);
    return esp_timer_get_time() < w->end && (!w->keep || w->keep());
}

static atomic_flag survey_busy = ATOMIC_FLAG_INIT;

static esp_err_t survey_take(void)
{
    if (atomic_flag_test_and_set(&survey_busy)) return ESP_ERR_INVALID_STATE;
    if (ls_lora_chip() != LS_LORA_CHIP_LR20XX) {
        atomic_flag_clear(&survey_busy);
        return ESP_ERR_NOT_SUPPORTED;
    }
    const bool held = ls_lora_hw_lock_wait();
    bool supported = s_bound && s_info.lr2021 && s_info.fw_major == 1 && s_info.fw_minor == 24;
    ls_lora_hw_unlock();
    if (!held || !supported) {
        atomic_flag_clear(&survey_busy);
        return held ? ESP_ERR_NOT_SUPPORTED : ESP_ERR_TIMEOUT;
    }
    if (ls_mesh_radio_hold) {
        for (unsigned i = 0; i < 300; i++) {
            if (ls_mesh_radio_hold(true)) return ESP_OK;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        ls_mesh_radio_hold(false);
        atomic_flag_clear(&survey_busy);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static void survey_give(void)
{
    if (ls_mesh_radio_hold) ls_mesh_radio_hold(false);
    atomic_flag_clear(&survey_busy);
}

esp_err_t lr20xx_reader_window(int64_t end, lr_survey_keep_t keep, lr_reader_detect_t *out)
{
    if (!out || end <= esp_timer_get_time()) return ESP_ERR_INVALID_ARG;
    static EXT_RAM_BSS_ATTR reader_window_t window;
    bool idle = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &idle, true)) return ESP_ERR_INVALID_STATE;
    lr_reader_init(out);
    window.reader = out;
    window.keep = keep;
    window.end = end;
    const lr20xx_chip_sweep_cfg_t cfg = {.start_hz = LR_READER_FIRST_HZ, .step_hz = LR_READER_STEP_HZ,
        .points = LR_READER_BINS, .bw_hz = 200000, .avg = 4, .dwell = 180};
    esp_err_t err = cop_sweep(&cfg, window.row, NULL, survey_reader_row, &window);
    atomic_store(&s_iq_live_active, false);
    return err;
}

esp_err_t lr20xx_detect_readers(unsigned seconds, lr_reader_detect_t *out)
{
    if (!out || !seconds || seconds > 3600) return ESP_ERR_INVALID_ARG;
    lr_reader_init(out);
    esp_err_t err = survey_take();
    if (err != ESP_OK) return err;
    err = lr20xx_reader_window(esp_timer_get_time() + (int64_t)seconds * 1000000, NULL, out);
    survey_give();
    return err;
}

/* Carrier edges also cover non-LoRa modes. A retune must see quiet before
   it can start a burst, or our own sweep would look like hopping. */
static esp_err_t survey_energy(const survey_band_t *band, lr_link_detect_t *link, unsigned *channel,
                               int64_t end, lr_survey_keep_t keep, lr_link_window_t *out)
{
    bool idle = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &idle, true)) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ls_lora_hw_lock_live() ? cop_state_ok_locked() : ESP_ERR_TIMEOUT;
    const bool touched = err == ESP_OK, rx = lr.rx_mode || lr.rearm;
    uint32_t middle = band->energy_first + (band->energy_channels / 2) * 500000;
    if (touched) {
        lr.programmed = lr.rx_mode = lr.rearm = false;
        err = setup_radio(LR20XX_PKT_TYPE_GFSK, middle);
    }
    const lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(500000);
    if (err == ESP_OK) err = step_lr(lr20xx_gfsk_set_modulation(100000, 0, bw.index, 40000), "burst filter");
    if (err == ESP_OK) err = lr20xx_set_rx(0xffffff);
    unsigned slot = *channel;
    while (err == ESP_OK && esp_timer_get_time() < end && (!keep || keep())) {
        /* Reverse every other step to avoid following a hopper at a fixed offset. */
        unsigned index = slot & 1 ? band->energy_channels-1-slot/2 : slot/2;
        unsigned ch = (index * 9) % band->energy_channels;
        uint32_t hz = band->energy_first + ch * 500000;
        err = lr20xx_set_rf_frequency(hz);
        if (err != ESP_OK) break;
        esp_rom_delay_us(250);
        uint32_t probes_before = link->probes[ch];
        lr_burst_t burst = {0};
        int64_t dwell_end = esp_timer_get_time() + 27000;
        if (dwell_end > end) dwell_end = end;
        while (esp_timer_get_time() < dwell_end) {
            float dbm;
            err = get_rssi_inst_locked(&dbm);
            if (err != ESP_OK) break;
            int64_t edge;
            link->probes[ch]++;
            if (lr_link_burst(&burst, dbm, esp_timer_get_time(), &edge)) lr_link_hit(link, ch, edge);
        }
        if (out && link->probes[ch] != probes_before) {
            if (!out->lo_hz || hz < out->lo_hz) out->lo_hz = hz;
            if (hz > out->hi_hz) out->hi_hz = hz;
        }
        slot = (slot + 1) % band->energy_channels;
        if (esp_timer_get_time() < end) vTaskDelay(1);
    }
    *channel = slot;
    if (touched) {
        esp_err_t restore = cop_finish_locked(rx, "burst scan finished");
        if (err == ESP_OK) err = restore;
    }
    ls_lora_hw_unlock();
    atomic_store(&s_iq_live_active, false);
    return err;
}

/* At 150 Hz on 52 channels a half-second window often hears only one burst. */
enum { ENERGY_WINDOWS = 20 };

/* One CAD bank or one burst window. The cursor survives radio handback. */
static esp_err_t survey_bank(lr_link_detect_t *link, lr_link_cursor_t *c, int64_t end,
                             lr_survey_keep_t keep, lr_link_window_t *out, unsigned banks)
{
    const survey_band_t *band = &survey_bands[c->band];
    unsigned first = c->bank * 8;
    bool energy = c->profile == 5;
    unsigned n = energy ? band->energy_channels : band->channels - first;
    if (!energy && n > 8) n = 8;
    uint32_t step = energy ? 500000 : band->step;
    uint32_t base = energy ? band->energy_first : band->first;
    int64_t before = link->last_us;
    esp_err_t err;
    if (out) *out = (lr_link_window_t){.sf = energy ? 0 : 5+c->profile, .band_mhz = c->band ? 868 : 915};
    if (energy) {
        err = survey_energy(band, link, &c->energy_channel, end, keep, out);
    } else {
        EXT_RAM_BSS_ATTR static lr20xx_chip_chan_t channels[8];
        for (unsigned i = 0; i < n; i++)
            channels[i] = (lr20xx_chip_chan_t){.hz = base + (first+i)*step,
                .bw_hz = 500000, .sf = 5 + c->profile};
        lr20xx_chip_scan_cfg_t cfg = {.chans = channels, .n = n, .cad_symbols = 1,
            .cad_flags = 0x10, .cad_deadline_us = out ? end : 0};
        cad_window_t w = {.link = link, .first = first, .end = end, .keep = keep};
        err = lr20xx_chip_cad_scan(&cfg, survey_cad_pass, &w, NULL);
        if (out && w.tried) {
            out->lo_hz = base + first*step;
            out->hi_hz = base + (first+w.tried-1)*step;
        }
    }
    if (err != ESP_OK) return err;
    if (out) {
        if (!out->lo_hz) return ESP_OK;
        if (link->last_us > before) {
            out->result = lr_link_result(link);
            out->channel = link->last_channel;
            out->channel_hits = link->hits[link->last_channel];
            out->hz = base + link->last_channel*step;
            out->seen_us = link->last_us;
        }
    }
    c->bank += banks;
    if (c->bank == (energy ? ENERGY_WINDOWS : (band->channels+7)/8)) {
        c->bank = c->energy_channel = 0;
        if (++c->band == 2) {
            c->band = 0;
            c->profile = (c->profile+1)%6;
        }
    }
    return ESP_OK;
}

esp_err_t lr20xx_link_window(lr_link_detect_t *link, lr_link_cursor_t *c, int64_t end,
                             lr_survey_keep_t keep, lr_link_window_t *out)
{
    if (!link || !c || !out || c->profile >= 6 || c->band >= 2 ||
        c->bank >= (c->profile == 5 ? ENERGY_WINDOWS : (survey_bands[c->band].channels+7)/8) ||
        c->energy_channel >= survey_bands[c->band].energy_channels ||
        end <= esp_timer_get_time()) return ESP_ERR_INVALID_ARG;
    /* Retain coverage across long gaps but discard old hits and cadence. */
    int64_t now = esp_timer_get_time();
    if (!c->evidence_since_us || now-c->evidence_since_us > 60000000) {
        lr_link_init(link, c->profile == 5 ? 0 : 5+c->profile);
        c->evidence_since_us = now;
    }
    unsigned band = c->band, profile = c->profile;
    esp_err_t err = survey_bank(link, c, end, keep, out, 1);
    if (err == ESP_OK && band != c->band) {
        /* At SF9 packets arrive every 40 ms and several use the same channel.
           Sample more banks when there are bursts but too few independent
           hops. Bound extra time so other profiles keep their turns. */
        if (profile == 4 && link->intervals && link->matches[0] &&
            lr_link_result(link).kind == LR_LINK_ACTIVITY &&
            now-c->evidence_since_us < 24000000) {
            c->band = band;
            c->profile = profile;
        } else c->evidence_since_us = 0;
    }
    return err;
}

static esp_err_t survey_link_cycle(lr_link_survey_t *out, int64_t end)
{
    lr_link_cursor_t c = {0};
    for (unsigned remaining = 49; remaining;) {
        int64_t now = esp_timer_get_time();
        if (now >= end) break;
        lr_link_detect_t *link = c.profile == 5 ? &out->energy[c.band] : &out->cad[c.band][c.profile];
        unsigned weight = c.profile == 5 ? 7 : 1;
        esp_err_t err = survey_bank(link, &c, now + (end-now)*weight/remaining, NULL, NULL,
                                    c.profile == 5 ? ENERGY_WINDOWS : 1);
        remaining -= weight;
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

esp_err_t lr20xx_detect_links(unsigned seconds, lr_link_survey_t *out)
{
    if (!out || !seconds || seconds > 3600) return ESP_ERR_INVALID_ARG;
    for (unsigned b = 0; b < 2; b++) {
        for (unsigned p = 0; p < 5; p++) lr_link_init(&out->cad[b][p], 5+p);
        lr_link_init(&out->energy[b], 0);
    }
    esp_err_t err = survey_take();
    if (err != ESP_OK) return err;
    int64_t end = esp_timer_get_time() + (int64_t)seconds * 1000000;
    while (err == ESP_OK && esp_timer_get_time() < end) {
        int64_t until = esp_timer_get_time() + 60000000;
        err = survey_link_cycle(out, until < end ? until : end);
    }
    survey_give();
    return err;
}

static void survey_link_report(const lr_link_survey_t *s)
{
    static const char *const verdict[] = {"no activity", "insufficient hopping evidence",
        "fixed-channel activity", "ELRS-like LoRa hopping link"};
    lr_link_result_t best = {0};
    unsigned best_band = 0, best_profile = 0;
    for (unsigned b = 0; b < 2; b++) {
        const survey_band_t *band = &survey_bands[b];
        printf("%s CAD hits/attempts by channel (SF5..SF9)\n", band->name);
        for (unsigned ch = 0; ch < band->channels; ch++) {
            printf("%.4f MHz", (band->first + ch * band->step) / 1e6);
            for (unsigned p = 0; p < 5; p++)
                printf(" %lu/%lu", (unsigned long)s->cad[b][p].hits[ch], (unsigned long)s->cad[b][p].probes[ch]);
            puts("");
        }
        printf("%s RSSI bursts/samples by channel\n", band->name);
        for (unsigned ch = 0; ch < band->energy_channels; ch++)
            printf("%.2f MHz %lu/%lu\n", (band->energy_first + ch * 500000) / 1e6,
                   (unsigned long)s->energy[b].hits[ch], (unsigned long)s->energy[b].probes[ch]);
        for (unsigned p = 0; p < 6; p++) {
            const lr_link_detect_t *link = p == 5 ? &s->energy[b] : &s->cad[b][p];
            lr_link_result_t r = lr_link_result(link);
            if (r.kind > best.kind || (r.kind == best.kind && (r.confidence > best.confidence ||
                (r.confidence == best.confidence && r.hits > best.hits)))) {
                best = r;
                best_band = b;
                best_profile = p;
            }
        }
    }
    const char *label = verdict[best.kind];
    if (best.type == LR_LINK_ELRS_BURST) label = "ELRS-compatible burst hopping";
    if (best.type == LR_LINK_CROSSFIRE_BURST) label = "Crossfire-compatible burst hopping";
    printf("elrs: %s, confidence %u/100", label, best.confidence);
    if (best.hits) {
        printf(", %s ", survey_bands[best_band].name);
        if (best_profile == 5) printf("RSSI");
        else printf("SF%u", 5 + best_profile);
        printf(", %u active channels", best.channels);
    }
    if (best.rate_hz) printf(", likely %u Hz on air", best.rate_hz);
    puts("");
}

int lr20xx_detect_command(int argc, char **argv)
{
    bool reader = !strcmp(argv[1], "rfid");
    uint32_t seconds = reader ? 10 : 60;
    if (argc > 3 || (argc == 3 && (!probe_number(argv[2], 3600, &seconds) || !seconds))) {
        printf("usage: lora %s [seconds 1..3600]\n", argv[1]);
        return 1;
    }
    void *state = heap_caps_malloc(reader ? sizeof(lr_reader_detect_t) : sizeof(lr_link_survey_t),
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!state) { puts("lora: no PSRAM for survey"); return 1; }
    printf("lora %s: listening for %lu s\n", argv[1], (unsigned long)seconds);
    esp_err_t err = reader ? lr20xx_detect_readers(seconds, state) : lr20xx_detect_links(seconds, state);
    if (err != ESP_OK) printf("lora %s: survey failed: %s (%d)\n", argv[1], esp_err_to_name(err), (int)err);
    else if (reader) {
        lr_reader_detect_t *s = state;
        lr_reader_result_t r = lr_reader_result(s);
        static const char *const labels[] = {"no narrow carrier", "insufficient reader evidence",
            "fixed carrier, possible reader", "reader-like hopping carrier"};
        printf("rfid: %s, confidence %u/100, %u/%u sweeps with a peak, %u/%u reader-like dwells",
               labels[r.kind], r.confidence, s->peaks, s->frames, s->good_dwells, s->dwells);
        if (r.channel >= 0) printf(", %.2f MHz", (LR_READER_FIRST_HZ + r.channel * LR_READER_STEP_HZ) / 1e6);
        puts("");
    } else survey_link_report(state);
    free(state);
    return err != ESP_OK;
}
