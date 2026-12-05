/* LR2021 packet transport for raw symbols. */
static struct {
    bool active, secondary, a_setup, antenna;
    uint64_t deadline;
#if CONFIG_LS_LRB
    lr2021_iq_rx saved;
#endif
} bits_hw;

static int bits_write(bool secondary, uint16_t op, const uint8_t *data, unsigned bytes)
{
#if CONFIG_LS_LRB
    if (secondary) {
        const lr2021_iq_hal *h = lrb_hal();
        return h->write(h->context, op, data, bytes) ? LAP_RX_EIO : 0;
    }
#else
    (void)secondary;
#endif
    esp_err_t e = lr20xx_write(op, data, bytes);
    if (e == ESP_OK) e = lr20xx_check_last_ok();
    return map(e);
}

static void bits_hw_close(void)
{
#if CONFIG_LS_LRB
    if (bits_hw.secondary) {
        if (bits_hw.active)
            lrb_heat_key(1, false);
        (void)lrb_hal()->standby(lrb_hal()->context);
        (void)lrb_configure(&bits_hw.saved);
        lrb_unlock();
    } else
#endif
    {
        if (bits_hw.a_setup)
            (void)lr20xx_set_standby(false);
        if (bits_hw.antenna)
            ls_board_hw_antenna_tx_end();
        close_rx();
    }
    memset(&bits_hw, 0, sizeof(bits_hw));
}

static int bits_hw_poll(void)
{
    uint32_t irq = 0;
    int e = 0;
#if CONFIG_LS_LRB
    if (bits_hw.secondary)
        e = lrb_raw_irq(&irq) ? LAP_RX_EIO : 0;
    else
#endif
    {
        lr20xx_status_t status;
        e = map(lr20xx_get_status(&status));
        if (!e) irq = status.irq;
    }
    if (!e && !(irq & (LR20XX_IRQ_TX_DONE | LR20XX_IRQ_TIMEOUT)) &&
        esp_timer_get_time() < bits_hw.deadline)
        return 0;
    bits_hw_close();
    return e ? e : irq & LR20XX_IRQ_TX_DONE ? 1 : LAP_RX_EIO;
}

static int bits_hw_radio(bool secondary, uint32_t hz, uint32_t prog,
                         const lap_bits_config_t *c)
{
    int e;
#if CONFIG_LS_LRB
    if (secondary) {
        if (!lrb_ready() || !lrb_try_lock())
            return LAP_RX_EBUSY;
        bits_hw.secondary = true;
        bits_hw.saved = lrb_dev()->rx;
        const uint8_t rf[] = { prog >> 24, prog >> 16, prog >> 8, prog };
        const uint8_t sel = 0, standby = 1;
        const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(c->power_dbm);
        const uint8_t pa_config[] = { 0, (pa.duty << 4) | pa.slices, 0x10 };
        const uint8_t txp[] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
        e = lrb_hal()->standby(lrb_hal()->context) ? LAP_RX_EIO : 0;
        if (!e) e = bits_write(true, LR20XX_OP_SET_RF_FREQUENCY, rf, sizeof(rf));
        if (!e) e = bits_write(true, 0x020F, &sel, 1);
        if (!e) e = bits_write(true, LR20XX_OP_SET_PA_CONFIG, pa_config, sizeof(pa_config));
        if (!e) e = bits_write(true, LR20XX_OP_SET_TX_PARAMS, txp, sizeof(txp));
        if (!e) e = bits_write(true, 0x0206, &standby, 1);
        if (e) bits_hw_close();
        return e;
    }
#else
    (void)secondary;
    (void)prog;
#endif
    e = lease();
    if (e)
        return e;
    /* OOK asks for no deviation; the carrier setup still runs as FSK and
       needs a filter wide enough for the deviation it is really given */
    const uint32_t dev = c->deviation_hz ? c->deviation_hz : 1000;
    const ls_fsk_cfg_t f = {
        .freq_hz = hz, .bitrate = c->bitrate,
        .deviation_hz = dev,
        .bandwidth_hz = ls_lora_fsk_bw_snap(c->bitrate + 2 * dev),
        .sync_word = UINT32_C(0xAA000000), .sync_bits = 8,
        .payload_bytes = 1, .preamble_bits = 8, .power_dbm = c->power_dbm,
    };
    e = map(ls_lora_fsk_begin(&f));
    if (!e) {
        hw.opened = true;
        hw.mod = LAP_MOD_FSK;
        bits_hw.a_setup = true;
        e = map(lr20xx_set_standby(false));
    }
    if (e) bits_hw_close();
    return e;
}

