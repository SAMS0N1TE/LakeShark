#include "ls_chandb_board.h"
#include "ls_test.h"
#include "ls_chandb.h"
#include "ls_decoded.h"
#include "ls_location.h"
#include "ls_nvs_safe.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "nvs.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { printf("FAIL line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

static ls_loc_src_t position = LS_LOC_SRC_LIVE;
static double latitude = 40;
static unsigned fix_reads;
static scan_channel_t saved[8];
static int saved_n;

ls_loc_src_t ls_location_here(double *lat, double *lon)
{
    ++fix_reads;
    if (position == LS_LOC_SRC_NONE) return position;
    *lat = latitude;
    *lon = -74;
    return position;
}

float ls_location_km(double a, double b, double c, double d)
{
    return (float)(111.195 * hypot(a - c, (b - d) * cos(a * 0.0174533)));
}

bool scan_sd_name(const char *name) { return true; }
bool scan_sd_available(void) { return true; }
int scan_sd_read(const char *name, scan_channel_t *rows) { return -1; }
bool scan_sd_write(const char *name, const scan_channel_t *rows, int n)
{
    if (strcmp(name, "active") || n > 8) return false;
    memcpy(saved, rows, n * sizeof(*rows));
    saved_n = n;
    return true;
}

esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *h) { *h = 1; return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *data, size_t *n) { return ESP_FAIL; }
esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t n) { return ESP_FAIL; }
esp_err_t nvs_commit(nvs_handle_t h) { return ESP_FAIL; }
esp_err_t ls_nvs_call(ls_nvs_fn_t fn, void *ctx, unsigned stack) { return ESP_FAIL; }

static void publish(unsigned kind, uint32_t hz, uint32_t id, const char *from, const char *source)
{
    ls_decoded_t d = { .kind = kind, .freq_hz = hz, .address = id, .has_pos = true, .lat = -40 };
    snprintf(d.from, sizeof(d.from), "%s", from);
    snprintf(d.source, sizeof(d.source), "%s", source);
    ls_decoded_publish(&d);
}

static int row_at(uint32_t hz, ls_chan_t *r)
{
    return ls_chandb_at(hz, 0, false, 0, 0, 0, r, 1);
}

static int console_suite(void)
{
    char *clear[] = {"chandb", "clear", "yes"};
    char *load[] = {"chandb", "import", "chandb-board-input.csv"};
    char *gone[] = {"chandb", "export", "chandb-board-output.csv"};
    char *bad[] = {"chandb", "import", "../chandb-board-input.csv"};
    char *list[] = {"chandb", "list", "1"}, *near[] = {"chandb", "near", "30"};
    char *scan[] = {"chandb", "scan"}, *save[] = {"chandb", "save"};
    ls_chan_t r;
    CHECK(row_at(460000000, &r));
    CHECK(ls_chandb_command(3, clear) == 0 && !ls_chandb_count());
    FILE *f = fopen(LS_CHANDB_CARD_ROOT "/chandb-board-input.csv", "wb");
    CHECK(f);
    fputs("Location,Frequency,Name,Mode,Duplex\n", f);
    for (int i = 0; i < 120; ++i)
        fprintf(f, "%d,%.3f,Station %d,WFM,\n", i, 88.1 + i * 0.02, i);
    CHECK(fclose(f) == 0);
    CHECK(ls_chandb_command(3, load) == 0 && ls_chandb_count() == 120);
    CHECK(ls_chandb_command(3, gone) != 0 && ls_chandb_command(3, bad) != 0);
    CHECK(ls_chandb_command(3, load) == 0 && ls_chandb_count() == 120);
    CHECK(ls_chandb_command(3, list) == 0);
    CHECK(ls_chandb_command(3, near) != 0);
    position = LS_LOC_SRC_LIVE;
    CHECK(ls_chandb_command(3, clear) == 0);
    ls_chan_obs_t o = { .hz = 88100000, .mode = LS_CH_WFM, .source = LS_CHS_USER,
                        .have_pos = true, .lat = 40.1, .lon = -74 };
    ls_chandb_observe(&o);
    o.hz = 88500000; o.lat = 40;
    ls_chandb_observe(&o);
    CHECK(ls_chandb_command(3, near) == 0);
    CHECK(ls_chandb_command(2, scan) == 0 && saved_n == 2 && saved[0].mode == SCAN_MODE_WFM);
    CHECK(ls_chandb_command(2, save) == 0 && !ls_chandb_dirty());
    CHECK(remove(LS_CHANDB_CARD_ROOT "/chandb-board-input.csv") == 0);
    puts("PASS console import, re-import, refused paths, proximity and WFM scan");
    return 0;
}

