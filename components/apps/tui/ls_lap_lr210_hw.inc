/* Only this task owns the mesh hold and makes LR2021 bus calls. */
typedef struct {
    lr_job_t *job;
    bool background;
    int error;
    int64_t last_stats_us;
} lr_run_t;

static int lr_error(esp_err_t err) {
    switch (err) {
    case ESP_OK: return 0;
    case ESP_ERR_INVALID_ARG: return LAP_IO_EINVAL;
    case ESP_ERR_INVALID_STATE: return LAP_IO_EBUSY;
    case ESP_ERR_NOT_FOUND:
    case ESP_ERR_NOT_SUPPORTED: return LAP_IO_ENOTSUP;
    case ESP_ERR_TIMEOUT: return LAP_IO_ETIMEOUT;
    case ESP_ERR_NO_MEM: return LAP_IO_ELIMIT;
    default: return LAP_IO_EIO;
    }
}

static bool lr_continue(lr_run_t *run) {
    lk();
    bool live = run->job->id > 0;
    bool changed = run->background != run->job->background;
    ul();
    if (!live) return false;
    if (changed || (run->background && ls_mesh_radio_svc_yield())) {
        run->error = LAP_IO_EBUSY;
        return false;
    }
    return true;
}

static bool lr_scan_sink(void *arg, const lr20xx_chip_packet_t *packet) {
    lr_run_t *run = arg;
    lr_job_t *j = run->job;
    if (!lr_continue(run)) return false;
    if (packet) {
        if (packet->channel >= j->scan.config.count) {
            run->error = LAP_IO_EIO;
            return false;
        }
        lk();
        if (j->head - j->tail == 8) j->dropped++;
        else {
            lap_lrscan_packet_t *p = &j->scan.packets[j->head++ % 8];
            *p = (lap_lrscan_packet_t){.rssi_dbm = packet->rssi_dbm, .snr_db = packet->snr_db,
                .channel = packet->channel, .crc_ok = packet->crc_ok, .length = packet->len};
            memcpy(p->bytes, packet->data, packet->len);
        }
        ul();
    } else if (esp_timer_get_time() - run->last_stats_us >= 250000) {
        lr20xx_chip_scan_stats_t stats;
        run->error = lr_error(ls_lora_multi_scan_counters(&stats));
        if (run->error) return false;
        lk();
        j->status.passes = stats.passes;
        j->status.cads = stats.cads;
        j->status.lost = stats.rx_lost;
        ul();
        run->last_stats_us = esp_timer_get_time();
    }
    return true;
}

static int lr_run_scan(lr_run_t *run) {
    lr_job_t *j = run->job;
    const lap_lrscan_config_t *src = &j->scan.config;
    /* The worker stack is in PSRAM. */
    lr20xx_chip_chan_t channels[LAP_LRSCAN_CHANNELS];
    for (unsigned i = 0; i < src->count; ++i) {
        const lap_lrscan_channel_t *ch = &src->channels[i];
        channels[i] = (lr20xx_chip_chan_t){.hz = ch->frequency_hz, .bw_hz = ch->bandwidth_hz, .sf = ch->sf};
    }
    lr20xx_chip_scan_cfg_t cfg = {.chans = channels, .n = src->count, .sync_word = src->sync_word,
                                  .cad_symbols = 1, .cad_flags = 0x10, .poll_ms = 10};
    lr20xx_chip_scan_stats_t stats;
    int e = lr_error(ls_lora_multi_scan(&cfg, lr_scan_sink, run, &stats));
    lk();
    j->status.passes = stats.passes;
    j->status.cads = stats.cads;
    j->status.lost = stats.rx_lost;
    ul();
    return e;
}

static int lr_run_zb(lr_run_t *run) {
    lr_job_t *j = run->job;
    lk();
    unsigned current = j->channel;
    ul();
    int e = lr_error(lr20xx_zb_listen(current));
    if (e) return e;
    while (lr_continue(run)) {
        lk();
        unsigned channel = j->channel;
        ul();
        if (channel != current) {
            e = lr_error(lr20xx_zb_hop(channel));
            if (e) break;
            current = channel;
        }
        lr20xx_zb_frame_t f;
        for (unsigned n = 0; n < 32 && lr20xx_zb_read(&f); ++n) {
            lk();
            if (j->head - j->tail < 8) {
                lap_zb_frame_t *out = &j->frames[j->head++ % 8];
                *out = (lap_zb_frame_t){.timestamp_us = f.timestamp_us, .rssi_half_dbm = f.rssi_half_dbm,
                    .channel = f.channel, .lqi_quarter_db = f.lqi_quarter_db,
                    .fcs_ok = f.fcs_ok, .length = f.length};
                memcpy(out->psdu, f.psdu, f.length);
            }
            ul();
        }
        vTaskDelay(1);
    }
    int stop = lr_error(lr20xx_zb_stop());
    return e ? e : stop;
}

