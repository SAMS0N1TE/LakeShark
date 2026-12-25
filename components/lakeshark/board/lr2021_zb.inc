/* The radio lock protects the receive history and all session transitions. */
#include "ls_ieee802154.h"
#include "ls_154_pcap.h"
#include "ls_sdcard.h"
#include "freertos/queue.h"
#include <fcntl.h>
#include <sys/time.h>
#include <unistd.h>

#define ZB_SLOTS 32
static EXT_RAM_BSS_ATTR lr20xx_zb_frame_t zb_ring[ZB_SLOTS];
static struct {
    TaskHandle_t receiver, writer;
    QueueHandle_t queue;
    uint64_t total, next;
    uint32_t errors, split, overwritten, sd_drops, generation;
    uint32_t channel_count;
    int16_t peak;
    bool scan, record;
} zb;

/* The writer owns the file. A queued frame survives a stop or another start. */
typedef struct {
    uint32_t generation;
    uint64_t wall_us;
    lr20xx_zb_frame_t frame;
} zb_record_t;
static EXT_RAM_BSS_ATTR uint8_t zb_queue_bytes[ZB_SLOTS * sizeof(zb_record_t)];
static StaticQueue_t zb_queue_control;
static atomic_uint zb_recording, zb_failed;

static FILE *zb_pcap_open(void)
{
    static uint32_t number;
    char path[64];
    int fd;
    do {
        snprintf(path, sizeof path, LS_SDCARD_MOUNT "/zb%06lu.pcap", (unsigned long)++number);
        fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0666);
    } while (fd < 0 && errno == EEXIST);
    if (fd < 0) return NULL;
    FILE *file = fdopen(fd, "wb");
    if (!file) { close(fd); return NULL; }
    if (!ls_154_pcap_header(file)) {
        fclose(file);
        return NULL;
    }
    ESP_LOGI(TAG, "802.15.4 capture %s", path);
    return file;
}

static void zb_writer(void *arg)
{
    FILE *file = NULL;
    uint32_t session = 0;
    for (;;) {
        zb_record_t r;
        bool got = xQueueReceive(zb.queue, &r, file ? pdMS_TO_TICKS(100) : portMAX_DELAY) == pdTRUE;
        /* Stop can arrive between a queue timeout and this check. Drain the tail first. */
        bool ended = !got && session != atomic_load(&zb_recording) && !uxQueueMessagesWaiting(zb.queue);
        if (file && (ended || (got && session != r.generation))) {
            if (fclose(file)) atomic_store(&zb_failed, session);
            file = NULL;
        }
        if (got && session != r.generation) {
            session = r.generation;
            file = zb_pcap_open();
            if (!file) atomic_store(&zb_failed, session);
        }
        if (file && (got ? !ls_154_pcap_append(file, r.wall_us, r.frame.psdu, r.frame.length,
                                              r.frame.channel, r.frame.rssi_half_dbm, r.frame.lqi_quarter_db)
                         : fflush(file) != 0)) {
            fclose(file);
            file = NULL;
            atomic_store(&zb_failed, session);
        }
    }
}

static bool zb_active(void) { return s_exp_active && s_exp_engine == LR20XX_ENGINE_ZB; }

/* One received frame into the ring and, when a card records, to its writer. */
static void zb_take(const uint8_t *psdu, uint8_t length, const lr20xx_engine_packet_t *meta, int64_t us)
{
    zb_record_t r = {.generation = zb.generation};
    lr20xx_zb_frame_t *f = &r.frame;
    memcpy(f->psdu, psdu, length);
    f->timestamp_us = us;
    f->channel = s_exp_channel;
    f->length = length;
    if (meta) {
        f->rssi_half_dbm = (int16_t)(meta->rssi_dbm * 2);
        f->lqi_quarter_db = (uint8_t)(meta->snr_db * 4);
    }
    f->fcs_ok = ls_154_fcs_ok(f->psdu, length);
    if (zb.total - zb.next == ZB_SLOTS) { zb.next++; zb.overwritten++; }
    zb_ring[zb.total++ % ZB_SLOTS] = *f;
    if (meta && (!zb.peak || f->rssi_half_dbm > zb.peak)) zb.peak = f->rssi_half_dbm;
    zb.channel_count++;
    if (zb.record && atomic_load(&zb_failed) != r.generation) {
        struct timeval now;
        gettimeofday(&now, NULL);
        r.wall_us = (int64_t)now.tv_sec * 1000000 + now.tv_usec - (esp_timer_get_time() - us);
        if (!xQueueSend(zb.queue, &r, 0)) zb.sd_drops++;
    }
}

/* What the FIFO held, with the start of a frame still arriving kept for the
   next read. Under the radio lock. */
#define ZB_FIFO 256
static EXT_RAM_BSS_ATTR uint8_t zb_fifo[ZB_FIFO];

