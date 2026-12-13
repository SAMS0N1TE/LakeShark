#include "node_cfg.h"
#include "watch_core.h"
#include "node_sound.h"
#include <string.h>

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
static portMUX_TYPE cfg_mux = portMUX_INITIALIZER_UNLOCKED;
#define CFG_LOCK() portENTER_CRITICAL(&cfg_mux)
#define CFG_UNLOCK() portEXIT_CRITICAL(&cfg_mux)
#else
#define CFG_LOCK() ((void)0)
#define CFG_UNLOCK() ((void)0)
#endif

ui_cfg_t CFG;
cfg_sig_t CFG_SIG[CFG_SAVED];
unsigned CFG_SIG_N;
cfg_wpt_t CFG_WP[CFG_WPT];
unsigned CFG_WP_N;

static volatile unsigned dirty;
static uint32_t dirty_t, idle_t;
static uint8_t watch_flags;
static uint8_t sound_flags;

unsigned cfg_watch(void) { return __atomic_load_n(&watch_flags, __ATOMIC_RELAXED); }
unsigned cfg_sound(void) { return __atomic_load_n(&sound_flags, __ATOMIC_RELAXED); }

void cfg_sound_set(unsigned value, uint32_t now)
{
    __atomic_store_n(&sound_flags, (uint8_t)(value & 15u), __ATOMIC_RELAXED);
    cfg_mark(CFGD_SOUND, now);
}

void cfg_watch_toggle(unsigned flag, uint32_t now)
{
    __atomic_fetch_xor(&watch_flags, (uint8_t)flag, __ATOMIC_RELAXED);
    cfg_mark(CFGD_WATCH, now);
}

/* The US priority list and the opt-in VHF preset are separate plans. */
const uint32_t pager_us_hz[PAGER_PLAN_N] = {
    929612500, 931937500, 929937500, 931312500, 931887500,
    152240000, 152840000, 158100000, 158700000,
    467750000, 457575000, 462750000, 462775000
};
const unsigned pager_rates[3] = {512, 1200, 2400};
bool pager_hz_ok(uint32_t hz)
{
    return hz >= 150000000u && hz <= 960000000u;
}

const char *pager_plan_label(void)
{
    static const char *const labels[] = {"US PLAN", "SCAN LIST", "US + LIST", "VHF 152.6000"};
    return labels[CFG.pager_plan];
}

static const uint32_t PRESET_DEF[] = {300000000u, 303875000u, 310000000u, 315000000u, 318000000u, 345000000u,
                                      390000000u, 418000000u, 433420000u, 433920000u, 434420000u, 868350000u,
                                      915000000u};

void cfg_keys_default(void)
{
    static const uint8_t K[CFG_KEYS] = {KF_UP, KF_DOWN, KF_LEFT, KF_RIGHT, KF_BACK, KF_STOP, KF_CFG, KF_SCREEN, KF_CFG};
    memcpy(CFG.keymap, K, sizeof(K));
}

void cfg_defaults(void)
{
    memset(&CFG, 0, sizeof(CFG));
    __atomic_store_n(&watch_flags, WATCH_ALERTS, __ATOMIC_RELAXED);
    __atomic_store_n(&sound_flags, SOUND_DEFAULT, __ATOMIC_RELAXED);
    CFG.ver = CFG_VER;
    CFG.last_app = 0xFF;
    static const uint8_t ORDER[CFG_APPS] = {0, 11, 12, 1, 2, 3, 9, 10, 4, 5, 6, 7, 8};
    memcpy(CFG.order, ORDER, sizeof(ORDER));
    CFG.bh_room = 1;   /* 4 min */
    CFG.dr_alert = 1;
    CFG.pager_hz[0] = pager_us_hz[0];
    CFG.meter_band = METER_HOP;
    CFG.meter_hz = METER_CENTER;
    CFG.fav[0] = 1; CFG.fav[1] = 2; CFG.fav[2] = 6; CFG.fav[3] = 11;
    cfg_keys_default();
    CFG.bright = 2;
    CFG.sub_hz = 433920000u;
    CFG.sub_thr = 5; CFG.sub_wthr = 8;
    CFG.scan_hz[0] = 433920000u; CFG.scan_hz[1] = 315000000u; CFG.scan_hz[2] = 345000000u; CFG.scan_hz[3] = 390000000u;
    CFG.n_presets = (uint8_t)(sizeof(PRESET_DEF) / sizeof(PRESET_DEF[0]));
    memcpy(CFG.presets, PRESET_DEF, sizeof(PRESET_DEF));
    CFG.ble_ch = 0;
    CFG.zb_ch = 0;
}