/* The SX1262 looks at one frequency at a time, so the time a row takes picks its
   columns: the most that fit in SX_BAND_ROW_US, and never columns with holes
   between them. A look costs the wait for the filter, twice as long at 125 kHz
   and narrower, and 1.6 ms of commands and rests; measured at 1.9 ms for
   500 kHz, 3.9 for 125, 6.3 for 62.5 and 11 for 31.25. When nothing fits the
   band takes what it takes, with the most columns that cost no more than a
   quarter on top. */
#define SX_BAND_ROW_US 500000u
static uint32_t sx_band_row_us(uint32_t span, unsigned n, unsigned *looks) {
    const uint32_t step = span / n;
    ls_lora_scan_plan_t p;
    ls_lora_scan_plan(0, step * (n - 1), (int)n, &p);
    if ((uint64_t)p.bw_hz * (unsigned)p.looks < step) return UINT32_MAX;
    *looks = (unsigned)p.looks;
    return n * *looks * (p.settle_us * (p.bw_hz <= 125000u ? 2 : 1) + 1600u);
}
static unsigned sx_band_columns(uint32_t span, unsigned most, unsigned *looks) {
    uint32_t least = UINT32_MAX;
    for (unsigned n = most; n >= 8; --n) {
        const uint32_t us = sx_band_row_us(span, n, looks);
        if (us <= SX_BAND_ROW_US) return n;
        if (us < least) least = us;
    }
    for (unsigned n = most; n > 8; --n)
        if (sx_band_row_us(span, n, looks) <= least + least / 4) return n;
    return (void)sx_band_row_us(span, 8, looks), 8;
}

/* A column is a stretch of the band, so the first and the last are looked at
   half a column inside the ends. */
static int lr_run_band_sx(lr_run_t *run) {
    lr_job_t *j = run->job;
    uint32_t lo = 0, hi = 0;
    unsigned n = 0, looks = 1, misses = 0;
    int64_t row_t0 = 0;
    int e = 0;
    while (!e && lr_continue(run)) {
        lk();
        const uint32_t want_lo = j->band.lo, want_hi = j->band.hi;
        const unsigned columns = j->band.columns;
        ul();
        if (want_lo != lo || want_hi != hi) {
            lo = want_lo;
            hi = want_hi;
            n = sx_band_columns(hi - lo, columns, &looks);
            const uint32_t half = (hi - lo) / n / 2;
            e = lr_error(ls_lora_scan_begin(lo + half, hi - half));
            row_t0 = 0;
            if (e) break;
        }
        const int64_t now = esp_timer_get_time();
        if (!row_t0) row_t0 = now;
        bool done = false;
        if (ls_lora_scan_pass(j->band.work, (int)n, &done) <= 0) {
            if (++misses >= 8) e = LAP_IO_EIO;
        } else misses = 0;
        if (done) {
            const int64_t end = esp_timer_get_time();
            const uint32_t ms = (uint32_t)((end - row_t0 + 999) / 1000);
            row_t0 = end;
            lk();
            memcpy(j->band.dbm, j->band.work, n * sizeof(float));
            j->band.n = (int)n;
            /* Back at the same frequency only a row later. */
            j->band.row = (lap_band_row_t){.lo_hz = lo, .hi_hz = hi, .serial = j->band.row.serial + 1,
                .period_ms = ms, .points = n * looks, .missed_ms = ms};
            ul();
        }
        vTaskDelay(1);
    }
    const int ended = lr_error(ls_lora_scan_end());
    return e ? e : ended;
}

