"""The update that finds a native app in slot 2, run for real on the PC: the
updater's and the module library's own code, two flash slots in memory, a
folder as the SD card and a server that can be made to fail. No hardware."""
import os
from pathlib import Path
import subprocess
import tempfile

fw = Path(__file__).resolve().parents[2]
ota = (fw/'main/ls_ota.c').read_text(encoding='utf8')
store = (fw/'main/ls_module_store.inc').read_text(encoding='utf8')


def cut(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


SRC = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#define fsync(fd) _commit(fd)
#endif
#include "ls_ota_core.h"

#define LS_HAS_NATIVE_GUESTS 1
#define EXT_RAM_BSS_ATTR
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_NOT_SUPPORTED 0x106
#define ESP_ERR_NOT_ALLOWED 0x10d
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_OTA_VALIDATE_FAILED 0x1503
#define ESP_ERR_HTTP_EAGAIN 0x7007
#define ESP_APP_DESC_MAGIC_WORD 0xabcd5432
#define OTA_WITH_SEQUENTIAL_WRITES 0xfffffffe
#define MALLOC_CAP_8BIT 1
#define MALLOC_CAP_SPIRAM 2
#define DEFAULT_URL "https://x/stable.txt"
#define LS_NOTIFY_BODY 160
#define CHUNK 4096
#define SOURCES 3
#define STALL_S 30
#define DOWNLOAD_MAX_S 900
#define FRAME_WAIT_MS 120
#define RESTART_WAIT_S 10
#define BLANK_FADE_MS 240
#define pdMS_TO_TICKS(n) (n)
#define vTaskDelay(n) ((void)0)
#define ls_nvs_run(fn, arg, stack) fn(arg)
#define ls_task_retire_self() ((void)0)
#define uxTaskGetStackHighWaterMark(t) 0
typedef int esp_err_t;
enum { ESP_PARTITION_TYPE_APP };
typedef enum { ESP_PARTITION_SUBTYPE_APP_OTA_0 = 16, ESP_PARTITION_SUBTYPE_APP_OTA_1 } sub_t;
typedef struct { uint32_t address, size; sub_t subtype; const char *label; } esp_partition_t;
typedef struct { uint32_t magic_word, secure_version, reserv1[2]; char version[32], project_name[32], time[16], date[16],
                 idf_ver[32]; uint8_t app_elf_sha256[32]; uint32_t reserv2[20]; } esp_app_desc_t;
typedef enum { ESP_OTA_IMG_NEW, ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID } esp_ota_img_states_t;
typedef int esp_ota_handle_t;
typedef struct { unsigned revision; } esp_chip_info_t;
static void esp_chip_info(esp_chip_info_t *c) { c->revision = 103; }
static uint32_t esp_random(void) { return 77; }
static int64_t clock_us;
static int64_t esp_timer_get_time(void) { return clock_us += 10000; }

/* ---- sha-256 */
typedef struct { uint32_t h[8]; uint8_t b[64]; uint64_t n; } mbedtls_sha256_context;
static const uint32_t K[64] = {
0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,
0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,
0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))
static void block(mbedtls_sha256_context *c, const uint8_t *p)
{
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8 | p[4*i+3];
    for (int i = 16; i < 64; i++) w[i] = w[i-16] + w[i-7] + (ROR(w[i-15],7) ^ ROR(w[i-15],18) ^ w[i-15] >> 3)
                                       + (ROR(w[i-2],17) ^ ROR(w[i-2],19) ^ w[i-2] >> 10);
    memcpy(v, c->h, 32);
    for (int i = 0; i < 64; i++) {
        uint32_t a = v[7] + (ROR(v[4],6) ^ ROR(v[4],11) ^ ROR(v[4],25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
        uint32_t b = (ROR(v[0],2) ^ ROR(v[0],13) ^ ROR(v[0],22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 28);
        v[4] += a;
        v[0] = a + b;
    }
    for (int i = 0; i < 8; i++) c->h[i] += v[i];
}
static void mbedtls_sha256_init(mbedtls_sha256_context *c) { memset(c, 0, sizeof(*c)); }
static void mbedtls_sha256_free(mbedtls_sha256_context *c) { (void)c; }
static int mbedtls_sha256_starts(mbedtls_sha256_context *c, int is224)
{
    static const uint32_t H[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    (void)is224;
    memcpy(c->h, H, 32);
    c->n = 0;
    return 0;
}
static int mbedtls_sha256_update(mbedtls_sha256_context *c, const uint8_t *p, size_t n)
{
    while (n) {
        const size_t at = c->n % 64, k = n < 64 - at ? n : 64 - at;
        memcpy(c->b + at, p, k);
        c->n += k; p += k; n -= k;
        if (c->n % 64 == 0) block(c, c->b);
    }
    return 0;
}
static int mbedtls_sha256_finish(mbedtls_sha256_context *c, uint8_t *out)
{
    const uint64_t bits = c->n * 8;
    uint8_t one = 0x80, zero = 0, len[8];
    mbedtls_sha256_update(c, &one, 1);
    while (c->n % 64 != 56) mbedtls_sha256_update(c, &zero, 1);
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    mbedtls_sha256_update(c, len, 8);
    for (int i = 0; i < 32; i++) out[i] = (uint8_t)(c->h[i / 4] >> (24 - 8 * (i % 4)));
    return 0;
}
static int mbedtls_sha256(const void *p, size_t n, uint8_t *out, int is224)
{
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, is224);
    mbedtls_sha256_update(&c, p, n);
    return mbedtls_sha256_finish(&c, out);
}

/* ---- the flash: two slots, the boot record and its state */
#define SLOT 0x5c0000u
static uint8_t flash[2][SLOT];
static const esp_partition_t PART[2] = { { 0x10000, SLOT, ESP_PARTITION_SUBTYPE_APP_OTA_0, "ota_0" },
                                         { 0x5d0000, SLOT, ESP_PARTITION_SUBTYPE_APP_OTA_1, "ota_1" } };
static int running, boot, restarts, write_fails_at = -1;
static esp_ota_img_states_t home_state = ESP_OTA_IMG_VALID;
static int slot_of(const esp_partition_t *p) { assert(p == &PART[0] || p == &PART[1]); return (int)(p - PART); }
static const esp_partition_t *esp_partition_find_first(int type, sub_t sub, const char *l)
{ (void)type; (void)l; return &PART[sub - ESP_PARTITION_SUBTYPE_APP_OTA_0]; }
static const esp_partition_t *esp_ota_get_running_partition(void) { return &PART[running]; }
static const esp_partition_t *esp_ota_get_boot_partition(void) { return &PART[boot]; }
static const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *f) { (void)f; return &PART[!running]; }
static esp_err_t esp_partition_read(const esp_partition_t *p, size_t off, void *to, size_t n)
{ assert(off + n <= SLOT); memcpy(to, flash[slot_of(p)] + off, n); return ESP_OK; }
static esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t off, size_t n)
{ assert(slot_of(p) != running && off % 4096 == 0 && n % 4096 == 0); memset(flash[slot_of(p)] + off, 0xff, n); return ESP_OK; }
static esp_err_t esp_partition_write(const esp_partition_t *p, size_t off, const void *b, size_t n)
{
    assert(slot_of(p) != running && off + n <= SLOT);
    for (size_t i = 0; i < n; i++) flash[slot_of(p)][off + i] &= ((const uint8_t *)b)[i];
    return ESP_OK;
}
static esp_err_t esp_ota_get_partition_description(const esp_partition_t *p, esp_app_desc_t *d)
{
    memcpy(d, flash[slot_of(p)] + 32, sizeof(*d));
    return d->magic_word == ESP_APP_DESC_MAGIC_WORD ? ESP_OK : ESP_ERR_NOT_FOUND;
}
static esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *s)
{ assert(slot_of(p) == running); *s = home_state; return ESP_OK; }
static const esp_app_desc_t *esp_app_get_description(void) { return (const esp_app_desc_t *)(flash[running] + 32); }
static int ota_at = -1;
static uint32_t ota_off;
static esp_err_t esp_ota_begin(const esp_partition_t *p, size_t n, esp_ota_handle_t *h)
{ (void)n; assert(slot_of(p) != running && ota_at < 0); ota_at = slot_of(p); ota_off = 0; *h = 5; return ESP_OK; }
static esp_err_t esp_ota_write(esp_ota_handle_t h, const void *b, size_t n)
{
    assert(h == 5 && ota_at >= 0);
    if (write_fails_at >= 0 && ota_off >= (uint32_t)write_fails_at) return ESP_FAIL;
    for (size_t i = 0; i < n; i++, ota_off++) {
        if (ota_off % 4096 == 0) memset(flash[ota_at] + ota_off, 0xff, 4096);
        flash[ota_at][ota_off] = ((const uint8_t *)b)[i];
    }
    return ESP_OK;
}
static bool image_ok(const uint8_t *b, uint32_t *len)
{
    uint32_t n, pos = 32;
    uint8_t dig[32];
    if (b[0] != 0xe9) return false;
    memcpy(&n, b + 28, 4);
    pos = (pos + n + 16) & ~15u;
    mbedtls_sha256(b, pos, dig, 0);
    if (len) *len = pos + 32;
    return !memcmp(b + pos, dig, 32);
}
static esp_err_t esp_ota_abort(esp_ota_handle_t h) { assert(h == 5 && ota_at >= 0); ota_at = -1; return ESP_OK; }
static esp_err_t esp_ota_end(esp_ota_handle_t h)
{ assert(h == 5 && ota_at >= 0); const int s = ota_at; ota_at = -1; return image_ok(flash[s], NULL) ? ESP_OK : ESP_ERR_OTA_VALIDATE_FAILED; }
static esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p)
{ if (!image_ok(flash[slot_of(p)], NULL)) return ESP_ERR_OTA_VALIDATE_FAILED; boot = slot_of(p); return ESP_OK; }
static void esp_restart(void) { restarts++; }
static void ls_panel_blank(int ms) { (void)ms; }
static uint32_t frames;
static uint32_t ls_tui_present_count(void) { return frames++; }

