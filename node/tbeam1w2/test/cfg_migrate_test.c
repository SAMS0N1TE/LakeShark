/* The UI config grew: v4 (fw 0.6.0) has ten apps and BUG HUNT's settings,
 * v5 eleven with DRONES. A v3 blob (fw 0.5.0) or a v4 one must come back with
 * every setting kept, BUG HUNT after WARDRIVE and DRONES after BUG HUNT in
 * the menu (wherever those were moved to), and be saved as v6 once. A v5
 * blob expands in memory and stays on flash until a setting changes.
 * Built with node_cfg.c alone by run_cfg_migrate_test.py. */
#include "node_cfg.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, msg) do { if(!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); fails++; } } while(0)

/* the v3 layout, as fw 0.5.0 wrote it */
typedef struct {
    uint8_t ver;
    uint8_t last_app, boot_to;
    uint8_t last_mode[9];
    uint8_t order[9];
    uint16_t hidden;
    uint8_t fav[CFG_FAVS];
    uint8_t keymap[CFG_KEYS];
    uint8_t bright;
    uint32_t sub_hz;
    uint8_t sub_span, sub_thr, sub_wthr, sub_win, sub_gain, sub_rate, sub_lock;
    uint32_t scan_hz[CFG_SCAN];
    uint8_t n_presets;
    uint32_t presets[CFG_PRESETS];
    uint8_t mesh_preset, mesh_sort;
    uint32_t mesh_hz;
    uint8_t ble_ch, zb_ch, s24_span, s24_sort;
    uint8_t wd_sort, wd_filter;
    uint8_t gps_track, gps_units;
} v3_t;

/* the v4 layout, as fw 0.6.0 wrote it */
typedef struct {
    uint8_t ver;
    uint8_t last_app, boot_to;
    uint8_t last_mode[10];
    uint8_t order[10];
    uint16_t hidden;
    uint8_t fav[CFG_FAVS];
    uint8_t keymap[CFG_KEYS];
    uint8_t bright;
    uint32_t sub_hz;
    uint8_t sub_span, sub_thr, sub_wthr, sub_win, sub_gain, sub_rate, sub_lock;
    uint32_t scan_hz[CFG_SCAN];
    uint8_t n_presets;
    uint32_t presets[CFG_PRESETS];
    uint8_t mesh_preset, mesh_sort;
    uint32_t mesh_hz;
    uint8_t ble_ch, zb_ch, s24_span, s24_sort;
    uint8_t wd_sort, wd_filter;
    uint8_t gps_track, gps_units;
    uint8_t bh_mode, bh_room, bh_car, bh_region, bh_no24;
} v4_t;

/* one stored "cfg" blob; NVS returns it only when asked for its exact size */
static uint8_t blob[512];
static size_t blob_n;
static unsigned saves;
static uint8_t saved[512];
bool cfg_nv_load(const char *key, void *p, size_t n)
{
    if(strcmp(key, "cfg") || !blob_n || n != blob_n) return false;
    memcpy(p, blob, n);
    return true;
}
void cfg_nv_save(const char *key, const void *p, size_t n)
{
    if(!strcmp(key, "cfg")) { saves++; memcpy(saved, p, n); }
}

static void put_v3(const uint8_t order[9])
{
    v3_t o;
    memset(&o, 0, sizeof(o));
    o.ver = 3; o.last_app = 4; o.boot_to = 1;
    for(int i = 0; i < 9; i++) { o.last_mode[i] = (uint8_t)(i % 3); o.order[i] = order[i]; }
    o.hidden = 1u << 5;
    o.fav[0] = 7; o.fav[1] = 3; o.fav[2] = 12; o.fav[3] = 0;
    for(int i = 0; i < CFG_KEYS; i++) o.keymap[i] = (uint8_t)((i * 5) % KF_N);
    o.bright = 3; o.sub_hz = 315000000u;
    o.sub_span = 2; o.sub_thr = 9; o.sub_wthr = 11; o.sub_win = 4; o.sub_gain = 1; o.sub_rate = 2; o.sub_lock = 1;
    for(int i = 0; i < CFG_SCAN; i++) o.scan_hz[i] = 300000000u + (uint32_t)i * 1000u;
    o.n_presets = 3; o.presets[0] = 1; o.presets[1] = 2; o.presets[2] = 433920000u;
    o.mesh_preset = 7; o.mesh_sort = 2; o.mesh_hz = 910525000u;
    o.ble_ch = 2; o.zb_ch = 15; o.s24_span = 1; o.s24_sort = 2;
    o.wd_sort = 1; o.wd_filter = 2; o.gps_track = 3; o.gps_units = 1;
    memcpy(blob, &o, sizeof(o));
    blob_n = sizeof(o);
}