static void zb_unpack(size_t n, const lr20xx_engine_packet_t *meta, int64_t us)
{
    uint8_t len[8];
    size_t at, rest;
    unsigned count = ls_154_split(zb_fifo, n, meta->length, len, 8, &at, &rest);
    if (at || !count) zb.errors++;
    if (count > 1 || rest) zb.split++;
    for (unsigned i = 0; i < count; i++) {
        /* The level and LQI are the newest frame's, the last one split off. */
        zb_take(zb_fifo + at, len[i], i + 1 == count && len[i] == meta->length ? meta : NULL, us);
        at += len[i];
    }
    zb_kept = rest < 127 ? rest : 0;
    if (zb_kept) memmove(zb_fifo, zb_fifo + at, zb_kept);
}

static void zb_receive(void *arg)
{
    for (;;) {
        ls_lora_hw_lock();
        bool active = zb_active();
        if (active) {
            lr20xx_engine_packet_t meta;
            int64_t us = 0;
            int n = exp_poll_locked(zb_fifo + zb_kept, sizeof zb_fifo - zb_kept, &meta, &us);
            if (n > 0) zb_unpack(zb_kept + (size_t)n, &meta, us);
            else if (n < 0) { zb.errors++; zb_kept = 0; }
        }
        ls_lora_hw_unlock();
        ulTaskNotifyTake(pdTRUE, active ? 1 : portMAX_DELAY);
    }
}

