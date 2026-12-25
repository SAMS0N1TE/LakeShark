/* LR2021 bench test for the owner's printer. An acquisition without a central
 * address only reports the printer's connection request. A second acquisition
 * must match both endpoints before it can measure data events. */
static uint16_t ble_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

typedef struct {
    uint32_t aa, crc, interval_us;
    uint16_t offset;
    uint8_t used[37], count, hop, window;
    bool csa2;
} printer_link_t;

static bool printer_link_params(const uint8_t *p, bool csa2, printer_link_t *link)
{
    const unsigned interval = ble_le16(p + 10);
    link->aa = (uint32_t)ble_le16(p) | (uint32_t)ble_le16(p + 2) << 16;
    link->crc = ble_le16(p + 4) | (uint32_t)p[6] << 16;
    link->window = p[7];
    link->offset = ble_le16(p + 8);
    link->interval_us = interval * 1250u;
    link->hop = p[21] & 31;
    link->csa2 = csa2;
    link->count = 0;
    for (unsigned i = 0; i < 37; i++)
        if (p[16 + i/8] & (1u << (i % 8))) link->used[link->count++] = i;
    return interval >= 6 && interval <= 3200 && link->window && link->window <= 8 &&
           link->offset <= interval && link->hop >= 5 && link->hop <= 16 && link->count >= 2;
}

static unsigned printer_channel(const printer_link_t *link, unsigned event)
{
    unsigned ch, index;
    if (link->csa2) {
        const uint16_t id = (uint16_t)(link->aa ^ (link->aa >> 16));
        uint16_t p = (uint16_t)event ^ id;
        for (unsigned i = 0; i < 3; i++) {
            p = ((p & 0x5555u) << 1) | ((p >> 1) & 0x5555u);
            p = ((p & 0x3333u) << 2) | ((p >> 2) & 0x3333u);
            p = ((p & 0x0F0Fu) << 4) | ((p >> 4) & 0x0F0Fu);
            p = (uint16_t)(17u * p + id);
        }
        p ^= id;
        ch = p % 37;
        index = ((uint32_t)link->count * p) >> 16;
    } else {
        ch = ((event + 1) * link->hop) % 37;
        index = ch % link->count;
    }
    for (unsigned i = 0; i < link->count; i++)
        if (link->used[i] == ch) return ch;
    return link->used[index];
}

/* This diagnostic holds the experiment lock for its bounded session. Leave
 * ownership and restoration to exp_begin/end, including on partial retune. */
static esp_err_t printer_retune_locked(const printer_link_t *link, unsigned ch)
{
    unsigned seed = 0x40u | ch, whit = 0;
    for (unsigned i = 0; i < 7; i++) whit |= ((seed >> i) & 1u) << (6 - i);
    const uint32_t hz = (2404u + 2u * ch + (ch >= 11 ? 2u : 0u)) * 1000000u;
    const uint8_t args[] = {1, whit, link->crc >> 16, link->crc >> 8, link->crc,
                            link->aa >> 24, link->aa >> 16, link->aa >> 8, link->aa};
    esp_err_t e = lr20xx_set_standby(true);
    if (e == ESP_OK) e = lr20xx_set_rf_frequency(hz);
    if (e == ESP_OK) e = step_ok(lr20xx_write(LR20XX_OP_SET_BLE_CHANNEL, args, sizeof args), "BLE data channel");
    if (e == ESP_OK) e = lr20xx_clear_rx_fifo();
    if (e == ESP_OK) e = lr20xx_clear_irq(LR20XX_IRQ_ALL);
    if (e == ESP_OK) e = lr20xx_set_rx(0xFFFFFFu);
    return e;
}

/* Continuous RX: an ADV_IND and its CONNECT_IND can share one FIFO. Taking
 * the receiver through standby after the advert loses the 150 us turnaround.
 * Use the BLE header to delimit frames and drop a batch on a radio error. */
static int printer_batch_locked(uint8_t *frames, size_t cap)
{
    lr20xx_status_t st;
    if (lr20xx_get_status(&st) != ESP_OK || !lr20xx_stat_plausible(st.stat) ||
        s_exp_reset || take_reset(st.stat)) return -1;
    if (!(st.irq & LR20XX_IRQ_RX_DONE)) return 0;
    if (lr20xx_clear_irq(st.irq) != ESP_OK) return -1;
    uint16_t n = 0;
    if (lr20xx_get_rx_fifo_level(&n) != ESP_OK) return -1;
    if ((st.irq & (LR20XX_IRQ_CRC_ERROR | LR20XX_IRQ_LEN_ERROR)) || n >= 256 || n > cap)
        return lr20xx_clear_rx_fifo() == ESP_OK ? 0 : -1;
    if (!n) return 0;
    return lr20xx_read_rx_fifo(frames, n) == ESP_OK ? n : -1;
}