/* Older layouts, read field by field so an update keeps the key map,
 * presets and menu. v3 (fw 0.5.0): nine apps. v4 (fw 0.6.0): ten, BUG HUNT
 * (app 9) and its settings. v5 adds DRONES (app 10). New apps join the menu
 * right after the one they are placed behind, wherever that was moved to. */
#define CFG_OLD_BODY(N)                                     \
    uint8_t ver;                                            \
    uint8_t last_app, boot_to;                              \
    uint8_t last_mode[N];                                   \
    uint8_t order[N];                                       \
    uint16_t hidden;                                        \
    uint8_t fav[CFG_FAVS];                                  \
    uint8_t keymap[CFG_KEYS];                               \
    uint8_t bright;                                         \
    uint32_t sub_hz;                                        \
    uint8_t sub_span, sub_thr, sub_wthr, sub_win, sub_gain, sub_rate, sub_lock; \
    uint32_t scan_hz[CFG_SCAN];                             \
    uint8_t n_presets;                                      \
    uint32_t presets[CFG_PRESETS];                          \
    uint8_t mesh_preset, mesh_sort;                         \
    uint32_t mesh_hz;                                       \
    uint8_t ble_ch, zb_ch, s24_span, s24_sort;              \
    uint8_t wd_sort, wd_filter;                             \
    uint8_t gps_track, gps_units;
typedef struct { CFG_OLD_BODY(9) } ui_cfg_v3_t;
typedef struct { CFG_OLD_BODY(10) uint8_t bh_mode, bh_room, bh_car, bh_region, bh_no24; } ui_cfg_v4_t;
typedef struct { CFG_OLD_BODY(11) uint8_t bh_mode, bh_room, bh_car, bh_region, bh_no24, dr_sort, dr_alert; } ui_cfg_v5_t;

/* the fields every layout has; the menu order is done apart */
#define CFG_COPY_COMMON(o)                                                                                   \
    do {                                                                                                     \
        CFG.last_app = (o)->last_app; CFG.boot_to = (o)->boot_to;                                            \
        memcpy(CFG.last_mode, (o)->last_mode, sizeof((o)->last_mode));                                       \
        CFG.hidden = (o)->hidden;                                                                            \
        memcpy(CFG.fav, (o)->fav, sizeof(CFG.fav));                                                          \
        memcpy(CFG.keymap, (o)->keymap, sizeof(CFG.keymap));                                                 \
        CFG.bright = (o)->bright;                                                                            \
        CFG.sub_hz = (o)->sub_hz;                                                                            \
        CFG.sub_span = (o)->sub_span; CFG.sub_thr = (o)->sub_thr; CFG.sub_wthr = (o)->sub_wthr;              \
        CFG.sub_win = (o)->sub_win; CFG.sub_gain = (o)->sub_gain; CFG.sub_rate = (o)->sub_rate;              \
        CFG.sub_lock = (o)->sub_lock;                                                                        \
        memcpy(CFG.scan_hz, (o)->scan_hz, sizeof(CFG.scan_hz));                                              \
        CFG.n_presets = (o)->n_presets;                                                                      \
        memcpy(CFG.presets, (o)->presets, sizeof(CFG.presets));                                              \
        CFG.mesh_preset = (o)->mesh_preset; CFG.mesh_sort = (o)->mesh_sort; CFG.mesh_hz = (o)->mesh_hz;      \
        CFG.ble_ch = (o)->ble_ch; CFG.zb_ch = (o)->zb_ch; CFG.s24_span = (o)->s24_span;                      \
        CFG.s24_sort = (o)->s24_sort;                                                                        \
        CFG.wd_sort = (o)->wd_sort; CFG.wd_filter = (o)->wd_filter;                                          \
        CFG.gps_track = (o)->gps_track; CFG.gps_units = (o)->gps_units;                                      \
    } while(0)

/* CFG.order holds n apps; put app right after `after` (at the end if absent) */
static int order_insert(int n, uint8_t after, uint8_t app)
{
    int at = n;
    for(int i = 0; i < n; i++) if(CFG.order[i] == after) { at = i + 1; break; }
    memmove(CFG.order + at + 1, CFG.order + at, (size_t)(n - at));
    CFG.order[at] = app;
    return n + 1;
}

