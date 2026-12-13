/* LakeShark Node: SD card logging. See node_sd.h. */
#include "node.h"
#include "node_sd.h"
#include "node_map_tiles.h"
#include "node_apps.h"
#include "node_pins.h"
#include "node_watch.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdmmc_cmd.h"
#include "sdkconfig.h"

#define SD_CS 10
#define MNT "/sd"
#define DIR_NODE MNT "/node"
#define RING (1024 * 1024)       /* PSRAM: hours of census lines, a long drive's wardrive lines */
#define STAGE 4096
enum { R_LOG, R_WIGLE };
static const struct { const char *name, *hdr; bool session; } RF[SDF_N] = {
    {NULL, NULL, false},
    {NULL, NULL, false},
    {"saved.csv", "utc_date,utc,name,hz,mod,baud,dev_hz,dbfs,snr_db,lat,lon\n", false},
    {"waypoints.csv", "utc_date,utc,name,lat,lon\n", false},
    {"track.csv", "utc_date,utc,lat,lon,alt_m,kmh,sats\n", true},
    {"heard.csv", "utc_date,utc,hz,mod,baud,dev_hz,dbfs,snr_db,bursts,first_s_ago,last_s_ago,lat,lon\n", true},
    {"nodes.csv", "utc_date,utc,kind,id,name,rssi,snr,hops,count,last_s_ago,lat,lon\n", true},
    {"pager-md", "utc_date,utc_s,uptime_ms,hz,capcode,function,rate,len\n", false},
    {"meters", "utc_date,utc_s,uptime_ms,hz,protocol,id,consumption,use_per_hour\n", false},
    {"watch", "utc_date,utc_s,event,radio,address,signature,first_s,last_s,count,best_dbm,unverified_hint,lat,lon\n", false},
    {"messages.jsonl", NULL, false},
};

static sdmmc_card_t *card;
static bool enabled = true, fault, flush_req, was_busy;
static uint8_t *ring;
static size_t head, used;
static SemaphoreHandle_t mu;
static unsigned session;
static TaskHandle_t sd_worker;
static int fd_log = -1, fd_wigle = -1;
static uint32_t dropped, written;
static uint64_t card_mb, free_mb;
static uint32_t free_at;

static bool daily(int kind) { return kind == SDF_PAGERS || kind == SDF_METERS || kind == SDF_WATCH; }
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ---------------------------------------------------------------- ring */
static void ring_put(const uint8_t *p, size_t n)
{
    size_t at = (head + used) % RING;
    for(size_t i = 0; i < n; i++) { ring[at] = p[i]; at = at + 1 == RING ? 0 : at + 1; }
    used += n;
}
static void ring_get(uint8_t *p, size_t n)
{
    for(size_t i = 0; i < n; i++) { p[i] = ring[head]; head = head + 1 == RING ? 0 : head + 1; }
    used -= n;
}
static void push(int kind, const char *s, size_t n)
{
    if(!ring || !mu || n > 0xffff) return;
    if(xSemaphoreTake(mu, pdMS_TO_TICKS(10)) != pdTRUE) { dropped++; return; }
    if(used + 3 + n > RING) dropped++;
    else {
        const uint8_t h[3] = {(uint8_t)kind, (uint8_t)(n & 0xff), (uint8_t)(n >> 8)};
        ring_put(h, 3);
        ring_put((const uint8_t *)s, n);
    }
    xSemaphoreGive(mu);
}

