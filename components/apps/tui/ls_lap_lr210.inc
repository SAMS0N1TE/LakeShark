/* The packet lease stays with the worker until the chip has been restored. */
#if defined(ESP_PLATFORM) && !defined(LS_LAP_HOST_TEST)
#define LR_DEVICE 1
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "ls_lora_hop.h"
#include "lr_chip_wf.h"
#include "ls_lap_service.h"
#include "ls_mesh.h"
#include "ls_field.h"
#include "lr_iq_spectrum.h"
#include "esp_heap_caps.h"
#else
#define LR_DEVICE 0
#endif

typedef struct {
    int id, feature;
    bool reserved, working, background;
    unsigned head, tail, dropped, channel;
    lap_lrscan_status_t status;
    union {
        struct {
            lap_lrscan_config_t config;
            lap_lrscan_packet_t packets[8];
        } scan;
        lap_zb_frame_t frames[8];
        struct {
            uint32_t start, step;
            unsigned count;
            float dbm[LAP_SWEEP_POINTS];
        } sweep;
        struct {
            uint32_t lo, hi, seen;
            unsigned columns;
            int n;                     /* columns of the newest row, 0 none yet */
            lap_band_row_t row;
            float dbm[LAP_BAND_COLUMNS], work[LAP_BAND_COLUMNS];
        } band;
    };
} lr_job_t;

static LS_LAP_POOL lr_job_t lr_jobs[LS_LAP_CONTEXTS];

static int lr_features(void) {
#if LR_DEVICE
    uint32_t caps = ls_lora_fitted_caps();
    /* The SX1262 steps through the channels one by one, and sweeps RSSI. */
    if (ls_lora_fitted() == LS_LORA_CHIP_SX126X) return LAP_RADIO_MULTI_SCAN | LAP_RADIO_CHIP_SWEEP;
    if (!(caps & LS_LORA_CAP_RX_EXT)) return 0;
    int bits = LAP_RADIO_RX_24GHZ | LAP_RADIO_IEEE802154;
    if (caps & LS_LORA_CAP_CHIP_PROGRAMS) bits |= LAP_RADIO_MULTI_SCAN | LAP_RADIO_CHIP_SWEEP;
    return bits;
#else
    lap_radio_info_t r;
    if (ls_lap_radio_snapshot(0, &r) < 0 || !r.present || r.kind != LAP_RADIO_KIND_SIM) return 0;
    return LAP_RADIO_MULTI_SCAN | LAP_RADIO_IEEE802154 | LAP_RADIO_CHIP_SWEEP | LAP_RADIO_RX_24GHZ;
#endif
}

int lap_radio_features(void) {
    if (!ls_lap_api_inside()) return LAP_IO_EINVAL;
    if (!(ls_lap_granted() & LAP_CAP_RADIO_RX)) return LAP_IO_EACCES;
    return lr_features();
}

static int lr_access(int feature) {
    int bits = lap_radio_features();
    if (bits < 0) return bits;
    return (bits & feature) ? 0 : LAP_IO_ENOTSUP;
}

/* A negative ID occupies the packet slot without minting a packet handle. */
#define LR_WORKER_RESERVATION (-1)

static void lr_release_locked(lr_job_t *j) {
    if (j->reserved) {
        p4_rx_slots[j - lr_jobs].id = 0;
        j->reserved = false;
    }
}

/* Called with the mailbox lock. The I/O worker starts after older hardware closes. */
static int lr_open_locked(lr_job_t *j, int feature) {
    if (j->id || p4_rx.id || atomic_load(&p4_physical_tx) ||
        p4_tx.status.state == LAP_IO_QUEUED || p4_tx.status.state == LAP_IO_RUNNING ||
        !ls_lap_resource_claim(LS_LAP_LEASE_PACKET, true)) return LAP_IO_EBUSY;
    memset(j, 0, sizeof(*j));
    j->id = handle();
    p4_rx.id = LR_WORKER_RESERVATION;
    p4_rx.kind = 0;
    j->reserved = true;
    j->feature = feature;
    j->status.state = LAP_IO_QUEUED;
    return j->id;
}