static int printer_att(const uint8_t *p, unsigned len, unsigned event, unsigned ch)
{
    /* Report complete, recognizable discovery operations in the bench app.
     * Ignore application values, continuations and non-ATT channels. */
    if ((p[0] & 3) != 2 || len < 5 || ble_le16(p + 4) != 4 || ble_le16(p + 2) != len - 4) return 0;
    const uint8_t *a = p + 6;
    const unsigned n = len - 4;
    if ((a[0] == 2 || a[0] == 3) && n == 3)
        printf("lrbleconn: event=%u ch=%u ATT MTU %s %u\n", event, ch, a[0] == 2 ? "request" : "response", ble_le16(a + 1));
    else if ((a[0] == 8 || a[0] == 0x10) && n == 7)
        printf("lrbleconn: event=%u ch=%u ATT op=%02X range=%04X..%04X type=%04X\n", event, ch, a[0], ble_le16(a + 1), ble_le16(a + 3), ble_le16(a + 5));
    else if (a[0] == 0x04 && n == 5)
        printf("lrbleconn: event=%u ch=%u ATT find-information range=%04X..%04X\n", event, ch, ble_le16(a + 1), ble_le16(a + 3));
    else if (a[0] == 0x09 && n >= 4 && a[1] >= 3 && (n - 2) % a[1] == 0)
        printf("lrbleconn: event=%u ch=%u ATT read-by-type response entries=%u first_handle=%04X\n", event, ch, (n-2)/a[1], ble_le16(a+2));
    else if (a[0] == 0x11 && n >= 8 && a[1] == 6 && (n - 2) % 6 == 0)
        printf("lrbleconn: event=%u ch=%u ATT groups=%u first=%04X..%04X uuid=%04X\n", event, ch, (n - 2) / 6, ble_le16(a + 2), ble_le16(a + 4), ble_le16(a + 6));
    else return 0;
    return 1;
}

static esp_err_t printer_events_locked(const printer_link_t *link, int64_t observed, uint8_t *frames)
{
    /* The polling timestamp is an upper bound on the end of CONNECT_IND.
     * Tune early and stay on the first channel throughout the transmit window.
     * The first received packet tightens the anchor for later events. */
    int64_t anchor = observed + (link->offset + 1u) * 1250;
    const int64_t end = observed + 5000000;
    unsigned packets = 0, events = 0, att = 0, worst_tune = 0;
    unsigned tuned = 0, empty = 0, control = 0, starts = 0;
    int last_control = -1;
    int change_event = -1;
    const char *reason = "duration";
    bool aligned = false, stop = false;
    esp_err_t err = ESP_OK;
    for (unsigned k = 0; !stop && esp_timer_get_time() < end; k++) {
        if ((int)k == change_event) { reason = "link-parameter instant"; break; }
        unsigned ch = printer_channel(link, k);
        tuned++;
        int64_t t = esp_timer_get_time();
        err = printer_retune_locked(link, ch);
        unsigned elapsed = (unsigned)(esp_timer_get_time() - t);
        if (elapsed > worst_tune) worst_tune = elapsed;
        if (err != ESP_OK) break;
        int64_t next = anchor + link->interval_us;
        bool seen = false;
        while (!stop && esp_timer_get_time() < next - 2200 && esp_timer_get_time() < end) {
            int n = printer_batch_locked(frames, 256);
            if (n < 0) { err = ESP_FAIL; reason = "radio poll"; stop = true; break; }
            for (int i = 0; i + 2 <= n; ) {
                const uint8_t *p = frames + i;
                unsigned len = p[1];
                if (i + 2 + (int)len > n) break;
                i += 2 + len;
                if (!(p[0] & 3) || (p[0] & 0xe0)) continue;
                if (!aligned) {
                    anchor = esp_timer_get_time() - (int64_t)(10u + len) * 8;
                    next = anchor + link->interval_us;
                    aligned = true;
                }
                if (!seen) { events++; seen = true; }
                packets++;
                const unsigned llid = p[0] & 3;
                if (!len) empty++;
                if (llid == 2) starts++;
                if (llid == 3 && len) {
                    control++;
                    last_control = p[2];
                    /* Timing/map/PHY changes take effect at a future event.
                     * Observe the original configuration up to that instant. */
                    if (p[2] == 0 && len == 12) change_event = ble_le16(p + 12);
                    if (p[2] == 1 && len == 8) change_event = ble_le16(p + 8);
                    if (p[2] == 0x18 && len == 5) change_event = ble_le16(p + 5);
                    if (p[2] == 2 || (p[2] >= 3 && p[2] <= 6)) {
                        reason = p[2] == 2 ? "terminate" : "encryption setup";
                        stop = true;
                        break;
                    }
                }
                att += printer_att(p, len, k, ch);
            }
            vTaskDelay(1);
        }
        anchor = next;
    }
    printf("lrbleconn: data events=%u packets=%u discovery=%u max_retune_us=%u result=%s\n",
           events, packets, att, worst_tune, esp_err_to_name(err));
    printf("lrbleconn: tuned=%u empty=%u control=%u l2cap_starts=%u last_control=%d end=%s\n",
           tuned, empty, control, starts, last_control, reason);
    return err;
}