/* ---- NVS: the one blob MODULES keeps */
typedef int nvs_handle_t;
enum { NVS_READWRITE, NVS_READONLY };
static uint8_t released[32];
static bool has_released;
static esp_err_t nvs_open(const char *n, int m, nvs_handle_t *h) { (void)n; (void)m; *h = 1; return ESP_OK; }
static void nvs_close(nvs_handle_t h) { (void)h; }
static esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
static esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *n)
{ (void)h; (void)k; if (!has_released) return ESP_ERR_NVS_NOT_FOUND; memcpy(v, released, 32); *n = 32; return ESP_OK; }
static esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t n)
{ (void)h; (void)k; memcpy(released, v, n); has_released = true; return ESP_OK; }
static esp_err_t nvs_erase_key(nvs_handle_t h, const char *k)
{ (void)h; (void)k; if (!has_released) return ESP_ERR_NVS_NOT_FOUND; has_released = false; return ESP_OK; }

/* ---- the card, the RAM, the server. Every read and write of a file counts:
   the card comes out before the pull_at-th, and is full after full_at bytes. */
static bool card = true, ram = true;
static int card_ops, pull_at = -1;
static long full_at = -1;
static bool ls_sdcard_mounted(void) { return card; }
static bool gone(void) { if (pull_at >= 0 && card_ops++ >= pull_at) { errno = EIO; return true; } return false; }
static bool ls_sdcard_size(uint64_t *t, uint64_t *f) { if (t) *t = 0; if (f) *f = full_at >= 0 ? (uint64_t)full_at : 1u << 30; return card && !gone(); }
static size_t t_fwrite(const void *b, size_t s, size_t n, FILE *f)
{
    if (gone()) return 0;
    if (full_at >= 0 && ftell(f) + (long)(s * n) > full_at) { errno = ENOSPC; return 0; }
    return fwrite(b, s, n, f);
}
static size_t t_fread(void *b, size_t s, size_t n, FILE *f) { return gone() ? 0 : fread(b, s, n, f); }
static FILE *t_fopen(const char *p, const char *m) { return gone() ? NULL : fopen(p, m); }
static int t_unlink(const char *p) { return gone() ? -1 : unlink(p); }
static int t_rename(const char *a, const char *b) { return gone() ? -1 : rename(a, b); }
static int t_stat(const char *p, struct stat *s) { return gone() ? -1 : stat(p, s); }
static void *heap_caps_malloc(size_t n, unsigned caps) { (void)caps; return ram ? malloc(n) : NULL; }
static uint8_t server[SLOT];
static uint32_t served, served_max, server_len;
static bool server_up = true;
static int checks;
typedef void *esp_http_client_handle_t;
static esp_http_client_handle_t open_url(const char *url, int ms, int64_t dl, int64_t *length, int *status, const char *tok, uint32_t from)
{
    (void)url; (void)ms; (void)dl; (void)tok; (void)from;
    if (!server_up) { *status = -1; return NULL; }
    served = 0;
    *length = server_len;
    *status = 200;
    return server;
}
static void shut(esp_http_client_handle_t c) { assert(c == server); }
static int esp_http_client_read(esp_http_client_handle_t c, char *b, int n)
{
    (void)c;
    if (served + (uint32_t)n > served_max) n = (int)(served_max - served);
    memcpy(b, server + served, n);
    served += n;
    return n;
}
static int sources(const char *url, char (*src)[256]) { (void)url; strcpy(src[0], "https://a/x.bin"); return 1; }
/* ---- actions */
typedef enum { LS_ACT_OK, LS_ACT_UNKNOWN, LS_ACT_DENIED, LS_ACT_BADARG, LS_ACT_UNAVAILABLE, LS_ACT_BUSY, LS_ACT_FAILED } ls_act_status_t;
typedef struct { long i; } ls_val_t;
typedef struct { int n; ls_val_t v[4]; } ls_args_t;
typedef enum { JOB_STARTED, JOB_BUSY, JOB_NO_MEMORY } start_t;
static start_t start_job(int job);
static long restart_left(void) { return 0; }
static char saved_notes[160];
static ls_ota_manifest_t in_nvs;
static esp_err_t notes_save(void *m) { in_nvs = *(ls_ota_manifest_t *)m; snprintf(saved_notes, sizeof(saved_notes), "%s", ((ls_ota_manifest_t *)m)->notes); return ESP_OK; }
@VARS@
static ls_ota_manifest_t on_offer;
static bool do_check(void)
{
    checks++;
    if (!server_up) { fail("can't reach the update server"); return false; }
    s_man = on_offer;
    s_state = LS_OTA_ST_AVAILABLE;
    return true;
}
@SLOTS@
@DOWNLOAD@
@INSTALL@
@WORKER@
@ACTIONS@
static void ls_ota_c6_release(void) { s_busy = false; }
#define fwrite t_fwrite
#define fread t_fread
#define fopen t_fopen
#define unlink t_unlink
#define rename t_rename
#define stat(p, s) t_stat(p, s)
@STORE@
#undef fwrite
#undef fread
#undef fopen
#undef unlink
#undef rename
#undef stat

