/* Raw bits share the TX mailbox and handle lifetime with other sends. */

#include "lr20xx_iq_limits.h"
#include "ls_tx_unlock.h"

static bool bits_primary_ook(const lap_radio_info_t *info, const lap_bits_config_t *c)
{
    return info->kind == LAP_RADIO_KIND_LR2021 && c->modulation == LAP_BITS_OOK && !ls_lap_radio_b(info);
}

/* Prefer an integral samples/chip ratio near eight. On the measured rates,
   bits_mod_iq rounds each cumulative chip boundary up to a sample. */
static int bits_lr_ook_plan(const lap_radio_info_t *info, const lap_bits_config_t *c, uint32_t *rate_out, uint32_t *air)
{
    const bool unlocked = LS_TX_UNLOCKED;
    const uint32_t chips = (c->nbits + 7u) & ~7u;
    const uint32_t target = c->bitrate * 8u;
    const uint32_t top = unlocked ? LR20XX_IQ_MAX_RATE : lr20xx_iq_rates[LR20XX_IQ_RATE_COUNT - 1];
    if (c->frequency_hz < info->min_hz || c->frequency_hz > UINT32_MAX || c->bitrate > top)
        return LAP_RX_ERANGE;
    const uint32_t custom = target <= top ? target : top / c->bitrate * c->bitrate;
    const uint32_t *rates = unlocked ? &custom : lr20xx_iq_rates;
    const unsigned count = unlocked ? 1 : LR20XX_IQ_RATE_COUNT;

    uint32_t best = 0, distance = UINT32_MAX;
    bool exact = false;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t rate = rates[i];
        size_t pairs = bits_mod_pairs(rate, c->bitrate, chips);
        if (!pairs || pairs > TX_BYTES / 2 || pairs > LR20XX_IQ_MAX_PAIRS)
            continue;
        uint32_t us = ((uint64_t)pairs * 1000000 + rate - 1) / rate;
        if (!unlocked && us > LR20XX_IQ_LIMIT_US)
            continue;
        bool integral = rate % c->bitrate == 0;
        uint32_t diff = rate > target ? rate - target : target - rate;
        if ((integral && !exact) || (integral == exact && diff < distance)) {
            best = rate;
            exact = integral;
            distance = diff;
            *air = us;
        }
    }
    if (!best)
        return LAP_IO_ESIZE;
    *rate_out = best;
    return 0;
}

/* Bits as signed runs in microseconds, ending on the last "on". 0 when there is none. */
static unsigned bits_edges(const uint8_t *bits, uint32_t nbits, uint32_t bitrate, int32_t *edges, unsigned cap)
{
    unsigned n = 0;
    int64_t from = 0;
    for (uint32_t i = 0; i < nbits;) {
        const bool on = bits[i / 8] >> (7 - i % 8) & 1;
        while (i < nbits && (bits[i / 8] >> (7 - i % 8) & 1) == on) i++;
        const int64_t to = ((int64_t)i * 1000000 + bitrate / 2) / bitrate;
        if (n || on) {
            if (n == cap) return 0;
            edges[n++] = (int32_t)(on ? to - from : from - to);
        }
        from = to;
    }
    return n && edges[n - 1] < 0 ? n - 1 : n;
}

/* The SX1262 follows the frequency of samples 50000 times a second, so a chip
   needs a few of those. Whole samples to a chip, enough of them for the tones. */