LR_CMD lrbleconn_command(int argc, char **argv)
{
    static const uint8_t printer[] = {0x62,0x10,0x00,0x41,0x6e,0xe0};
    uint32_t ch = 37, secs = 30;
    unsigned mac[6];
    int consumed = 0;
    bool follow = argc == 5;
    if (argc > 5 || (argc > 2 && (!probe_number(argv[2], 39, &ch) || ch < 37)) ||
        (argc > 3 && (!probe_number(argv[3], 90, &secs) || !secs)) ||
        (follow && (sscanf(argv[4], "%2x:%2x:%2x:%2x:%2x:%2x%n", &mac[5], &mac[4], &mac[3],
                          &mac[2], &mac[1], &mac[0], &consumed) != 6 || consumed != 17 || argv[4][17]))) {
        puts("usage: lora lrbleconn [37|38|39 [seconds [bench-central-address]]]");
        return 1;
    }
    uint8_t *frames = malloc(256);
    if (!frames) return 1;
    if (!ls_lora_hw_lock_wait()) { free(frames); return lr_busy(); }
    esp_err_t err = lr20xx_exp_begin(LR20XX_ENGINE_BLE, 0, ch, 0);
    if (err != ESP_OK) { ls_lora_hw_unlock(); free(frames); printf("lrbleconn: start %s\n", esp_err_to_name(err)); return 1; }
    printf("lrbleconn: armed printer ch=%lu\n", (unsigned long)ch);
    int64_t end = esp_timer_get_time() + secs * 1000000LL;
    unsigned adverts = 0;
    bool matched = false, adv_csa2 = false, have_adv = false;
    while (!matched && esp_timer_get_time() < end) {
        int n = printer_batch_locked(frames, 256);
        const int64_t observed = esp_timer_get_time();
        if (n < 0) { err = ESP_FAIL; break; }
        for (int i = 0; i + 2 <= n; ) {
            const uint8_t *p = frames + i;
            unsigned type = p[0] & 15, len = p[1];
            if (i + 2 + (int)len > n) break;
            i += 2 + len;
            if (type == 0 && len >= 6 && !memcmp(p + 2, printer, 6)) {
                have_adv = true; adv_csa2 = (p[0] & 0x20) != 0; adverts++;
            }
            if (type != 5 || len != 34 || memcmp(p + 8, printer, 6)) continue;
            if (follow) {
                bool same = true;
                for (unsigned j = 0; j < 6; j++) if (mac[j] != p[2 + j]) same = false;
                if (!same) continue;
            }
            printer_link_t link;
            if (!printer_link_params(p + 14, adv_csa2 && (p[0] & 0x20), &link)) continue;
            matched = true;
            printf("lrbleconn: printer CONNECT_IND central=%02X:%02X:%02X:%02X:%02X:%02X interval_us=%lu channels=%u csa=%s\n",
                   p[7],p[6],p[5],p[4],p[3],p[2],(unsigned long)link.interval_us,link.count,
                   (p[0] & 0x20) && !have_adv ? "unknown" : link.csa2 ? "2" : "1");
            if (follow && (!(p[0] & 0x20) || have_adv)) err = printer_events_locked(&link, observed, frames);
            break;
        }
        vTaskDelay(1);
    }
    const esp_err_t restored = lr20xx_exp_end();
    ls_lora_hw_unlock();
    free(frames);
    printf("lrbleconn: printer_adverts=%u connect=%u result=%s restore=%s\n", adverts, matched, esp_err_to_name(err), esp_err_to_name(restored));
    return err != ESP_OK || restored != ESP_OK || !matched;
}