static int bits_hw_start(int radio, int tx, const lap_bits_config_t *c,
                         const uint8_t *bits, lap_bits_result_t *r)
{
    lap_radio_info_t info;
    if (ls_lap_radio_snapshot(radio, &info) < 0 || !info.present)
        return LAP_RX_ENODEV;
    if (info.kind != LAP_RADIO_KIND_LR2021)
        return LAP_RX_EUNSUPPORTED;
    const bool secondary = ls_lap_radio_b(&info);
    if (c->frequency_hz < info.min_hz || c->frequency_hz > UINT32_MAX)
        return LAP_RX_ERANGE;
    int32_t correction = settings_get_lr_fcorr_ppb();
    uint32_t hz = (uint32_t)ls_lap_lr_tx_hz(c->frequency_hz, correction);
    lr20xx_tx_grid_t grid;
    lr20xx_tx_grid_for(hz, correction, &grid);
    int e = bits_hw_radio(secondary, hz, grid.tx_prog_hz, c);
    if (e)
        return e;

    const bool ook = c->modulation == LAP_BITS_OOK;
    const uint8_t type = ook ? LR20XX_PKT_TYPE_OOK : LR20XX_PKT_TYPE_GFSK;
    const uint8_t bw = lr20xx_fsk_rx_bw(c->bitrate + 2 * c->deviation_hz).index;
    const uint8_t bt = c->bt_tenths ? c->bt_tenths : 5;
    uint8_t shape = c->modulation != LAP_BITS_GFSK ? 0 :
                    bt == 3 ? 4 : bt == 5 ? 5 : bt == 7 ? 6 : 7;
    const uint32_t rate = c->bitrate, dev = c->deviation_hz;
    uint8_t mod[] = { rate >> 24, rate >> 16, rate >> 8, rate, shape, bw,
                       dev >> 16, dev >> 8, dev };
    uint8_t payload[255], sync[9] = {0};
    uint32_t prefix = 0, symbols = c->nbits;
    uint8_t sync_len = bits_mod_sync_len(c->nbits);
    unsigned bytes = ook ? (c->nbits + 7) / 8 :
                     bits_mod_split(bits, c->nbits, sync_len, &prefix, payload);
    if (ook) {
        memcpy(payload, bits, bytes);
        symbols = bytes * 8;
    } else {
        bits_mod_lr_sync(prefix, sync_len, sync);
    }
    e = bits_write(secondary, LR20XX_OP_SET_PACKET_TYPE, &type, 1);
    if (!e) e = bits_write(secondary, ook ? LR20XX_OP_SET_OOK_MOD : LR20XX_OP_SET_GFSK_MOD,
                           mod, ook ? 7 : 9);
    /* The driver runs the workaround after every modulation change (on LDO
       it sends the RF frequency again); the packet type switch above drops it. */
    if (!e && !secondary)
        e = map(lr20xx_dcdc_workaround_set());
    if (!e && ook) {
        const uint8_t packet[] = { 0, 0, 0, bytes >> 8, bytes, 0 };
        const uint8_t no_sync[] = { 0, 0, 0, 0, 0x80 };
        e = bits_write(secondary, LR20XX_OP_SET_OOK_PKT, packet, sizeof(packet));
        if (!e) e = bits_write(secondary, LR20XX_OP_SET_OOK_SYNC, no_sync, sizeof(no_sync));
    } else if (!e) {
        uint8_t packet[] = { 0, 0, 0, 0, bytes >> 8, bytes, 0 };
        e = bits_write(secondary, LR20XX_OP_SET_GFSK_PKT, packet, sizeof(packet));
        if (e) {
            packet[1] = 8;
            e = bits_write(secondary, LR20XX_OP_SET_GFSK_PKT, packet, sizeof(packet));
            if (!e) r->lead_bits = 8;
        }
        if (!e) e = bits_write(secondary, LR20XX_OP_SET_GFSK_SYNC, sync, sizeof(sync));
    }
    /* The PA goes in after the packet type, as every other sender in the
       driver does: the carrier setup programmed it for GFSK, and an OOK send
       without it came back TX_DONE with nothing on the air (RTL, 12-05). */
    if (!e && !secondary)
        e = map(lr20xx_set_pa_lf(c->power_dbm));
    const uint8_t all[] = { 0xff, 0xff, 0xff, 0xff };
    if (!e) e = bits_write(secondary, 0x0116, all, sizeof(all));
    if (!e) e = bits_write(secondary, LR20XX_OP_CLEAR_TX_FIFO, NULL, 0);
    if (!e && bytes) {
#if CONFIG_LS_LRB
        if (secondary)
            e = lrb_raw_fifo_write(payload, bytes) ? LAP_RX_EIO : 0;
        else
#endif
            e = map(lr20xx_write_tx_fifo(payload, bytes));
    }
    r->backend = LAP_BITS_BY_PACKET;
    r->frequency_millihz = llround(grid.nearest_hz * 1000.0);
    r->airtime_us = ((uint64_t)(r->lead_bits + symbols) * 1000000 + rate - 1) / rate;
    if (!e && !secondary) {
        e = map(ls_board_hw_antenna_tx_begin());
        bits_hw.antenna = !e;
    }
    if (!e)
        e = ls_tx_protect(secondary ? LS_TX_LRB : LS_TX_SOCKET, c->power_dbm, false,
                          r->airtime_us, esp_timer_get_time());
    if (!e) {
        r->start_us = esp_timer_get_time();
        ls_lap_tx_air_start(radio, tx, r->start_us);
#if CONFIG_LS_LRB
        if (secondary) {
            const uint8_t tx0[] = { 0, 0, 0 };
            e = lrb_raw_cmd(LR20XX_OP_SET_TX, tx0, sizeof(tx0)) ? LAP_RX_EIO : 0;
            if (!e) lrb_heat_key(1, true);
        } else
#endif
            e = map(lr20xx_set_tx());
    }
    if (e) {
        bits_hw_close();
        return e;
    }
    bits_hw.active = true;
    bits_hw.deadline = r->start_us + r->airtime_us + 200000;
    return 0;
}