/* ---------------------------------------------------------------- WiGLE */
static const char *wigle_auth(const char *a)
{
    static const struct { const char *n, *w; } M[] = {
        {"open", "[ESS]"}, {"wep", "[WEP][ESS]"}, {"wpa", "[WPA-PSK-CCMP+TKIP][ESS]"},
        {"wpa2", "[WPA2-PSK-CCMP][ESS]"}, {"wpa/2", "[WPA-PSK-CCMP+TKIP][WPA2-PSK-CCMP+TKIP][ESS]"},
        {"wpa2e", "[WPA2-EAP-CCMP][ESS]"}, {"wpa3", "[WPA3-SAE-CCMP][ESS]"},
        {"wpa2/3", "[WPA2-PSK-CCMP][RSN-SAE-CCMP][ESS]"}, {"wapi", "[WAPI-PSK][ESS]"},
        {"owe", "[OWE][ESS]"}, {"wpa3e", "[WPA3-EAP-CCMP][ESS]"},
    };
    for(unsigned i = 0; i < sizeof(M) / sizeof(M[0]); i++) if(!strcmp(a, M[i].n)) return M[i].w;
    return "[ESS]";
}
/* a CSV field: quoted when it holds a comma or a quote */
static int csv(char *o, size_t cap, const char *s)
{
    if(!strpbrk(s, ",\"")) return snprintf(o, cap, "%s", s);
    size_t k = 0;
    if(k < cap) o[k++] = '"';
    for(; *s && k + 3 < cap; s++) { if(*s == '"') o[k++] = '"'; o[k++] = *s; }
    if(k < cap) o[k++] = '"';
    if(k < cap) o[k] = 0; else o[cap - 1] = 0;
    return (int)k;
}
static void wigle(const char *b)
{
    if(!V.gps_fix || !V.date[0] || !V.utc[0]) return;
    char mac[18], tok[16], name[34], q[72], row[224];
    int rssi, off = 0;
    unsigned ch = 0, at = 0;
    const char *type, *auth;
    if(b[0] == 'W') {
        if(sscanf(b, "WF %17s %d %u %15s %n", mac, &rssi, &ch, tok, &off) < 4) return;
        auth = wigle_auth(tok);
        type = "WIFI";
    } else {
        if(sscanf(b, "BL %17s %u %d %15s %n", mac, &at, &rssi, tok, &off) < 4) return;
        auth = "Misc [LE]";
        type = "BLE";
    }
    snprintf(name, sizeof(name), "%.33s", off ? b + off : "");
    if(b[0] == 'B' && !strcmp(name, "-")) name[0] = 0;
    csv(q, sizeof(q), name);
    const int n = snprintf(row, sizeof(row), "%s,%s,%s,%s %s,%u,%d,%.7f,%.7f,%.1f,%.1f,%s\n", mac, q, auth, V.date,
                           V.utc, ch, rssi, V.lat, V.lon, (double)V.alt, (double)(V.gps_hdop * 5.0f), type);
    if(n > 0) push(R_WIGLE, row, (size_t)(n < (int)sizeof(row) ? n : (int)sizeof(row) - 1));
}

/* ---------------------------------------------------------------- lines */
void sd_line(const char *s, unsigned n)
{
    if(!enabled || !card || fault) return;
    /* screen dumps, key readouts and the card's own listings stay off the card */
    if(n >= 2 && (!strncmp(s, "FB ", 3) || !strncmp(s, "FR ", 3) || !strncmp(s, "KEYS", 4) ||
                  !strncmp(s, "SC ", 3) || !strncmp(s, "SL ", 3)))
        return;
    char b[NODE_LINE_MAX + 40];
    const uint32_t t = now_ms();
    int k = snprintf(b, sizeof(b), "%lu.%03lu %s ", (unsigned long)(t / 1000), (unsigned long)(t % 1000),
                     V.utc[0] ? V.utc : "-");
    if(k < 0) return;
    if(n > sizeof(b) - (size_t)k - 2) n = (unsigned)(sizeof(b) - (size_t)k - 2);
    memcpy(b + k, s, n);
    k += (int)n;
    b[k++] = '\n';
    push(R_LOG, b, (size_t)k);
    if(n > 3 && (!strncmp(s, "WF ", 3) || !strncmp(s, "BL ", 3))) {
        char z[NODE_LINE_MAX + 1];
        memcpy(z, s, n);
        z[n] = 0;
        wigle(z);
    }
}

void sd_put(int kind, const char *line)
{
    if(kind < SDF_SAVED || kind >= SDF_N || !card || fault) return;
    char b[NODE_LINE_MAX + 2];
    const int n = snprintf(b, sizeof(b), "%s\n", line);
    if(n > 0) push(kind, b, (size_t)(n < (int)sizeof(b) ? n : (int)sizeof(b) - 1));
}

void sd_put_daily(int kind, const char *line)
{
    if(!enabled || !daily(kind) || strspn(line, "0123456789") != 8 || line[8] != ',') return;
    sd_put(kind, line);
}

void sd_put_pager(const char *jsonl, size_t len)
{
    if(enabled && card && !fault && len <= STAGE) push(SDF_PAGER_LOG, jsonl, len);
}

