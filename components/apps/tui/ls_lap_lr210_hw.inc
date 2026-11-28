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
        run->error = lr_error(lr20xx_chip_scan_counters_locked(&stats));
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
    int e = lr_error(lr20xx_chip_lora_scan(&cfg, lr_scan_sink, run, &stats, NULL));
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
    if (!(lr_features() & j->feature)) return LAP_IO_ENOTSUP;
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