static int bits_sx_plan(const lap_bits_config_t *c, uint32_t *rate)
{
    *rate = 0;
    if (c->frequency_hz < 151000000u || c->frequency_hz > 959000000u) return LAP_RX_ERANGE;
    /* On/off by switching the carrier: from edges, not samples. */
    if (c->modulation == LAP_BITS_OOK) return c->bitrate < 100 || c->bitrate > 10000 ? LAP_RX_ERANGE :
        c->nbits > 4096 || (uint64_t)c->nbits * 1000000 / c->bitrate > 10000000 ? LAP_IO_ESIZE : 0;
    if (c->bitrate < 500 || c->bitrate > 12500 || c->deviation_hz < 200 || c->deviation_hz > 50000) return LAP_RX_ERANGE;
    uint32_t each = (4 * c->deviation_hz + c->bitrate - 1) / c->bitrate;
    if (each < 8) each = 8;
    *rate = each * c->bitrate;
    while (*rate < 4800) *rate += c->bitrate;
    const size_t pairs = bits_mod_pairs(*rate, c->bitrate, c->nbits);
    return !pairs || pairs > LR20XX_IQ_MAX_PAIRS || pairs > TX_BYTES / 2 || (uint64_t)pairs * 1000000 / *rate > LR20XX_IQ_LIMIT_US
        ? LAP_IO_ESIZE : 0;
}

static uint32_t bits_hackrf_rate(const lap_bits_config_t *c)
{
    uint32_t rate = c->bitrate * 4;
    if (rate < BITS_HACKRF_RATE) rate = BITS_HACKRF_RATE;
    uint32_t nyquist = 2 * c->deviation_hz + 2 * c->bitrate;
    return rate > nyquist ? rate : nyquist;
}

int lap_tx_bits(int radio, const lap_bits_config_t *cfg, const uint8_t *bits)
{
    int e = grant(LAP_CAP_RADIO_TX);
    if (e)
        return e;
    if (!ptr(cfg, sizeof(*cfg)))
        return LAP_RX_EINVAL;
    lap_bits_config_t c = *cfg;
    if (c.size != sizeof(c) || c.version != 1 || c.repeat > 64 || c.gap_ms > 10000 ||
        c.port > LAP_PORT_RX_ONLY || c.modulation < LAP_BITS_FSK || c.modulation > LAP_BITS_OOK ||
        (c.bt_tenths && c.bt_tenths != 3 && c.bt_tenths != 5 && c.bt_tenths != 7 && c.bt_tenths != 10))
        return LAP_RX_EINVAL;
    if (!c.nbits || c.nbits > LAP_BITS_MAX)
        return LAP_IO_ESIZE;
    unsigned bytes = (c.nbits + 7) / 8;
    if (!ptr(bits, bytes))
        return LAP_RX_EINVAL;
    if (!c.repeat) c.repeat = 1;
    if (c.port == LAP_PORT_RX_ONLY)
        return LAP_IO_ERXPORT;
    lap_radio_modes_t modes;
    if ((e = lap_radio_modes(radio, &modes)) < 0)
        return e;
    if (!(modes.modes & LAP_MODE_TX_BITS))
        return LAP_RX_EUNSUPPORTED;
    lap_radio_info_t info;
    if (ls_lap_radio_snapshot(radio, &info) < 0 || !info.present)
        return LAP_RX_ENODEV;
    if (c.power_dbm < modes.min_power_dbm || c.power_dbm > modes.max_power_dbm)
        return LAP_IO_EPOWER;
    if (!c.frequency_hz || c.frequency_hz > UINT64_C(6000000000) || !c.bitrate || c.bitrate > 2000000 ||
        (c.modulation == LAP_BITS_OOK ? c.deviation_hz != 0 :
         !c.deviation_hz || c.deviation_hz > 0xFFFFFFu))
        return LAP_RX_ERANGE;
    if (info.kind == LAP_RADIO_KIND_HACKRF) {
        uint32_t rate = bits_hackrf_rate(&c);
        if (rate > 20000000)
            return LAP_RX_ERANGE;
        if (bits_mod_pairs(rate, c.bitrate, c.nbits) > TX_BYTES / 2)
            return LAP_IO_ESIZE;
    }
    if (info.kind == LAP_RADIO_KIND_LR2021) {
        unsigned payload = c.modulation == LAP_BITS_OOK ? bytes : (c.nbits - bits_mod_sync_len(c.nbits)) / 8;
        if (payload > 255)
            return LAP_IO_ESIZE;
        if (c.bitrate < (c.modulation == LAP_BITS_OOK ? 600u : 500u) ||
            (c.modulation != LAP_BITS_OOK && (c.deviation_hz < 600 || c.deviation_hz > 500000)) ||
            (ls_lap_radio_b(&info) && c.frequency_hz >= 1000000000u))
            return LAP_RX_ERANGE;
    }
    if (info.kind == LAP_RADIO_KIND_SX1262) {
        uint32_t rate;
        if ((e = bits_sx_plan(&c, &rate)) != 0) return e;
    }
    uint64_t air = ((uint64_t)c.nbits * 1000000 + c.bitrate - 1) / c.bitrate;
    if (bits_primary_ook(&info, &c)) {
        uint32_t rate, us;
        e = bits_lr_ook_plan(&info, &c, &rate, &us);
        if (e) return e;
        air = us;
    }
    if (air * c.repeat > UINT32_MAX)
        return LAP_RX_ERANGE;
    if (ls_lap_rx_physical_busy())
        return LAP_RX_EBUSY;
    lk();
    if (burst_other_locked(radio) || p4_rx.id || atomic_load(&p4_physical_tx) ||
        p4_tx.status.state == LAP_IO_QUEUED ||
        p4_tx.status.state == LAP_IO_RUNNING || !ls_lap_resource_claim(LS_LAP_LEASE_PACKET, true)) {
        ul();
        return LAP_RX_EBUSY;
    }
    int h = handle();
    p4_tx.id = h;
    p4_tx.radio = radio;
    p4_tx.format = TX_BITS_FORMAT;
    p4_tx.bits = c;
    p4_tx.bits_result = (lap_bits_result_t){.size = sizeof(lap_bits_result_t), .version = 1};
    p4_tx.bytes = bytes;
    p4_tx.vga = hackrf_config.vga_db;
    p4_tx.amp = hackrf_config.amp;
    memcpy(p4_tx.data, bits, bytes);
    /* OOK padding must be carrier off. */
    if (c.nbits % 8)
        p4_tx.data[bytes - 1] &= (uint8_t)(0xFFu << (8 - c.nbits % 8));
    p4_tx.name[0] = 0;
    p4_tx.cancel = false;
    p4_tx.status = status_init();
    ul();
    return h;
}