static void lr_close_locked(lr_job_t *j) {
    j->id = 0;
    if (!j->working) lr_release_locked(j);
}

static bool lr_hz_ok(uint32_t hz) {
    return hz >= 104000000u && hz <= 2740000000u;
}

static int lr_start_access(int feature) {
    int e = lr_access(feature);
    if (e) return e;
    if (ls_lap_rx_socket_busy() || ls_lap_resource_owner(LS_LAP_LEASE_LEGACY_RADIO)) return LAP_IO_EBUSY;
    return 0;
}

int lap_lrscan_start(const lap_lrscan_config_t *cfg) {
    int e = lr_start_access(LAP_RADIO_MULTI_SCAN);
    if (e) return e;
    lap_lrscan_config_t c;
    if (!ls_lap_copy_input(&c, cfg, sizeof(c))) return LAP_IO_EINVAL;
    if (c.size != sizeof(c) || c.version != 1 || !c.count || c.count > LAP_LRSCAN_CHANNELS ||
        c.reserved[0] || c.reserved[1]) return LAP_IO_EINVAL;
    for (unsigned i = 0; i < c.count; ++i) {
        const lap_lrscan_channel_t *ch = &c.channels[i];
        if (!lr_hz_ok(ch->frequency_hz) || ch->sf < 5 || ch->sf > 12 ||
            ch->bandwidth_hz < 7813 || ch->bandwidth_hz > 1000000 ||
            (ch->frequency_hz >= 1500000000u) != (c.channels[0].frequency_hz >= 1500000000u) ||
            ch->reserved[0] || ch->reserved[1] || ch->reserved[2]) return LAP_IO_EINVAL;
    }
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_open_locked(j, LAP_RADIO_MULTI_SCAN);
    if (e > 0) j->scan.config = c;
    ul();
    return e;
}

int lap_zb_start(unsigned channel) {
    int e = lr_start_access(LAP_RADIO_IEEE802154);
    if (e) return e;
    if (channel < 11 || channel > 26) return LAP_IO_EINVAL;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_open_locked(j, LAP_RADIO_IEEE802154);
    if (e > 0) j->channel = channel;
    ul();
    return e;
}

int lap_sweep_start(uint32_t start_hz, uint32_t stop_hz, uint32_t step_hz) {
    int e = lr_start_access(LAP_RADIO_CHIP_SWEEP);
    if (e) return e;
    if (!step_hz || !lr_hz_ok(start_hz) || !lr_hz_ok(stop_hz) || stop_hz < start_hz)
        return LAP_IO_EINVAL;
    unsigned count = (stop_hz - start_hz) / step_hz + 1;
    if (count > LAP_SWEEP_POINTS) return LAP_IO_ELIMIT;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_open_locked(j, LAP_RADIO_CHIP_SWEEP);
    if (e > 0) {
        j->sweep.start = start_hz;
        j->sweep.step = step_hz;
        j->sweep.count = count;
    }
    ul();
    return e;
}

static int lr_handle(const lr_job_t *j, int h, int feature) {
    return h > 0 && h == j->id && feature == j->feature ? 0 : LAP_IO_ECLOSED;
}

static int lr_next(int h, int feature, void *out, size_t size) {
    int e = lr_access(feature);
    if (e) return e;
    if (!ptr(out, size)) return LAP_IO_EINVAL;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, feature);
    if (!e && j->head != j->tail) {
        unsigned i = j->tail++ % 8;
        if (feature == LAP_RADIO_MULTI_SCAN) memcpy(out, &j->scan.packets[i], size);
        else memcpy(out, &j->frames[i], size);
        e = 1;
    } else if (!e) e = j->status.error;
    ul();
    return e;
}

int lap_lrscan_next(int h, lap_lrscan_packet_t *out) {
    return lr_next(h, LAP_RADIO_MULTI_SCAN, out, sizeof(*out));
}
int lap_zb_next(int h, lap_zb_frame_t *out) {
    return lr_next(h, LAP_RADIO_IEEE802154, out, sizeof(*out));
}