static void put_v4(const uint8_t order[10])
{
    v4_t o;
    memset(&o, 0, sizeof(o));
    put_v3(order);   /* the shared fields, then widened */
    v3_t t;
    memcpy(&t, blob, sizeof(t));
    o.ver = 4; o.last_app = t.last_app; o.boot_to = t.boot_to;
    for(int i = 0; i < 9; i++) o.last_mode[i] = t.last_mode[i];
    o.last_mode[9] = 2;
    memcpy(o.order, order, 10);
    o.hidden = t.hidden; memcpy(o.fav, t.fav, sizeof(o.fav)); memcpy(o.keymap, t.keymap, sizeof(o.keymap));
    o.bright = t.bright; o.sub_hz = t.sub_hz;
    o.sub_span = t.sub_span; o.sub_thr = t.sub_thr; o.sub_wthr = t.sub_wthr; o.sub_win = t.sub_win;
    o.sub_gain = t.sub_gain; o.sub_rate = t.sub_rate; o.sub_lock = t.sub_lock;
    memcpy(o.scan_hz, t.scan_hz, sizeof(o.scan_hz));
    o.n_presets = t.n_presets; memcpy(o.presets, t.presets, sizeof(o.presets));
    o.mesh_preset = t.mesh_preset; o.mesh_sort = t.mesh_sort; o.mesh_hz = t.mesh_hz;
    o.ble_ch = t.ble_ch; o.zb_ch = t.zb_ch; o.s24_span = t.s24_span; o.s24_sort = t.s24_sort;
    o.wd_sort = t.wd_sort; o.wd_filter = t.wd_filter; o.gps_track = t.gps_track; o.gps_units = t.gps_units;
    o.bh_mode = 1; o.bh_room = 2; o.bh_car = 1; o.bh_region = 2; o.bh_no24 = 1;
    memcpy(blob, &o, sizeof(o));
    blob_n = sizeof(o);
}

static int pos(uint8_t app)
{
    for(int i = 0; i < CFG_APPS; i++) if(CFG.order[i] == app) return i;
    return -1;
}

static void check_kept(void)
{
    CHECK(CFG.ver == CFG_VER, "ver");
    CHECK(CFG.last_app == 4 && CFG.boot_to == 1, "last app, boot to");
    for(int i = 0; i < 9; i++) CHECK(CFG.last_mode[i] == i % 3, "last mode");
    CHECK(CFG.hidden == 1u << 5, "hidden");
    CHECK(CFG.fav[0] == 7 && CFG.fav[1] == 3 && CFG.fav[2] == 12 && CFG.fav[3] == 0, "favourites");
    for(int i = 0; i < CFG_KEYS; i++) CHECK(CFG.keymap[i] == (i * 5) % KF_N, "key map");
    CHECK(CFG.bright == 3 && CFG.sub_hz == 315000000u, "bright, sub hz");
    CHECK(CFG.sub_span == 2 && CFG.sub_thr == 9 && CFG.sub_wthr == 11 && CFG.sub_win == 4 && CFG.sub_gain == 1 &&
              CFG.sub_rate == 2 && CFG.sub_lock == 1, "sub-GHz rows");
    for(int i = 0; i < CFG_SCAN; i++) CHECK(CFG.scan_hz[i] == 300000000u + (uint32_t)i * 1000u, "scan list");
    CHECK(CFG.n_presets == 3 && CFG.presets[2] == 433920000u, "presets");
    CHECK(CFG.mesh_preset == 7 && CFG.mesh_sort == 2 && CFG.mesh_hz == 910525000u, "mesh");
    CHECK(CFG.ble_ch == 2 && CFG.zb_ch == 15 && CFG.s24_span == 1 && CFG.s24_sort == 2, "2.4");
    CHECK(CFG.wd_sort == 1 && CFG.wd_filter == 2 && CFG.gps_track == 3 && CFG.gps_units == 1, "wardrive, gps");
    CHECK(CFG.dr_alert == 1 && CFG.dr_sort == 0, "DRONES defaults");
    uint16_t seen = 0;
    for(int i = 0; i < CFG_APPS; i++) seen |= (uint16_t)(1u << CFG.order[i]);
    CHECK(seen == (1u << CFG_APPS) - 1, "order holds every app once");
}