int lap_tx_bits_result(int h, lap_bits_result_t *out)
{
    if (!ptr(out, sizeof(*out)))
        return LAP_RX_EINVAL;
    lk();
    int e = LAP_RX_EINVAL;
    if (valid(h, p4_tx.id) && p4_tx.format == TX_BITS_FORMAT) {
        e = p4_tx.status.state == LAP_IO_DONE ? 0 :
            p4_tx.status.error ? p4_tx.status.error : LAP_RX_EAGAIN;
        if (!e)
            *out = p4_tx.bits_result;
    }
    ul();
    return e;
}

static int bits_start(const ls_lap_io_backend_t *be, int radio, int tx, const lap_bits_config_t *cfg,
                      const uint8_t *bits, unsigned vga, bool amp, lap_bits_result_t *r)
{
    lap_radio_info_t info;
    if (ls_lap_radio_snapshot(radio, &info) < 0 || !info.present)
        return LAP_RX_ENODEV;
    r->airtime_us = (uint32_t)(((uint64_t)cfg->nbits * 1000000 + cfg->bitrate - 1) / cfg->bitrate);
    r->frequency_millihz = cfg->frequency_hz * 1000;
    r->bitrate_millibaud = cfg->bitrate * 1000;
    r->backend = LAP_BITS_BY_IQ;
#if !defined(ESP_PLATFORM) || defined(LS_LAP_HOST_TEST)
    if (info.kind == LAP_RADIO_KIND_SIM) {
        int e = ls_tx_protect(LS_TX_SIM, cfg->power_dbm, false, r->airtime_us, now_us());
        if (e)
            return e;
        r->start_us = now_us();
        ls_lap_tx_air_start(radio, tx, r->start_us);
        ls_lap_burst_sim_bits(radio, tx, cfg, bits, r->start_us);
        return 0;
    }
#endif
    if (info.kind == LAP_RADIO_KIND_HACKRF) {
        bits_mod_t mod = {
            .rate = bits_hackrf_rate(cfg), .bitrate = cfg->bitrate, .deviation = cfg->deviation_hz,
            .modulation = cfg->modulation, .bt_tenths = cfg->bt_tenths, .amplitude = 110,
        };
        size_t pairs = bits_mod_iq(&mod, bits, cfg->nbits, (int8_t *)tx_work, TX_BYTES / 2);
        if (!pairs)
            return LAP_IO_ESIZE;
        r->airtime_us = (uint32_t)(((uint64_t)pairs * 1000000 + mod.rate - 1) / mod.rate);
        lap_packet_config_t c = { .frequency_hz = cfg->frequency_hz, .power_dbm = cfg->power_dbm };
        int e = be->tx(radio, &c, TX_BITS_FORMAT, tx_work, pairs * 2, mod.rate, vga, amp, 0, NULL);
        if (!e) {
            r->start_us = now_us();
            ls_lap_tx_air_start(radio, tx, r->start_us);
        }
        return e;
    }
    const bool sx = info.kind == LAP_RADIO_KIND_SX1262;
    if (sx || bits_primary_ook(&info, cfg)) {
        bits_mod_t mod = {.bitrate = cfg->bitrate, .deviation = cfg->deviation_hz, .modulation = cfg->modulation,
            .bt_tenths = cfg->bt_tenths, .amplitude = sx ? 110 : 48};
        int e = sx ? bits_sx_plan(cfg, &mod.rate) : bits_lr_ook_plan(&info, cfg, &mod.rate, &r->airtime_us);
        if (e) return e;
        if (sx && cfg->modulation == LAP_BITS_OOK) {
            const unsigned edges = bits_edges(bits, cfg->nbits, cfg->bitrate, (int32_t *)tx_work, 4096);
            if (!edges) return LAP_IO_EFORMAT;
            lap_packet_config_t c = { .modulation = LAP_MOD_OOK, .frequency_hz = cfg->frequency_hz,
                .power_dbm = cfg->power_dbm, .port = cfg->port, .bitrate = cfg->bitrate, .bandwidth_hz = 100000 };
            if (ls_lap_tx_cancelled(tx)) return LAP_IO_ECANCELLED;
            e = be->tx(radio, &c, LAP_RECORD_EDGES, tx_work, edges * 4, 0, 0, false, tx, &r->start_us);
            if (!e) ls_lap_tx_air_end(tx, r->start_us + r->airtime_us);
            return e;
        }
        size_t pairs = bits_mod_iq(&mod, bits, sx ? cfg->nbits : (cfg->nbits + 7u) & ~7u, (int8_t *)tx_work, TX_BYTES / 2);
        if (!pairs) return LAP_IO_ESIZE;
        /* Playback restores a valid LoRa configuration after the burst. */
        lap_packet_config_t c = { .modulation = LAP_MOD_LORA, .frequency_hz = cfg->frequency_hz,
            .power_dbm = cfg->power_dbm, .port = cfg->port, .sf = 7, .bandwidth_hz = 125000,
            .coding_rate = 5, .preamble = 8, .sync_word = 0x12 };
        if (ls_lap_tx_cancelled(tx)) return LAP_IO_ECANCELLED;
        e = be->tx(radio, &c, LAP_RECORD_IQ16, tx_work, pairs * 2, mod.rate, 0, false,
                   tx, &r->start_us);
        if (!e) ls_lap_tx_air_end(tx, r->start_us + r->airtime_us);
        return e;
    }
    return be->bits ? be->bits(radio, tx, cfg, bits, r) : LAP_RX_EUNSUPPORTED;
}