/* ---------------------------------------------------------------- card */
static unsigned next_session(void)
{
    unsigned hi = 0;
    DIR *d = opendir(DIR_NODE);
    if(!d) return 1;
    struct dirent *e;
    while((e = readdir(d))) {
        unsigned v;
        char ext[8];
        if(sscanf(e->d_name, "%u.%7s", &v, ext) == 2 && !strcmp(ext, "log") && v > hi) hi = v;
    }
    closedir(d);
    return hi + 1;
}
static int open_append(const char *path, const char *header)
{
    struct stat st;
    const bool fresh = stat(path, &st) != 0 || st.st_size == 0;
    const int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if(fd >= 0 && fresh && header) {
        const size_t n = strlen(header);
        if(write(fd, header, n) != (ssize_t)n) { close(fd); return -1; }
    }
    return fd;
}
static void close_files(void)
{
    if(fd_log >= 0) { fsync(fd_log); close(fd_log); fd_log = -1; }
    if(fd_wigle >= 0) { fsync(fd_wigle); close(fd_wigle); fd_wigle = -1; }
}
static bool mount(void)
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;   /* the radio set up this bus; the card is a second device on it */
    sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
    dev.host_id = SPI2_HOST;
    dev.gpio_cs = SD_CS;
    /* The read-only PMTiles archive can stay open alongside the existing users. */
    esp_vfs_fat_sdmmc_mount_config_t mc = {.format_if_mount_failed = false, .max_files = 5,
                                           .allocation_unit_size = 16 * 1024};
    const esp_err_t e = esp_vfs_fat_sdspi_mount(MNT, &host, &dev, &mc, &card);
    gpio_set_level(SD_CS, 1);
    if(e != ESP_OK) { card = NULL; return false; }
    card_mb = (uint64_t)card->csd.capacity * card->csd.sector_size >> 20;
    mkdir(DIR_NODE, 0755);
    session = next_session();
    uint64_t total = 0, freeb = 0;
    if(esp_vfs_fat_info(MNT, &total, &freeb) == ESP_OK) free_mb = freeb >> 20;
    free_at = now_ms();
    fault = false;
    return true;
}
static void unmount(void)
{
    map_ground_close();
    close_files();
    if(card) esp_vfs_fat_sdcard_unmount(MNT, card);
    card = NULL;
    gpio_set_level(SD_CS, 1);
}
static void fail(const char *what)
{
    node_emit("SD fault %s errno=%d", what, errno);
    fault = true;
    unmount();
}

/* Move whole records from the ring to the card, 4 KB at a time per file,
 * stopping when a radio job starts. */
static int put_file(int kind, const uint8_t *p, size_t n)
{
    char path[48];
    if(kind == SDF_PAGER_LOG) {
        if(mkdir(MNT "/pagers", 0755) && errno != EEXIST) return -1;
        snprintf(path, sizeof(path), MNT "/pagers/%s", RF[kind].name);
    } else if(daily(kind)) {
        snprintf(path, sizeof(path), DIR_NODE "/%s", RF[kind].name);
        if(mkdir(path, 0755) && errno != EEXIST) return -1;
        snprintf(path, sizeof(path), DIR_NODE "/%s/%.8s.csv", RF[kind].name, (const char *)p);
    } else if(RF[kind].session) snprintf(path, sizeof(path), DIR_NODE "/%04u_%s", session, RF[kind].name);
    else snprintf(path, sizeof(path), DIR_NODE "/%s", RF[kind].name);
    const int fd = open_append(path, RF[kind].hdr);
    if(fd < 0) return -1;
    const int ok = write(fd, p, n) == (ssize_t)n && fsync(fd) == 0;
    close(fd);
    return ok ? 0 : -1;
}