int lap_lrscan_status(int h, lap_lrscan_status_t *out) {
    int e = lr_access(LAP_RADIO_MULTI_SCAN);
    if (e) return e;
    if (!ptr(out, sizeof(*out))) return LAP_IO_EINVAL;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, LAP_RADIO_MULTI_SCAN);
    if (!e) {
        *out = j->status;
        out->lost += j->dropped;
    }
    ul();
    return e;
}

int lap_zb_hop(int h, unsigned channel) {
    int e = lr_access(LAP_RADIO_IEEE802154);
    if (e) return e;
    if (channel < 11 || channel > 26) return LAP_IO_EINVAL;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, LAP_RADIO_IEEE802154);
    if (!e) e = j->status.error;
    if (!e) j->channel = channel;
    ul();
    return e;
}

static int lr_stop(int h, int feature) {
    int e = lr_access(feature);
    if (e) return e;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, feature);
    if (!e) lr_close_locked(j);
    ul();
    return e;
}
int lap_lrscan_stop(int h) { return lr_stop(h, LAP_RADIO_MULTI_SCAN); }
int lap_zb_stop(int h) { return lr_stop(h, LAP_RADIO_IEEE802154); }

int lap_sweep_result(int h, float *dbm, unsigned capacity) {
    int e = lr_access(LAP_RADIO_CHIP_SWEEP);
    if (e) return e;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, LAP_RADIO_CHIP_SWEEP);
    if (!e) {
        unsigned count = j->sweep.count;
        if (j->reserved) e = LAP_IO_EAGAIN;
        else if (j->status.error) {
            e = j->status.error;
            lr_close_locked(j);
        } else if (capacity < count) e = LAP_IO_ELIMIT;
        else if (!ptr(dbm, count * sizeof(*dbm))) e = LAP_IO_EINVAL;
        else {
            memcpy(dbm, j->sweep.dbm, count * sizeof(*dbm));
            e = (int)count;
            lr_close_locked(j);
        }
    }
    ul();
    return e;
}

/* The feature word is shared with the one-shot sweep; the job says which. */
#define LR_BAND (LAP_RADIO_CHIP_SWEEP | 0x4000)
static bool lr_band_ok(uint32_t lo, uint32_t hi) {
#if LR_DEVICE
    if (ls_lora_fitted() == LS_LORA_CHIP_SX126X && (lo < 150000000u || hi > 960000000u)) return false;
#endif
    return lr_hz_ok(lo) && lr_hz_ok(hi) && hi > lo && hi - lo >= 62500u &&
           (hi <= 1500000000u || lo >= 1500000000u);
}
int lap_band_start(uint32_t lo_hz, uint32_t hi_hz, unsigned columns) {
    int e = lr_start_access(LAP_RADIO_CHIP_SWEEP);
    if (e) return e;
    if (!lr_band_ok(lo_hz, hi_hz) || columns < 64) return LAP_IO_EINVAL;
    if (columns > LAP_BAND_COLUMNS) return LAP_IO_ELIMIT;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_open_locked(j, LR_BAND);
    if (e > 0) {
        j->band.lo = lo_hz;
        j->band.hi = hi_hz;
        j->band.columns = columns;
    }
    ul();
    return e;
}
int lap_band_tune(int h, uint32_t lo_hz, uint32_t hi_hz) {
    int e = lr_access(LAP_RADIO_CHIP_SWEEP);
    if (e) return e;
    if (!lr_band_ok(lo_hz, hi_hz)) return LAP_IO_EINVAL;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, LR_BAND);
    if (!e) e = j->status.error;
    if (!e) {
        j->band.lo = lo_hz;
        j->band.hi = hi_hz;
    }
    ul();
    return e;
}
int lap_band_row(int h, float *dbm, unsigned capacity, lap_band_row_t *row) {
    int e = lr_access(LAP_RADIO_CHIP_SWEEP);
    if (e) return e;
    if (!ptr(row, sizeof(*row))) return LAP_IO_EINVAL;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, LR_BAND);
    if (!e) e = j->status.error;
    if (!e && j->band.n && j->band.seen != j->band.row.serial) {
        const unsigned n = (unsigned)j->band.n;
        if (capacity < n) e = LAP_IO_ELIMIT;
        else if (!ptr(dbm, n * sizeof(*dbm))) e = LAP_IO_EINVAL;
        else {
            memcpy(dbm, j->band.dbm, n * sizeof(*dbm));
            *row = j->band.row;
            j->band.seen = row->serial;
            e = (int)n;
        }
    }
    ul();
    return e;
}
int lap_band_stop(int h) {
    int e = lr_access(LAP_RADIO_CHIP_SWEEP);
    if (e) return e;
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    lk();
    e = lr_handle(j, h, LR_BAND);
    if (!e) lr_close_locked(j);
    ul();
    return e;
}