int main(void)
{
    /* v3: the default order, as fw 0.5.0 shipped it */
    static const uint8_t def[9] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    put_v3(def);
    saves = 0;
    cfg_load();
    check_kept();
    CHECK(CFG.bh_room == 1 && CFG.bh_mode == 0 && CFG.bh_no24 == 0, "v3: BUG HUNT defaults");
    CHECK(pos(9) == pos(3) + 1 && pos(10) == pos(9) + 1, "v3: BUG HUNT after WARDRIVE, DRONES after it");
    CHECK(cfg_dirty(), "migrated config waits to be saved");
    cfg_tick(1000, true);
    cfg_tick(5000, true);
    CHECK(saves == 1 && saved[0] == CFG_VER, "saved once, as v6");

    /* v3, a reordered menu: WARDRIVE moved to the end, LOG first */
    static const uint8_t moved[9] = {7, 0, 1, 2, 4, 5, 6, 8, 3};
    put_v3(moved);
    cfg_load();
    check_kept();
    CHECK(CFG.order[0] == 7 && pos(3) == 10 && pos(9) == 11 && pos(10) == 12,
          "v3: BUG HUNT, DRONES follow WARDRIVE at the end");

    /* v4 with its BUG HUNT settings, BUG HUNT moved to the front */
    static const uint8_t v4o[10] = {9, 0, 1, 2, 3, 4, 5, 6, 7, 8};
    put_v4(v4o);
    saves = 0;
    cfg_load();
    check_kept();
    CHECK(CFG.last_mode[9] == 2, "v4: BUG HUNT's last mode");
    CHECK(CFG.bh_mode == 1 && CFG.bh_room == 2 && CFG.bh_car == 1 && CFG.bh_region == 2 && CFG.bh_no24 == 1,
          "v4: BUG HUNT settings kept");
    CHECK(CFG.order[0] == 9 && CFG.order[1] == 10 && CFG.order[2] == 0 && CFG.order[12] == 8, "v4: DRONES after BUG HUNT");
    CHECK(cfg_dirty(), "v4: waits to be saved");
    cfg_tick(1000, true);
    cfg_tick(5000, true);
    CHECK(saves == 1 && saved[0] == CFG_VER, "v4: saved once, as v6");

    /* The v6 just saved loads as it is. */
    memcpy(blob, saved, sizeof(ui_cfg_t));
    blob_n = sizeof(ui_cfg_t);
    cfg_load();
    CHECK(CFG.ver == CFG_VER && CFG.sub_hz == 315000000u && CFG.order[1] == 10 && CFG.bh_region == 2, "v6 loads");
    CHECK(!cfg_dirty(), "v6: nothing to save");

    /* An old untouched fixed center gets the new hop default. */
    ui_cfg_t rx = CFG;
    rx.meter_band = METER_LEGACY;
    rx.meter_hz = METER_CENTER;
    rx.pager_plan = PAGER_LIST;
    memcpy(blob, &rx, sizeof(rx));
    cfg_load();
    CHECK(CFG.meter_band == METER_HOP && CFG.pager_plan == PAGER_LIST, "v6: default center upgrades, custom pager plan stays");
    CHECK(!cfg_dirty(), "v6 receiver defaults take effect in RAM");
    rx.meter_hz = METER_CENTER + 1000000u;
    memcpy(blob, &rx, sizeof(rx));
    cfg_load();
    CHECK(CFG.meter_band == METER_FIXED && CFG.meter_hz == rx.meter_hz, "v6: custom meter center stays");
    rx.meter_band = METER_FIXED;
    rx.meter_hz = METER_CENTER;
    rx.pager_plan = PAGER_US_LIST;
    memcpy(blob, &rx, sizeof(rx));
    cfg_load();
    CHECK(CFG.meter_band == METER_FIXED && CFG.pager_plan == PAGER_US_LIST, "new meter choice and combined pager plan stay");

    /* v5 layout from 0.13, with reordered/hidden apps and a custom setting. */
    memset(blob, 0, sizeof(blob));
    blob_n = 172;
    blob[0] = 5; blob[1] = 10; blob[2] = 1; blob[13] = 1;
    static const uint8_t order5[] = {7, 10, 5, 4, 0, 1, 2, 3, 6, 8, 9};
    memcpy(blob + 14, order5, sizeof(order5));
    blob[26] = 1u << 5;
    const uint32_t sub = 433610000u;
    memcpy(blob + 44, &sub, sizeof(sub));
    cfg_load();
    CHECK(CFG.last_app == 10 && CFG.boot_to == 1 && CFG.last_mode[10] == 1 && CFG.hidden == 1u << 5, "v5 navigation preserved");
    CHECK(CFG.sub_hz == sub && pos(11) == pos(0) + 1 && pos(12) == pos(11) + 1, "v5 setting and order preserved");
    CHECK(CFG.meter_band == METER_HOP && CFG.meter_hz == METER_CENTER &&
          CFG.pager_hz[0] == pager_us_hz[0], "v5 gets receiver defaults");
    CHECK(!cfg_dirty(), "v5 is kept on flash until a user change");
    cfg_mark(CFGD_MAIN, 6000);
    cfg_flush();
    CHECK(saved[0] == CFG_VER, "v5 upgrades on a user change");

    /* nothing stored, or a blob of another size: defaults */
    blob_n = 0;
    cfg_load();
    CHECK(CFG.ver == CFG_VER && CFG.sub_hz == 433920000u, "defaults");
    CHECK(pos(9) == pos(3) + 1 && pos(10) == pos(9) + 1, "default order: BUG HUNT, DRONES after WARDRIVE");
    CHECK(!cfg_dirty(), "defaults: nothing to save");

    printf(fails ? "cfg_migrate_test: %d failed\n" : "cfg_migrate_test: ok\n", fails);
    return fails != 0;
}