static void drain(void)
{
    static uint8_t st[STAGE];
    static char path[48];
    while(job_current() == JOB_IDLE) {
        size_t nf = 0;
        int kind = -1;
        xSemaphoreTake(mu, portMAX_DELAY);
        while(used >= 3) {
            uint8_t h[3];
            const size_t at = head;
            for(int i = 0; i < 3; i++) h[i] = ring[(at + i) % RING];
            const size_t len = h[1] | (size_t)h[2] << 8;
            if(kind >= 0 && h[0] != kind) break;
            if(nf + len > STAGE) break;
            if(nf && daily(kind)) {
                bool same_day = true;
                for(unsigned i = 0; i < 8; i++) if(st[i] != ring[(at + 3 + i) % RING]) same_day = false;
                if(!same_day) break;
            }
            kind = h[0];
            ring_get(h, 3);
            ring_get(st + nf, len);
            nf += len;
        }
        xSemaphoreGive(mu);
        if(!nf) return;
        if(kind == R_LOG) {
            if(fd_log < 0) {
                snprintf(path, sizeof(path), DIR_NODE "/%04u.log", session);
                char hdr[128];
                snprintf(hdr, sizeof(hdr), "# LakeShark Node " NODE_FW " session %u, %s %s UTC; uptime_s utc line\n",
                         session, V.date[0] ? V.date : "-", V.utc[0] ? V.utc : "-");
                if((fd_log = open_append(path, hdr)) < 0) { fail("open log"); return; }
            }
            if(write(fd_log, st, nf) != (ssize_t)nf) { fail("write log"); return; }
        } else if(kind == R_WIGLE) {
            if(fd_wigle < 0) {
                snprintf(path, sizeof(path), DIR_NODE "/%04u_wigle.csv", session);
                if((fd_wigle = open_append(path,
                        "WigleWifi-1.4,appRelease=" NODE_FW ",model=T-Beam 1W2,release=" NODE_FW
                        ",device=LakeShark Node,display=SH1106,board=ESP32-S3,brand=LilyGO\n"
                        "MAC,SSID,AuthMode,FirstSeen,Channel,RSSI,CurrentLatitude,CurrentLongitude,"
                        "AltitudeMeters,AccuracyMeters,Type\n")) < 0) { fail("open wigle"); return; }
            }
            if(write(fd_wigle, st, nf) != (ssize_t)nf) { fail("write wigle"); return; }
        } else if(kind < SDF_N) {
            if(put_file(kind, st, nf)) { fail("write file"); return; }
        }
        written += nf;
    }
}

static void sd_task(void *arg)
{
    (void)arg;
    uint32_t last_write = now_ms(), last_sync = now_ms(), last_try = now_ms(), idle_since = 0;
    for(;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        map_ground_service();
        const uint32_t now = now_ms();
        /* idle for 2 s first: an app switching jobs leaves the radio idle for
         * a moment, and a write then would hold up the next job's start */
        if(job_current() != JOB_IDLE) { was_busy = true; idle_since = 0; continue; }
        if(!idle_since) idle_since = now ? now : 1;
        if(now - idle_since < 2000) continue;
        if(!job_sd_begin()) continue;
        if(!card) {   /* no card at boot, or it faulted: look again every 30 s */
            if(enabled && now - last_try > 30000) {
                last_try = now;
                if(mount()) {
                    node_emit("SD mounted %llu MB session %04u", (unsigned long long)card_mb, session);
                    apps_load();
                    pins_sd_sync();
                }
            }
            job_sd_end();
            continue;
        }
        watch_sd_flush();
        if(used && (used >= 16384 || now - last_write >= 3000 || was_busy || flush_req)) {
            drain();
            last_write = now;
            was_busy = false;
        }
        if(card && now - free_at >= 60000 && job_current() == JOB_IDLE) {   /* for `sd`: it must not touch the card */
            uint64_t total = 0, freeb = 0;
            if(esp_vfs_fat_info(MNT, &total, &freeb) == ESP_OK) free_mb = freeb >> 20;
            free_at = now;
        }
        if(card && (flush_req || now - last_sync >= 10000)) {
            if(fd_log >= 0) fsync(fd_log);
            if(fd_wigle >= 0) fsync(fd_wigle);
            last_sync = now;
            if(flush_req) { flush_req = false; node_emit("OK sd flush written=%lu", (unsigned long)written); }
        }
        job_sd_end();
    }
}