static void lr_finished_locked(lr_job_t *j, int error) {
    j->status.error = error;
    j->status.state = error ? LAP_IO_FAILED : LAP_IO_DONE;
    j->working = false;
    lr_release_locked(j);
}

#if LR_DEVICE
#include "ls_lap_lr210_hw.inc"
#else
/* One fixture per worker pass keeps empty reads and queued retunes observable. */
static void lr_sim_locked(lr_job_t *j) {
    j->status.state = LAP_IO_RUNNING;
    unsigned n = j->head;
    if (j->feature == LR_BAND) {
        /* A carrier in the middle of the range and one a tenth in, over noise. */
        for (unsigned i = 0; i < j->band.columns; i++)
            j->band.dbm[i] = i == j->band.columns / 2 ? -80.0f : i == j->band.columns / 10 ? -100.0f :
                             -120.0f + (float)((i * 2654435761u + j->band.row.serial * 40503u) >> 29) * 0.4f;
        j->band.n = (int)j->band.columns;
        j->band.row = (lap_band_row_t){.lo_hz = j->band.lo, .hi_hz = j->band.hi, .serial = j->band.row.serial + 1,
                                       .period_ms = 90, .points = j->band.columns, .missed_ms = 10};
    } else if (j->feature == LAP_RADIO_CHIP_SWEEP) {
        for (unsigned i = 0; i < j->sweep.count; i++)
            j->sweep.dbm[i] = -100.0f + (float)(((j->sweep.start + i * j->sweep.step) / 1000u) % 31u);
        lr_finished_locked(j, 0);
    } else if (j->feature == LAP_RADIO_MULTI_SCAN) {
        j->status.passes++;
        j->status.cads += j->scan.config.count;
        if (n < 3) {
            j->scan.packets[n] = (lap_lrscan_packet_t){.rssi_dbm = -75.5f, .snr_db = 6.25f,
                .channel = n % j->scan.config.count, .crc_ok = n != 2, .length = 2, .bytes = {0x4c, n}};
            j->head++;
        }
    } else if (n < 3) {
        /* ACK sequence numbers 0 and 1 have a valid little-endian FCS. */
        static const uint16_t fcs[] = {0xb5b8, 0xa431, 0};
        j->frames[n] = (lap_zb_frame_t){.timestamp_us = (int64_t)now_us(), .channel = j->channel,
            .rssi_half_dbm = -134, .lqi_quarter_db = 28, .fcs_ok = n != 2,
            .length = 5, .psdu = {2, 0, n, (uint8_t)fcs[n], (uint8_t)(fcs[n] >> 8)}};
        j->head++;
    }
}
#endif

static bool lr_service_locked(bool available) {
    lr_job_t *j = &lr_jobs[ls_lap_context_index()];
    if (!j->reserved) return false;
#if LR_DEVICE
    j->background = ls_lap_service_on() && !ls_lap_service_shown();
    if (available && !j->working) {
        j->working = true;
        if (xTaskCreateWithCaps(lr_worker, "lap_lr", 6144, j, 3, NULL,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            lr_finished_locked(j, LAP_IO_ELIMIT);
    }
#else
    if (!(lr_features() & j->feature & ~0x4000)) lr_close_locked(j);
    else if (available) lr_sim_locked(j);
#endif
    return j->reserved;
}
