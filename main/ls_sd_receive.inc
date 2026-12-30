/* Offline installs over the local console. Keep the file in PSRAM until
   all blocks pass CRC, then create a new file and read it back. No replace.
   The ordinary line reader resumes at its normal speed after a timeout. */
#if LS_HAS_USB_DIAG
#include "hal/usb_serial_jtag_ll.h"
#endif
static bool sd_receive_block(char *dst, unsigned bytes)
{
    unsigned done = 0;
#if LS_HAS_USB_DIAG
    int64_t last = esp_timer_get_time();
#endif
    while (done < bytes) {
#if LS_HAS_USB_DIAG
        unsigned left = bytes - done;
        int n = usb_serial_jtag_ll_rxfifo_data_available()
            ? usb_serial_jtag_ll_read_rxfifo((uint8_t *)dst + done, left > 64 ? 64 : left) : 0;
        if (n <= 0) {
            if (esp_timer_get_time() - last > 1500000) return false;
            vTaskDelay(1);
            continue;
        }
        last = esp_timer_get_time();
#else
        int n = uart_read_bytes((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM, dst + done,
                                bytes - done, pdMS_TO_TICKS(750));
        if (n <= 0) return false;
#endif
        done += n;
    }
    dst[bytes] = 0;
    return true;
}

static int sd_receive(int argc, char **argv)
{
    if (argc != 5 || !ls_sdcard_mounted()) return 1;
    const char *name = argv[2];
    const char *leaf = strrchr(name, '/');
    if (!leaf || !leaf[1] || strlen(name) > 96 || strstr(name, "..") || strchr(name, '\\')) return 1;
    const char *dot = strrchr(leaf, '.');
    if (!dot || dot == leaf + 1) return 1;
    const bool app = !strncmp(name, "apps/", 5) && leaf == name + 4;
    const bool pack = !strncmp(name, "lakeshark/packs/", 16) && leaf == name + 15;
    const bool trial = !strncmp(name, "trials/", 7) && leaf == name + 6;
    const bool module = !strncmp(name, "modules/", 8) && leaf == name + 7;     /* checked again by MODULES before a load */
    if (!(app && (!strcmp(dot, ".lap") || !strcmp(dot, ".lsm"))) &&
        !(pack && !strcmp(dot, ".lsv")) && !((trial || module) && !strcmp(dot, ".bin"))) return 1;
    char *end;
    unsigned long size = strtoul(argv[3], &end, 10);
    if (*end || !size || size > (module ? 0x5c0000u : 2097152u)) return 1;
    uint32_t expected = strtoul(argv[4], &end, 16);
    if (*end || strlen(argv[4]) != 8) return 1;
    char path[120];
    snprintf(path, sizeof(path), "/sdcard/%s", name);
    struct stat st;
    if (module) mkdir("/sdcard/modules", 0777);
    if (stat(path, &st) == 0 || errno != ENOENT) return 1;
    uint8_t *data = (uint8_t *)heap_caps_malloc(size + 4105, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) return 1;
    char *buf = (char *)data + size;
    unsigned pos = 0, retries = 0;
#if !LS_HAS_USB_DIAG
    const uart_port_t port = (uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM;
    puts("sd: changing baud");
    fflush(stdout);
    uart_wait_tx_done(port, pdMS_TO_TICKS(500));
    uart_set_baudrate(port, 921600);
    vTaskDelay(pdMS_TO_TICKS(400));
#endif
    while (pos < size && retries < 4) {
        unsigned want = size - pos;
        if (want > 3072) want = 3072;
        printf("sd: block %u\n", pos);
        fflush(stdout);
        size_t n = 0;
        if (!sd_receive_block(buf, 8 + 4 * ((want + 2) / 3))) { ++retries; continue; }
        char hex[9];
        memcpy(hex, buf, 8);
        hex[8] = 0;
        uint32_t crc = strtoul(hex, &end, 16);
        if (*end || !ls_base64_decode(buf + 8, data + pos, want, &n) ||
            n != want || esp_rom_crc32_le(0, data + pos, want) != crc) { ++retries; continue; }
        pos += want;
        retries = 0;
    }
#if !LS_HAS_USB_DIAG
    puts("sd: normal baud");
    fflush(stdout);
    uart_wait_tx_done(port, pdMS_TO_TICKS(500));
    uart_set_baudrate(port, CONFIG_ESP_CONSOLE_UART_BAUDRATE);
    vTaskDelay(pdMS_TO_TICKS(400));
#endif
    bool ok = pos == size && esp_rom_crc32_le(0, data, size) == expected;
    if (ok) {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        ok = fd >= 0;
        if (ok) {
            ok = write(fd, data, size) == (ssize_t)size;
            if (close(fd)) ok = false;
            FILE *f = ok ? fopen(path, "rb") : NULL;
            ok = f && fread(data, 1, size, f) == size && fgetc(f) == EOF &&
                 !ferror(f) && esp_rom_crc32_le(0, data, size) == expected;
            if (f) fclose(f);
            if (!ok) unlink(path);
        }
    }
    heap_caps_free(data);
    printf("sd: %s %lu %08lx\n", ok ? "verified" : "failed", size, (unsigned long)expected);
    return ok ? 0 : 1;
}