static void insert_receive_apps(int n)
{
    order_insert(order_insert(n, 0, 11), 11, 12);
}

static void cfg_from_v3(const ui_cfg_v3_t *o)
{
    CFG_COPY_COMMON(o);
    memcpy(CFG.order, o->order, 9);
    insert_receive_apps(order_insert(order_insert(9, 3, 9), 9, 10));
}

static void cfg_from_v4(const ui_cfg_v4_t *o)
{
    CFG_COPY_COMMON(o);
    CFG.bh_mode = o->bh_mode; CFG.bh_room = o->bh_room; CFG.bh_car = o->bh_car;
    CFG.bh_region = o->bh_region; CFG.bh_no24 = o->bh_no24;
    memcpy(CFG.order, o->order, 10);
    insert_receive_apps(order_insert(10, 9, 10));
}

static void cfg_from_v5(const ui_cfg_v5_t *o)
{
    CFG_COPY_COMMON(o);
    CFG.bh_mode = o->bh_mode; CFG.bh_room = o->bh_room; CFG.bh_car = o->bh_car;
    CFG.bh_region = o->bh_region; CFG.bh_no24 = o->bh_no24;
    CFG.dr_sort = o->dr_sort; CFG.dr_alert = o->dr_alert;
    memcpy(CFG.order, o->order, 11);
    insert_receive_apps(11);
}

void cfg_load(void)
{
    cfg_defaults();
    uint8_t watch;
    if(cfg_nv_load("wd_watch", &watch, sizeof(watch)))
        __atomic_store_n(&watch_flags, watch & (WATCH_ALERTS | WATCH_QUIET), __ATOMIC_RELAXED);
    uint8_t sound;
    if(cfg_nv_load("sound", &sound, sizeof(sound)) && sound <= 15)
        __atomic_store_n(&sound_flags, sound, __ATOMIC_RELAXED);
    ui_cfg_t c;
    ui_cfg_v5_t c5;
    ui_cfg_v4_t c4;
    ui_cfg_v3_t c3;
    bool migrated = false;
    if(cfg_nv_load("cfg", &c, sizeof(c)) && c.ver == CFG_VER) CFG = c;
    /* Keep the installed blob on app-only update until the next user save. */
    else if(cfg_nv_load("cfg", &c5, sizeof(c5)) && c5.ver == 5) cfg_from_v5(&c5);
    else if(cfg_nv_load("cfg", &c4, sizeof(c4)) && c4.ver == 4) { cfg_from_v4(&c4); migrated = true; }
    else if(cfg_nv_load("cfg", &c3, sizeof(c3)) && c3.ver == 3) { cfg_from_v3(&c3); migrated = true; }
    if(CFG.pager_plan >= PAGER_PLAN_COUNT) CFG.pager_plan = PAGER_US;
    if(CFG.meter_band == METER_LEGACY)
        CFG.meter_band = CFG.meter_hz == METER_CENTER ? METER_HOP : METER_FIXED;
    if(CFG.n_presets > CFG_PRESETS) CFG.n_presets = CFG_PRESETS;
    uint16_t seen = 0;
    bool ok = true;
    for(int i = 0; i < CFG_APPS; i++) {
        if(CFG.order[i] >= CFG_APPS || (seen >> CFG.order[i] & 1)) ok = false;
        else seen |= (uint16_t)(1u << CFG.order[i]);
    }
    if(!ok) for(int i = 0; i < CFG_APPS; i++) CFG.order[i] = (uint8_t)i;
    for(int i = 0; i < CFG_KEYS; i++) if(CFG.keymap[i] >= KF_N) CFG.keymap[i] = KF_NONE;
    struct { uint8_t n; cfg_sig_t s[CFG_SAVED]; } sb;
    if(cfg_nv_load("sig", &sb, sizeof(sb)) && sb.n <= CFG_SAVED) { CFG_SIG_N = sb.n; memcpy(CFG_SIG, sb.s, sizeof(CFG_SIG)); }
    struct { uint8_t n; cfg_wpt_t w[CFG_WPT]; } wb;
    if(cfg_nv_load("wpt", &wb, sizeof(wb)) && wb.n <= CFG_WPT) { CFG_WP_N = wb.n; memcpy(CFG_WP, wb.w, sizeof(CFG_WP)); }
    dirty = migrated ? CFGD_MAIN : 0;   /* an older config read into this one is saved once the radio is idle */
}