/* FALLS' own scan task does the looking; this one asks and hands over rows. */
static int lr_run_band(lr_run_t *run) {
    if (ls_lora_fitted() == LS_LORA_CHIP_SX126X) return lr_run_band_sx(run);
    lr_job_t *j = run->job;
    uint32_t seen = 0;
    int e = 0;
    while (!e && lr_continue(run)) {
        lk();
        lr_chip_wf_cfg_t cfg = {j->band.lo, j->band.hi, (int)j->band.columns, 0};
        ul();
        const uint32_t can = (cfg.hi_hz - cfg.lo_hz) / LR20XX_SCAN_BW_MIN_HZ, half = (uint32_t)cfg.cols / 2;
        cfg.points = (int)(can < half ? can : half);
        if (cfg.points < 32) cfg.points = 32;
        if (!ls_lora_rx_range_ok(ls_lora_caps(), cfg.lo_hz, cfg.hi_hz)) e = LAP_IO_EINVAL;
        else e = lr_error(lr_chip_wf_start(&cfg));
        lr_chip_wf_row_t r;
        if (!e && lr_chip_wf_read(j->band.work, &r, seen)) {
            seen = r.serial;
            if (r.done) {
                lk();
                memcpy(j->band.dbm, j->band.work, (size_t)r.n * sizeof(float));
                j->band.n = r.n;
                j->band.row = (lap_band_row_t){.lo_hz = r.lo_hz, .hi_hz = r.hi_hz,
                    .serial = j->band.row.serial + 1, .period_ms = r.period_ms,
                    .points = r.points, .missed_ms = r.gap_ms};
                ul();
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    lr_chip_wf_stop();
    return e;
}

static int lr_run(lr_run_t *run) {
    lr_job_t *j = run->job;
    for (unsigned tries = 0; ; ++tries) {
        if (!lr_continue(run)) return run->error;
        if (run->background ? ls_mesh_radio_hold_svc(true) : ls_mesh_radio_hold(true)) break;
        if (tries == 299) return LAP_IO_EBUSY;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (ls_field_owned() || ls_lora_scanning() || lr_spec_center()) return LAP_IO_EBUSY;
    int e = lr_error(ls_lora_start());
    if (e) return e;
    if (!(lr_features() & j->feature & ~0x4000)) return LAP_IO_ENOTSUP;
    if (j->feature != LAP_RADIO_IEEE802154 && !ls_lora_cfg()) {
        ls_lora_cfg_t defaults;
        ls_lora_cfg_default(&defaults);
        e = lr_error(ls_lora_configure(&defaults));
        if (e) return e;
    }
    if (!lr_continue(run)) return run->error;
    lk();
    j->status.state = LAP_IO_RUNNING;
    ul();
    if (j->feature == LAP_RADIO_MULTI_SCAN) return lr_run_scan(run);
    if (j->feature == LAP_RADIO_IEEE802154) return lr_run_zb(run);
    if (j->feature == LR_BAND) return lr_run_band(run);
    if (ls_lora_fitted() == LS_LORA_CHIP_SX126X) {
        const unsigned n = j->sweep.count;
        float two[2], *row = n > 1 ? j->sweep.dbm : two;      /* a row has two ends */
        e = lr_error(ls_lora_scan_begin(j->sweep.start, j->sweep.start + j->sweep.step * (n > 1 ? n - 1 : 1)));
        if (e) return e;
        if (ls_lora_scan_sweep(row, n > 1 ? (int)n : 2) <= 0) e = LAP_IO_EIO;
        if (n == 1) j->sweep.dbm[0] = two[0];
        const int ended = lr_error(ls_lora_scan_end());
        return e ? e : ended;
    }
    lr20xx_chip_sweep_cfg_t cfg = {.start_hz = j->sweep.start, .step_hz = j->sweep.step,
        .bw_hz = 62500, .points = j->sweep.count, .avg = 4, .dwell = 1000};
    return lr_error(lr20xx_chip_sweep(&cfg, j->sweep.dbm, NULL));
}

static void lr_worker(void *arg) {
    lr_job_t *j = arg;
    lk();
    lr_run_t run = {.job = j, .background = j->background};
    ul();
    int e = lr_run(&run);
    if (run.background) ls_mesh_radio_hold_svc(false);
    else ls_mesh_radio_hold(false);
    lk();
    lr_finished_locked(j, e ? e : run.error);
    ul();
    vTaskDeleteWithCaps(NULL);
}