/* ---- the next boot: what the bootloader gave up on */
static bool gave_up;
#define LS_BUILD_NOTES ""
#define nvs_get_str(h, k, v, n) (snprintf(v, *(n), "%s", !strcmp(k, "nbuild") ? in_nvs.build : in_nvs.notes), \
                                 in_nvs.build[0] ? ESP_OK : ESP_FAIL)
#define nvs_erase_key(h, k) (!strcmp(k, "nnotes") ? (void)(in_nvs.build[0] = 0) : (void)0)
static bool url_load(void) { return false; }
static const esp_partition_t *esp_ota_get_last_invalid_partition(void) { return gave_up ? &PART[!running] : NULL; }
@BOOT@
#undef nvs_erase_key

/* The job runs to its end inside the call. */
static start_t start_job(int job)
{
    if (s_busy) return JOB_BUSY;
    s_busy = true;
    ota_worker((void *)(intptr_t)job);
    return JOB_STARTED;
}

/* ---- images */
static uint32_t image(uint8_t *b, const char *project, const char *version, int seed, uint32_t body)
{
    memset(b, 0, SLOT);
    b[0] = 0xe9; b[1] = 1; b[12] = 18; b[23] = 1;
    b[15] = 100; b[17] = 199;
    memcpy(b + 28, &body, 4);
    esp_app_desc_t d = { .magic_word = ESP_APP_DESC_MAGIC_WORD };
    strcpy(d.project_name, project);
    strcpy(d.version, version);
    for (int i = 0; i < 32; i++) d.app_elf_sha256[i] = (uint8_t)(seed * 7 + i);
    memcpy(b + 32, &d, sizeof(d));
    for (uint32_t i = sizeof(d); i < body; i++) b[32 + i] = (uint8_t)((i * 31 + seed) ^ (i >> 9));
    uint8_t sum = 0xef;
    for (uint32_t i = 0; i < body; i++) sum ^= b[32 + i];
    const uint32_t pos = (32 + body + 16) & ~15u;
    b[pos - 1] = sum;
    mbedtls_sha256(b, pos, b + pos, 0);
    memset(b + pos + 32, 0xff, SLOT - pos - 32);
    return pos + 32;
}
static uint8_t game[SLOT], old_home[SLOT], tmp[SLOT];
static uint32_t game_len;
static const char *game_file(void)
{
    static char p[200];
    uint8_t h[32];
    mbedtls_sha256(game, game_len, h, 0);
    snprintf(p, sizeof(p), "%s/lakeshark_hl_tdp4-%02x%02x%02x%02x%02x%02x.bin", MOD_ROOT, h[0], h[1], h[2], h[3], h[4], h[5]);
    return p;
}
static bool on_card(void)
{
    FILE *f = fopen(game_file(), "rb");
    if (!f) return false;
    const size_t n = fread(tmp, 1, SLOT, f);
    fclose(f);
    return n == game_len && !memcmp(tmp, game, n);
}
static bool in_slot2(void) { return !memcmp(flash[1], game, SLOT); }
static int left_over(void)
{
    int n = 0;
    DIR *d = opendir(MOD_ROOT);
    for (struct dirent *e; d && (e = readdir(d));) n += strstr(e->d_name, ".tmp") != NULL;
    if (d) closedir(d);
    return n;
}
/* LakeShark in slot 1, the game in slot 2, a newer build on the server and
   the check already done: the page shows INSTALL. */