static void bits_finish(int id, int e)
{
    lk();
    if (valid(id, p4_tx.id)) {
        p4_tx.status.error = e;
        p4_tx.status.state = e == LAP_IO_ECANCELLED ? LAP_IO_CANCELLED :
                             e < 0 ? LAP_IO_FAILED : LAP_IO_DONE;
        p4_tx.bits_result = p4_w.bits_result;
    }
    ul();
    p4_w.tx_id = 0;
    p4_w.bits_sent = 0;
    p4_w.bits_on_air = false;
    p4_w.tx_tries = 0;
    atomic_store(&p4_physical_tx, false);
}

static bool bits_work(const ls_lap_io_backend_t *be)
{
    lk();
    int id = p4_tx.id, state = p4_tx.status.state, radio = p4_tx.radio;
    bool bits = p4_tx.format == TX_BITS_FORMAT;
    bool cancel = p4_tx.cancel;
    unsigned vga = p4_tx.vga;
    bool amp = p4_tx.amp;
    lap_bits_config_t cfg = p4_tx.bits;
    uint8_t data[LAP_BITS_MAX / 8];
    if (bits && id)
        memcpy(data, p4_tx.data, p4_tx.bytes);
    ul();
    if (!bits)
        return false;
    int active = p4_w.tx_id;
    if (!active && (!id || state != LAP_IO_QUEUED))
        return true;
    if (cancel || (active && active != id)) {
        if (p4_w.bits_on_air || p4_w.tx_tries) {
            be->tx_cancel();
            if (!be->tx_poll())
                return true;
        }
        ls_lap_tx_air_end(active, now_us());
        bits_finish(id, LAP_IO_ECANCELLED);
        return true;
    }
    uint64_t now = now_us();
    if (!active) {
        p4_w.tx_id = id;
        p4_w.bits_result = (lap_bits_result_t){ .size = sizeof(lap_bits_result_t), .version = 1 };
        p4_w.bits_again = now;
        atomic_store(&p4_physical_tx, true);
        lk();
        p4_tx.status.state = LAP_IO_RUNNING;
        ul();
    }
    if (p4_w.bits_on_air) {
        int e = be->tx_poll();
        if (!e)
            return true;
        uint64_t end = p4_w.bits_result.end_us;
        ls_lap_tx_air_end(id, end);
        p4_w.bits_on_air = false;
        if (e < 0 || p4_w.bits_sent == cfg.repeat) {
            bits_finish(id, e < 0 ? e : 0);
            return true;
        }
        p4_w.bits_again = end + (uint64_t)cfg.gap_ms * 1000;
    }
    if (now < p4_w.bits_again)
        return true;
    lap_bits_result_t result = {0};
    int e = bits_start(be, radio, id, &cfg, data, vga, amp, &result);
    if (e == LAP_RX_EAGAIN && ++p4_w.tx_tries < 250)
        return true;
    if (e) {
        if (p4_w.tx_tries) be->tx_cancel();
        ls_lap_tx_air_end(id, now_us());
        bits_finish(id, e == LAP_RX_EAGAIN ? LAP_RX_EBUSY : e);
        return true;
    }
    lap_bits_result_t *r = &p4_w.bits_result;
    if (!p4_w.bits_sent)
        r->start_us = result.start_us;
    ++p4_w.bits_sent;
    p4_w.tx_tries = 0;
    r->backend = result.backend;
    r->frequency_millihz = result.frequency_millihz;
    r->bitrate_millibaud = result.bitrate_millibaud;
    r->lead_bits = result.lead_bits;
    r->airtime_us += result.airtime_us;
    r->end_us = result.start_us + result.airtime_us;
    p4_w.bits_on_air = true;
    return true;
}