void cfg_mark(unsigned what, uint32_t now) { dirty |= what; dirty_t = now; }
bool cfg_dirty(void) { return dirty != 0; }

void cfg_flush(void)
{
    const unsigned d = dirty;
    if(!d) return;
    dirty = 0;
    if(d & CFGD_WATCH) {
        const uint8_t watch = (uint8_t)cfg_watch();
        cfg_nv_save("wd_watch", &watch, sizeof(watch));
    }
    if(d & CFGD_SOUND) {
        const uint8_t sound = (uint8_t)cfg_sound();
        cfg_nv_save("sound", &sound, sizeof(sound));
    }
    if(d & CFGD_MAIN) {
        static ui_cfg_t c;
        CFG_LOCK();
        c = CFG;
        CFG_UNLOCK();
        cfg_nv_save("cfg", &c, sizeof(c));
    }
    if(d & CFGD_SIG) {
        static struct { uint8_t n; cfg_sig_t s[CFG_SAVED]; } sb;
        CFG_LOCK();
        sb.n = (uint8_t)CFG_SIG_N;
        memcpy(sb.s, CFG_SIG, sizeof(CFG_SIG));
        CFG_UNLOCK();
        cfg_nv_save("sig", &sb, sizeof(sb));
    }
    if(d & CFGD_WPT) {
        static struct { uint8_t n; cfg_wpt_t w[CFG_WPT]; } wb;
        CFG_LOCK();
        wb.n = (uint8_t)CFG_WP_N;
        memcpy(wb.w, CFG_WP, sizeof(CFG_WP));
        CFG_UNLOCK();
        cfg_nv_save("wpt", &wb, sizeof(wb));
    }
}

void cfg_tick(uint32_t now, bool radio_idle)
{
    if(!radio_idle) { idle_t = 0; return; }
    if(!idle_t) idle_t = now ? now : 1;
    if(dirty && now - idle_t >= 1000 && now - dirty_t >= 700) cfg_flush();
}

int cfg_preset_find(uint32_t hz)
{
    for(int i = 0; i < CFG.n_presets; i++) if(CFG.presets[i] == hz) return i;
    return -1;
}
bool cfg_preset_add(uint32_t hz)
{
    if(cfg_preset_find(hz) >= 0) return true;
    if(CFG.n_presets >= CFG_PRESETS) return false;
    CFG_LOCK();
    int k = CFG.n_presets++;
    for(; k > 0 && CFG.presets[k - 1] > hz; k--) CFG.presets[k] = CFG.presets[k - 1];
    CFG.presets[k] = hz;
    CFG_UNLOCK();
    return true;
}
bool cfg_preset_del(uint32_t hz)
{
    const int i = cfg_preset_find(hz);
    if(i < 0 || CFG.n_presets <= 1) return false;
    CFG_LOCK();
    memmove(&CFG.presets[i], &CFG.presets[i + 1], (size_t)(CFG.n_presets - i - 1) * sizeof(CFG.presets[0]));
    CFG.n_presets--;
    CFG_UNLOCK();
    return true;
}

bool cfg_sig_add(const cfg_sig_t *s)
{
    if(CFG_SIG_N >= CFG_SAVED) return false;
    CFG_LOCK();
    CFG_SIG[CFG_SIG_N++] = *s;
    CFG_UNLOCK();
    return true;
}
void cfg_sig_del(unsigned i)
{
    if(i >= CFG_SIG_N) return;
    CFG_LOCK();
    memmove(&CFG_SIG[i], &CFG_SIG[i + 1], (CFG_SIG_N - i - 1) * sizeof(CFG_SIG[0]));
    CFG_SIG_N--;
    CFG_UNLOCK();
}
bool cfg_wpt_add(const cfg_wpt_t *w)
{
    if(CFG_WP_N >= CFG_WPT) return false;
    CFG_LOCK();
    CFG_WP[CFG_WP_N++] = *w;
    CFG_UNLOCK();
    return true;
}
void cfg_wpt_del(unsigned i)
{
    if(i >= CFG_WP_N) return;
    CFG_LOCK();
    memmove(&CFG_WP[i], &CFG_WP[i + 1], (CFG_WP_N - i - 1) * sizeof(CFG_WP[0]));
    CFG_WP_N--;
    CFG_UNLOCK();
}