static esp_err_t zb_start_locked(unsigned channel, bool record)
{
    if (channel < 11 || channel > 26) return ESP_ERR_INVALID_ARG;
    if (zb.scan) return ESP_ERR_INVALID_STATE;
    esp_err_t err = exp_begin_locked(LR20XX_ENGINE_ZB, 0, channel, 0);
    if (err != ESP_OK) return err;
    if (!zb.receiver && xTaskCreateWithCaps(zb_receive, "zb_rx", 4096, NULL, 6, &zb.receiver,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        (void)exp_end_locked();
        return ESP_ERR_NO_MEM;
    }
    zb.record = record && ls_sdcard_mounted();
    if (zb.record && !zb.writer) {
        if (!zb.queue) zb.queue = xQueueCreateStatic(ZB_SLOTS, sizeof(zb_record_t),
                                                     zb_queue_bytes, &zb_queue_control);
        if (!zb.queue || xTaskCreateWithCaps(zb_writer, "zb_sd", 4096, NULL, 2, &zb.writer,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            (void)exp_end_locked();
            return ESP_ERR_NO_MEM;
        }
    }
    zb.total = zb.next = 0;
    zb.errors = zb.split = zb.overwritten = zb.sd_drops = zb.channel_count = 0;
    zb.peak = 0;
    if (++zb.generation == 0) ++zb.generation;
    atomic_store(&zb_recording, zb.record ? zb.generation : 0);
    xTaskNotifyGive(zb.receiver);
    return ESP_OK;
}

esp_err_t lr20xx_zb_start(unsigned channel)
{ LOCKED_RET(esp_err_t, zb_start_locked(channel, true)); }

esp_err_t lr20xx_zb_listen(unsigned channel)
{ LOCKED_RET(esp_err_t, zb_start_locked(channel, false)); }

static esp_err_t zb_stop_locked(void)
{
    if (!zb_active()) return ESP_ERR_INVALID_STATE;
    atomic_store(&zb_recording, 0);
    return exp_end_locked();
}

esp_err_t lr20xx_zb_stop(void)
{ LOCKED_RET(esp_err_t, zb.scan ? ESP_ERR_INVALID_STATE : zb_stop_locked()); }

static esp_err_t zb_hop_locked(unsigned channel)
{
    if (channel < 11 || channel > 26) return ESP_ERR_INVALID_ARG;
    if (!zb_active()) return ESP_ERR_INVALID_STATE;
    s_exp_channel = channel;
    esp_err_t err = exp_program();
    if (err != ESP_OK) (void)zb_stop_locked();
    zb.channel_count = 0;
    zb.peak = 0;
    return err;
}

esp_err_t lr20xx_zb_hop(unsigned channel)
{ LOCKED_RET(esp_err_t, zb.scan ? ESP_ERR_INVALID_STATE : zb_hop_locked(channel)); }

bool lr20xx_zb_read(lr20xx_zb_frame_t *out)
{
    if (!ls_lora_hw_lock_wait()) return false;
    bool got = out && zb.next < zb.total;
    if (got) *out = zb_ring[zb.next++ % ZB_SLOTS];
    ls_lora_hw_unlock();
    return got;
}

static void zb_print_frame(const lr20xx_zb_frame_t *f)
{
    ls_154_header_t h;
    printf("ch=%u rssi=", f->channel);
    if (f->rssi_half_dbm) printf("%.1f", f->rssi_half_dbm * 0.5); else putchar('-');
    printf(" len=%u ", f->length);
    if (ls_154_parse(f->psdu, f->length, &h)) {
        static const char *const types[] = {"beacon", "data", "ack", "cmd"};
        printf("type=%s seq=", types[h.type]);
        if (h.has_seq) printf("%u", h.seq); else putchar('-');
        printf(" pan=");
        if (h.dst.has_pan) printf("%04X", h.dst.pan);
        else if (h.src.has_pan) printf("%04X", h.src.pan);
        else putchar('-');
        if (h.src.has_pan && h.dst.has_pan && h.src.pan != h.dst.pan) printf(" src_pan=%04X", h.src.pan);
        putchar(' ');
        if (h.src.addr_len) printf("%0*llX", 2*h.src.addr_len, (unsigned long long)h.src.addr);
        else putchar('-');
        printf("->");
        if (h.dst.addr_len) printf("%0*llX", 2*h.dst.addr_len, (unsigned long long)h.dst.addr);
        else putchar('-');
        if (h.has_nwk) printf(" nwk=%u %04X->%04X radius=%u seq=%u", h.nwk_type, h.nwk_src,
                              h.nwk_dst, h.radius, h.nwk_seq);
        if (h.has_aux) printf(" key=%u.%u count=%lu", h.aux_key_id, h.aux_key_seq, (unsigned long)h.aux_counter);
        if (h.has_aux_src) printf(" by=%016llX", (unsigned long long)h.aux_src);
        if (h.has_cmd) printf(" cmd=%u", h.cmd);
        if (h.has_epid) printf(" epid=%016llX", (unsigned long long)h.epid);
        if (h.has_beacon) printf(" join=%s", h.permit_join ? "open" : "closed");
    } else printf("type=? seq=- pan=- -->-");
    printf(" fcs=%s\n", f->fcs_ok ? "ok" : "bad");
}

static void zb_status(void)
{
    if (!ls_lora_hw_lock_wait()) { (void)lr_busy(); return; }
    uint64_t end = zb.total;
    unsigned generation = zb.generation, channel = s_exp_channel;
    bool active = zb_active(), record = zb.record;
    unsigned lost = zb.overwritten, errors = zb.errors, split = zb.split, sd_drops = zb.sd_drops;
    ls_lora_hw_unlock();
    printf("zb %s ch=%u frames=%llu overwritten=%u errors=%u split=%u sd_drops=%u pcap=%s\n",
           active ? "running" : "stopped", active ? channel : 0, (unsigned long long)end,
           lost, errors, split, sd_drops, !record ? "off" :
           atomic_load(&zb_failed) == generation ? "write error" : "enabled");
    for (uint64_t i = end > 8 ? end - 8 : 0; i < end; i++) {
        lr20xx_zb_frame_t f;
        ls_lora_hw_lock();
        bool valid = generation == zb.generation && zb.total - i <= ZB_SLOTS;
        if (valid) f = zb_ring[i % ZB_SLOTS];
        ls_lora_hw_unlock();
        if (valid) zb_print_frame(&f);
    }
}

static esp_err_t zb_scan(unsigned ms)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = zb_start_locked(11, true);
    if (err == ESP_OK) zb.scan = true;
    ls_lora_hw_unlock();
    if (err != ESP_OK) return err;
    for (unsigned ch = 11; ch <= 26; ch++) {
        if (ch > 11) {
            ls_lora_hw_lock();
            err = zb_hop_locked(ch);
            ls_lora_hw_unlock();
            if (err != ESP_OK) break;
        }
        vTaskDelay(pdMS_TO_TICKS(ms));
        ls_lora_hw_lock();
        unsigned count = zb.channel_count;
        int peak = zb.peak;
        if (!zb_active()) err = ESP_ERR_INVALID_STATE;
        ls_lora_hw_unlock();
        if (err != ESP_OK) break;
        printf("ch=%u frames=%u peak_rssi=", ch, count);
        if (count && peak) printf("%.1f\n", peak * 0.5); else puts("-");
    }
    ls_lora_hw_lock();
    if (zb_active()) {
        esp_err_t restored = zb_stop_locked();
        if (err == ESP_OK) err = restored;
    }
    zb.scan = false;
    ls_lora_hw_unlock();
    return err;
}

LR_CMD zb_command(int argc, char **argv)
{
    uint32_t value = 100;
    esp_err_t err;
    if (argc == 2) { zb_status(); return 0; }
    if (argc == 4 && !strcmp(argv[2], "start") && probe_number(argv[3], 26, &value) && value >= 11)
        err = lr20xx_zb_start(value);
    else if (argc == 3 && !strcmp(argv[2], "stop")) err = lr20xx_zb_stop();
    else if (!strcmp(argv[2], "scan") && (argc == 3 ||
             (argc == 4 && probe_number(argv[3], 60000, &value) && value))) err = zb_scan(value);
    else { puts("usage: lora zb [start <11..26>|stop|scan [1..60000 ms]]"); return 1; }
    printf("zb %s: %s\n", argv[2], esp_err_to_name(err));
    return err != ESP_OK;
}
