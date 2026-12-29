static bool zb_append(FILE *file, const zb_record_t *r)
{
    return ls_154_pcap_append(file, r->wall_us, r->frame.psdu, r->frame.length,
                              r->frame.channel, r->frame.rssi_half_dbm, r->frame.lqi_quarter_db);
}

static FILE *zb_pcap_open(const zb_record_t *first)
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
    /* FAT updates the directory size at sync or close. Commit the first
       frame before waiting for another, even on a continuously busy channel. */
    if (!file || !ls_154_pcap_header(file) || !zb_append(file, first) ||
        fflush(file) || fsync(fd)) {
        if (file) fclose(file);
        else close(fd);
        unlink(path);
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
            file = zb_pcap_open(&r);
            if (!file) atomic_store(&zb_failed, session);
            continue;
        }
        if (file && (got ? !zb_append(file, &r) : fflush(file) != 0)) {
            fclose(file);
            file = NULL;
            atomic_store(&zb_failed, session);
        }
    }
}