static void fresh(void)
{
    unlink(game_file());
    memcpy(flash[0], old_home, SLOT);
    memcpy(flash[1], game, SLOT);
    running = boot = restarts = checks = 0;
    home_state = ESP_OTA_IMG_VALID;
    write_fails_at = -1;
    card = ram = server_up = true;
    pull_at = full_at = -1;
    s_broken_set = s_guest_bad = false;
    has_released = false;
    served_max = server_len;
    memset(s_parked, 0, sizeof(s_parked));
    s_ask_force = s_busy = s_nothing = false;
    s_man = on_offer;
    s_guest[0] = s_reason[0] = 0;
    s_state = LS_OTA_ST_AVAILABLE;
    memset(&library, 0, sizeof(library));
}
static ls_act_status_t park(long yes)
{
    ls_args_t in = { 1, { { yes } } };
    return a_park(&in, NULL);
}
static const char *run_op(mod_op_t op)
{
    library.op = op;
    uint8_t *b = malloc(MOD_CAP);
    const char *r = mod_execute(b);
    free(b);
    mod_probe(NULL);
    return r;
}
static const char *load_back(void)
{
    snprintf(library.file, sizeof(library.file), "%s", strrchr(game_file(), '/') + 1);
    const char *r = run_op(M_PREVIEW);
    if (r) return r;
    assert(library.reviewed);
    return run_op(M_LOAD);
}
#define SAY(what) printf("ok  %s\n", what)