static int board_suite(void)
{
    ls_shim_time_set(0);
    publish(LS_DECODED_ADSB, 0, 1, "", "");
    CHECK(!fix_reads && !ls_chandb_count());
    CHECK(ls_chandb_init());
    ls_chandb_clear();
    ls_chan_obs_t persisted = { .hz = 123000000, .mode = LS_CH_AM, .source = LS_CHS_USER };
    CHECK(ls_chandb_observe(&persisted) && ls_chandb_save());
    ls_chandb_clear();
    ls_chandb_board_start();
    CHECK(ls_chandb_count() == 1 && !ls_chandb_dirty());
    ls_chandb_clear();
    ls_chandb_board_start();
    CHECK(!ls_chandb_count());
    puts("PASS boot load and repeated mount");
    static const struct {
        uint16_t kind;
        uint8_t mode;
        bool id;
        const char *from, *source;
    } cases[] = {
        {LS_DECODED_PAGE, LS_CH_POCSAG, true, "POCSAG", ""},
        {LS_DECODED_PAGE, LS_CH_FLEX, true, "FLEX", ""},
        {LS_DECODED_APRS, LS_CH_APRS, false, "N0CALL", ""},
        {LS_DECODED_AIS, LS_CH_AIS, true, "ship", ""},
        {LS_DECODED_MESH, LS_CH_MESHCORE, false, "sender", ""},
        {LS_DECODED_MESH, LS_CH_MESHTASTIC, false, "sender", "app.meshtastic"},
        {LS_DECODED_MESH, LS_CH_MESHTASTIC, false, "Meshtastic", ""},
        {LS_DECODED_P25, LS_CH_P25, true, "TG 97", ""},
        {LS_DECODED_ACARS, LS_CH_ACARS, false, "", ""},
        {LS_DECODED_LORA, LS_CH_LORA, false, "", ""}
    };
    ls_chan_t r;
    unsigned allocations = ls_shim_heap_call_count();
    for (unsigned i = 0; i < sizeof(cases)/sizeof(*cases); ++i) {
        uint32_t hz = 150000000 + i * 25000;
        publish(cases[i].kind, hz, 97, cases[i].from, cases[i].source);
        CHECK(row_at(hz, &r) && r.mode == cases[i].mode && r.source == LS_CHS_DECODER);
        CHECK(r.n_ids == cases[i].id && (!r.n_ids || r.ids[0] == 97));
        CHECK(r.lat_e5 == 4000000 && r.lon_e5 == -7400000);
    }
    publish(LS_DECODED_ADSB, 0, 0xabcd, "", "");
    CHECK(row_at(1090000000, &r) && r.mode == LS_CH_ADSB && r.ids[0] == 0xabcd);
    unsigned before = fix_reads;
    ls_shim_time_advance(9999999);
    publish(LS_DECODED_ADSB, 0, 0xabcd, "", "");
    CHECK(fix_reads == before);
    publish(LS_DECODED_ADSB, 0, 0xabce, "", "");
    ls_shim_time_advance(1);
    publish(LS_DECODED_ADSB, 0, 0xabcd, "", "");
    CHECK(row_at(1090000000, &r) && r.hits == 3 && r.n_ids == 2 && r.ids[0] == 0xabcd);
    uint32_t rev = ls_chandb_rev();
    publish(LS_DECODED_ADSB, 0, 55, "", "sim");
    publish(LS_DECODED_LORA, 0, 0, "", "");
    publish(LS_DECODED_TEXT, 150000000, 0, "", "");
    publish(LS_DECODED_PAGE, 150000000, 0, "unknown", "");
    CHECK(ls_chandb_rev() == rev && ls_shim_heap_call_count() == allocations);
    puts("PASS decoded kinds, receiver position, zero frequency, sim and burst filtering");
    ls_chandb_clear();
    ls_chandb_board_p25(851000000, 0x314, 0xabcde, 0x154, -1, -1);
    CHECK(row_at(851000000, &r) && r.have == (LS_CHO_NAC | LS_CHO_WACN | LS_CHO_SYSID));
    ls_chandb_board_p25(851000000, 0x314, -1, 0x154, 0, 6);
    ls_chandb_board_p25(851000000, 0x314, -1, 0x154, 0, 6);
    CHECK(row_at(851000000, &r) && r.hits == 2 && (r.have & LS_CHO_SITE));
    CHECK(r.nac == 0x314 && r.wacn == 0xabcde && r.sysid == 0x154 && !r.rfss && r.site == 6);
    ls_chandb_board_dmr(460000000, 0, 0);
    CHECK(row_at(460000000, &r) && r.have == LS_CHO_CC && r.cc == 0);
    ls_chandb_board_dmr(460000000, 3, 9876);
    ls_chandb_board_dmr(460000000, 3, 9876);
    CHECK(row_at(460000000, &r) && r.hits == 2 && r.cc == 3 && r.ids[0] == 9876);
    puts("PASS confirmed P25 and DMR identities, including partial and zero values");
    latitude = 42;
    ls_chandb_board_dmr(450000000, 4, 17);
    latitude = 40;
    scan_channels_init();
    char *scan[] = {"chandb", "scan"};
    CHECK(ls_chandb_command(2, scan) == 0 && scan_channels_count() == 2 && saved_n == 2);
    CHECK(scan_channel_find_freq(851000000) >= 0 && scan_channel_find_freq(460000000) >= 0);
    CHECK(scan_channel_get(scan_channel_find_freq(851000000))->mode == SCAN_MODE_P25);
    position = LS_LOC_SRC_LAST;
    CHECK(ls_chandb_command(2, scan) == 0 && saved_n == 3 && scan_channel_find_freq(450000000) >= 0);
    puts("PASS scan command through active list replacement with and without position");
    ls_shim_time_set(59999999);
    ls_chandb_board_tick();
    CHECK(ls_chandb_dirty());
    ls_shim_time_set(60000000);
    ls_chandb_board_tick();
    CHECK(!ls_chandb_dirty());
    ls_chandb_board_dmr(470000000, 2, 2);
    ls_shim_time_set(119999999);
    ls_chandb_board_tick();
    CHECK(ls_chandb_dirty());
    CHECK(ls_chandb_board_save() && !ls_chandb_dirty());
    ls_chandb_board_dmr(470000000, 2, 3);
    ls_shim_time_set(120000000);
    ls_chandb_board_tick();
    CHECK(ls_chandb_dirty());
    puts("PASS dirty save cadence and forced save");
    position = LS_LOC_SRC_NONE;
    CHECK(console_suite() == 0);
    CHECK(remove(LS_CHANDB_PATH) == 0);
    return 0;
}

LS_CASE(learned_channels_on_board)
{
    LS_CHECK(board_suite() == 0);
}