/* ---------------------------------------------------------------- api */
void sd_init(void)
{
    nvs_handle_t h;
    uint8_t on = 1;
    if(!nvs_open("node", NVS_READONLY, &h)) { nvs_get_u8(h, "sd_log", &on); nvs_close(h); }
    enabled = on;
    mu = xSemaphoreCreateMutex();
    ring = heap_caps_malloc(RING, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(mount()) printf("node: sd %llu MB, session %04u\n", (unsigned long long)card_mb, session);
    else printf("node: no sd card\n");
    xTaskCreatePinnedToCore(sd_task, "node_sd", 4096, NULL, 2, &sd_worker, 1);
}
void sd_map_wake(void) { if(sd_worker) xTaskNotifyGive(sd_worker); }
int sd_state(void) { return !card ? (fault ? SD_FAULT : SD_NONE) : enabled ? SD_LOGGING : SD_OFF; }
bool sd_mounted(void) { return card != NULL; }
void sd_info(unsigned *cmb, unsigned *fmb, unsigned *ses, unsigned *q)
{
    *cmb = (unsigned)card_mb; *fmb = (unsigned)free_mb; *ses = session; *q = (unsigned)used;
}

static void set_enabled(bool on)
{
    enabled = on;
    nvs_handle_t h;
    if(!nvs_open("node", NVS_READWRITE, &h)) { nvs_set_u8(h, "sd_log", on); nvs_commit(h); nvs_close(h); }
}

static bool private_path(const char *path)
{
    /* FAT/exFAT use case-insensitive names; PAGERS is already an 8.3
     * component. Treat trailing dots/spaces and either separator alike. */
    while(*path) {
        size_t n = strcspn(path, "/\\");
        size_t name = n;
        while(name && (path[name - 1] == '.' || path[name - 1] == ' ')) name--;
        if(name == 6 && !strncasecmp(path, "pagers", name)) return true;
        path += n + (path[n] != 0);
    }
    return false;
}

void sd_cmd(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "";
    if(!strcmp(a, "on")) { set_enabled(true); node_emit("OK sd on"); return; }
    if(!strcmp(a, "off")) { set_enabled(false); node_emit("OK sd off"); return; }
    if(!strcmp(a, "flush")) {
        if(!card) { node_emit("ER sd none"); return; }
        flush_req = true;   /* the writer does it once no radio job runs */
        if(job_current() != JOB_IDLE) node_emit("OK sd flush after the job");
        return;
    }
    if(!card) { node_emit("SD %s", fault ? "fault" : "none"); return; }
    const bool ls = !strcmp(a, "ls"), cat = !strcmp(a, "cat") && argc > 2;
    if(cat && private_path(argv[2])) { node_emit("ER sd cat private pager log"); return; }
    /* A census can spend 30 s in the FIFO before the card gets its bus back.
     * Take the same idle gate as the background writer, without waiting. */
    if((ls || cat) && !job_sd_begin()) {
        node_emit("ER sd %s: stop the radio job first", a);
        return;
    }
    if(ls) {
        char path[96];
        snprintf(path, sizeof(path), MNT "/%.80s", argc > 2 ? argv[2] : "node");
        DIR *d = opendir(path);
        if(!d) { job_sd_end(); node_emit("ER sd ls %s", path); return; }
        struct dirent *e;
        unsigned n = 0;
        while((e = readdir(d)) && n < 64) {
            char f[200];
            struct stat st;
            snprintf(f, sizeof(f), "%s/%.100s", path, e->d_name);
            if(stat(f, &st)) continue;
            node_emit("SL %s %ld", e->d_name, S_ISDIR(st.st_mode) ? -1L : (long)st.st_size);
            n++;
        }
        closedir(d);
        job_sd_end();
        node_emit("OK sd ls %u", n);
        return;
    }
    if(cat) {   /* 40 lines a call: BLE-sized; the next call names the line to start at */
        char path[112];
        snprintf(path, sizeof(path), MNT "/%.100s", argv[2]);
        FILE *f = fopen(path, "r");
        if(!f) { job_sd_end(); node_emit("ER sd cat %s", argv[2]); return; }
        const unsigned from = argc > 3 ? (unsigned)atoi(argv[3]) : 0;
        char l[NODE_LINE_MAX - 8];
        unsigned i = 0, shown = 0;
        while(shown < 40 && fgets(l, sizeof(l), f)) {
            if(i++ < from) continue;
            l[strcspn(l, "\r\n")] = 0;
            node_emit("SC %u %s", i - 1, l);
            shown++;
        }
        const bool more = fgets(l, sizeof(l), f) != NULL;
        fclose(f);
        job_sd_end();
        node_emit(more ? "OK sd cat more %u" : "OK sd cat end %u", from + shown);
        return;
    }
    node_emit("SD %s card=%lluMB free=%lluMB session=%04u queued=%u written=%lu dropped=%lu",
              enabled ? "logging" : "off", (unsigned long long)card_mb, (unsigned long long)free_mb, session,
              (unsigned)used, (unsigned long)written, (unsigned long)dropped);
}