int main(void)
{
    mkdir("sd", 0777);                                  /* the mounted card */
    game_len = image(game, "lakeshark_hl_tdp4", "0.21", 3, 1500000);
    image(old_home, "lakeshark", "3.6.0-g1", 1, 900000);
    server_len = image(server, "lakeshark", "3.7.0-rc2-g2", 2, 1000000);
    strcpy(on_offer.build, "3.7.0-rc2-g2");
    strcpy(on_offer.url, "https://a/x.bin");
    on_offer.size = server_len;
    mbedtls_sha256(server, server_len, on_offer.sha256, 0);
    _Static_assert(sizeof(esp_app_desc_t) == 256, "layout");

    fresh();
    assert(a_step(NULL, NULL) == LS_ACT_OK && s_state == LS_OTA_ST_ASK && !strcmp(s_guest, "HALF-LIFE"));
    assert(checks == 0 && in_slot2() && !on_card());
    assert(a_step(NULL, NULL) == LS_ACT_BUSY && s_state == LS_OTA_ST_ASK && in_slot2());
    SAY("INSTALL asks at once, and another step is no answer");

    assert(park(0) == LS_ACT_OK && s_state == LS_OTA_ST_AVAILABLE && in_slot2() && !on_card() && !restarts);
    assert(park(1) == LS_ACT_BUSY && park(0) == LS_ACT_BUSY);
    SAY("KEEP changes nothing");

    assert(a_step(NULL, NULL) == LS_ACT_OK && park(1) == LS_ACT_OK);
    assert(restarts == 1 && boot == 1 && on_card() && !left_over() && s_saved == 100 && !mod_working());
    assert(!memcmp(flash[1], server, server_len) && !memcmp(flash[0], old_home, SLOT));
    SAY("PARK saves the game, installs and restarts into the new build");

    /* the next boot: LakeShark in slot 2, first on trial, then kept */
    running = 1; restarts = 0; s_state = LS_OTA_ST_UPDATED; s_busy = false;
    home_state = ESP_OTA_IMG_PENDING_VERIFY;
    assert(mod_probe(NULL) != ESP_OK && !library.away && !library.ready);
    go_home();
    assert(!restarts && boot == 1 && !memcmp(flash[0], old_home, SLOT));
    home_state = ESP_OTA_IMG_VALID;
    assert(mod_probe(NULL) != ESP_OK && library.away && !library.ready);
    assert(load_back() != NULL);
    SAY("in slot 2 MODULES offers the move, and not while on trial");

    write_fails_at = 400000;
    go_home();
    assert(!restarts && boot == 1 && library.note && strstr(library.note, "Still in slot 2") && !mod_working());
    write_fails_at = -1;
    ram = true;
    go_home();
    assert(restarts == 1 && boot == 0 && !memcmp(flash[0], server, server_len) && strstr(saved_notes, "slot 1"));
    SAY("the move copies this build to slot 1, and a failed one stays put");

    running = 0; restarts = 0;
    home_state = ESP_OTA_IMG_PENDING_VERIFY;
    assert(mod_probe(NULL) != ESP_OK && !library.spare);
    home_state = ESP_OTA_IMG_VALID;
    assert(mod_probe(NULL) == ESP_OK && library.spare && library.ready && !library.present);
    const char *r = load_back();
    assert(r && !strcmp(r, "Installed and pinned") && library.present && library.pinned && !library.spare);
    assert(!memcmp(flash[1], game, game_len));
    SAY("the game loads back from the card over the spare copy");

    fresh();
    card = false;
    a_step(NULL, NULL);
    park(1);
    assert(s_state == LS_OTA_ST_FAILED && !strncmp(s_reason, "park:", 5) && in_slot2() && !restarts && !mod_working());
    fresh();
    a_step(NULL, NULL);
    ram = false;
    park(1);
    assert(s_state == LS_OTA_ST_FAILED && !strncmp(s_reason, "park:", 5) && in_slot2() && !on_card());
    SAY("no card or no RAM: the reason, and slot 2 as it was");

    fresh();
    mkdir(MOD_ROOT, 0777);
    FILE *f = fopen(game_file(), "wb");                 /* a damaged copy under the same name */
    fwrite(game, 1, game_len - 5, f);
    fclose(f);
    a_step(NULL, NULL);
    park(1);
    assert(restarts == 1 && boot == 1 && on_card() && !left_over() && !memcmp(flash[1], server, server_len));
    SAY("a damaged copy on the card is made again, then the install goes on");

    fresh();
    a_step(NULL, NULL);
    server_up = false;
    park(1);
    assert(s_state == LS_OTA_ST_FAILED && in_slot2() && !on_card());
    SAY("an unreachable server is found before anything is saved");

    /* it answers the check and dies before the image opens */
    fresh();
    assert(guest_waits() && !guest_save(false) && on_card());
    server_up = false;
    slot_job_t j = { 0 };
    bool network = true;
    assert(download("https://a/x.bin", &j, &network) && in_slot2());
    SAY("a download that never opens leaves the game in its slot");

    fresh();
    a_step(NULL, NULL);
    served_max = 300000;
    park(1);
    assert(s_state == LS_OTA_ST_FAILED && !strcmp(s_reason, "download cut short") && on_card() && boot == 0 && !restarts);
    s_busy = false;
    assert(mod_probe(NULL) == ESP_OK && !library.present);
    r = load_back();
    assert(r && !strcmp(r, "Installed and pinned") && !memcmp(flash[1], game, game_len));
    SAY("a download cut half way: the game is on the card and loads back");

    fresh();
    s_ask_force = false;
    memset(s_parked, 0x5a, 32);
    network = true;
    r = download("https://a/x.bin", &j, &network);
    assert(r && !strcmp(r, "Slot 2 changed: check again") && !network && in_slot2());
    SAY("an app that was not saved is never written over");

    fresh();
    a_step(NULL, NULL);
    park(0);
    ota_worker((void *)(intptr_t)JOB_FORCE);
    assert(s_state == LS_OTA_ST_ASK && s_ask_force);
    SAY("a forced install asks too, and stays forced");

    fresh();
    memcpy(flash[1], old_home, SLOT);
    assert(a_step(NULL, NULL) == LS_ACT_OK && restarts == 1 && boot == 1 && !on_card());
    SAY("no app in the slot: no question");

    fresh();
    flash[1][700000] ^= 1;                              /* one bit of the game has rotted */
    memcpy(tmp, flash[1], SLOT);
    a_step(NULL, NULL);
    assert(s_state == LS_OTA_ST_ASK && !s_guest_bad);
    card = false;                                       /* no card is needed to find out */
    park(1);
    assert(s_state == LS_OTA_ST_ASK && s_guest_bad && !restarts && !memcmp(flash[1], tmp, SLOT) && !mod_working());
    assert(park(0) == LS_ACT_OK && s_state == LS_OTA_ST_AVAILABLE && !memcmp(flash[1], tmp, SLOT));
    ota_worker((void *)(intptr_t)JOB_PARK);             /* `ota install park` is no answer to CLEAR */
    assert(s_state == LS_OTA_ST_ASK && s_guest_bad && !restarts && !memcmp(flash[1], tmp, SLOT));
    assert(park(1) == LS_ACT_OK && restarts == 1 && boot == 1 && !memcmp(flash[1], server, server_len));
    SAY("a damaged app is cleared after a second yes, and the update goes in");

    fresh();
    flash[1][700000] ^= 1;
    has_released = true;
    memcpy(released, ((esp_app_desc_t *)(game + 32))->app_elf_sha256, 32);
    assert(mod_probe(NULL) == ESP_OK && library.present && !library.pinned);
    r = run_op(M_PARK);
    assert(r && !strcmp(r, "It fails its check. PARK clears it.") && library.present);
    r = run_op(M_PARK);
    assert(r && !strcmp(r, "Cleared. Slot 2 free.") && !library.present && library.ready);
    SAY("MODULES clears it the same way");

    fresh();
    a_step(NULL, NULL);
    full_at = 600000;
    park(1);
    assert(s_state == LS_OTA_ST_FAILED && !strcmp(s_reason, "park: SD card is full, slot 2 kept"));
    assert(in_slot2() && !on_card() && !left_over() && !restarts);
    SAY("a full card is named, and nothing is left on it");

    /* The card comes out at every point of the save; the slot is only given
       up when the copy had been read back whole. */
    fresh();
    pull_at = 1 << 30;
    card_ops = 0;
    a_step(NULL, NULL);
    park(1);
    const int all = card_ops;
    assert(restarts == 1 && all > 50);
    int kept = 0;
    for (int at = 0; at < all; at += at < 12 || at > all - 12 ? 1 : 7) {
        fresh();
        a_step(NULL, NULL);
        pull_at = at;
        card_ops = 0;
        park(1);
        assert(s_state == LS_OTA_ST_FAILED && !strcmp(s_reason, "park: SD copy failed, slot 2 kept"));
        assert(in_slot2() && !restarts && !mod_working() && ++kept);
    }
    fresh();
    f = fopen(MOD_ROOT "/x-123456789012.bin.0000004d.tmp", "wb");
    fclose(f);
    a_step(NULL, NULL);
    assert(left_over() && park(1) == LS_ACT_OK && restarts == 1 && !left_over());
    printf("ok  the card pulled at %d points keeps slot 2, and the next save clears the parts\n", kept);

    /* LakeShark in slot 2 moves to slot 1, which does not start. */
    fresh();
    memcpy(flash[1], server, SLOT);
    memcpy(flash[0], server, SLOT);
    running = boot = 1;
    in_nvs = on_offer;
    strcpy(in_nvs.notes, "LakeShark is back in slot 1.");
    gave_up = true;
    bool trial = true;
    s_failed[0] = 0;
    boot_state(&trial);
    assert(!trial && !s_failed[0] && s_note_pending && !strcmp(s_note_title, "MODULES") && strstr(s_note, "still in slot 2"));
    memcpy(flash[0], old_home, SLOT);                   /* another build that did not start is still named */
    s_note_pending = false;
    boot_state(&trial);
    assert(!strcmp(s_failed, "3.6.0-g1") && !s_note_pending);
    in_nvs = on_offer;
    strcpy(in_nvs.notes, "New here");
    gave_up = false;
    boot_state(&trial);
    assert(s_note_pending && !strcmp(s_note, "New here") && !strcmp(s_note_title, "UPDATED"));
    SAY("a move that did not start is not called a failed update");
    return 0;
}
'''

parts = {
    '@VARS@': cut(ota, 'enum { JOB_CHECK', 'static const char *running_build')
              + 'static const char *running_build(void) { return "3.7.0-rc2-g2"; }\n'
              + cut(ota, 'static void fail(const char *why)', '/* ----'),
    '@SLOTS@': cut(ota, 'typedef struct {\n    const esp_partition_t *part;', '/* One attempt at the image'),
    '@DOWNLOAD@': cut(ota, '/* One attempt at the image', '#if LS_HAS_NATIVE_GUESTS\nstatic bool guest_waits'),
    '@INSTALL@': cut(ota, '#if LS_HAS_NATIVE_GUESTS\nstatic bool guest_waits', '/* ------------------------------------------------------------- the worker'),
    '@WORKER@': cut(ota, 'static void ota_worker', 'typedef enum { JOB_STARTED'),
    '@ACTIONS@': cut(ota, 'static ls_act_status_t a_step', '#include "tui/ls_icons.h"').replace('#if LS_HAS_NATIVE_GUESTS\n', ''),
    '@BOOT@': cut(ota, 'static void notes_take(bool', '/* NULL puts the default') + cut(ota, 'static esp_err_t boot_state', '/* -----'),
    '@STORE@': store[store.index('#define MOD_ROOT'):].replace('"/sdcard/modules"', '"sd/modules"'),
}
src = SRC
for k, v in parts.items():
    assert src.count(k) == 1
    src = src.replace(k, v)

with tempfile.TemporaryDirectory() as td:
    f = Path(td)/'park.c'
    f.write_text(src, encoding='utf8')
    exe = f.with_suffix('.exe')
    subprocess.run([os.environ.get('CC', 'gcc'), '-std=gnu11', '-O1', '-g', '-Wall', '-Wno-unused-function', '-Wno-unused-variable',
                    '-Wno-format-truncation', '-I', str(fw/'components/lakeshark/core'), str(f), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, cwd=td)
