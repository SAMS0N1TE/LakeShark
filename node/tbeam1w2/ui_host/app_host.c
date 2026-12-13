/* SD app host render: the node's side of the SDK on the PC (app_host.h). */
#include "node.h"
#include "node_ui.h"
#include "node_ui_int.h"
#include "node_cfg.h"
#include "../sdk/include/napp_core.h"
#include "app_host.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

node_view_t V;
bool link_up(void) { return true; }
bool link_subscribed(void) { return true; }
float node_battery_v(void) { return 7.62f; }
bool cfg_nv_load(const char *k, void *p, size_t n) { (void)k; (void)p; (void)n; return false; }
void cfg_nv_save(const char *k, const void *p, size_t n) { (void)k; (void)p; (void)n; }

static const char *outdir = ".";
static const napp_t *A;
static uint32_t t_ms = 100000;
static unsigned want;
static bool radio_on;
static uint8_t prefs[256];
static unsigned prefs_n;

const napp_t *host_app(void) { return A; }
void napp_register(const napp_t *a) { A = a; }
void host_set_ms(uint32_t ms) { t_ms = ms; }
uint32_t host_ms(void) { return t_ms; }
uint32_t napp_ms(void) { return t_ms; }
int64_t esp_timer_get_time(void) { return (int64_t)t_ms * 1000; }
void napp_sleep_ms(uint32_t ms) { t_ms += ms; }
void *napp_alloc(size_t n) { return calloc(1, n); }
void *napp_mutex_new(void) { return (void *)1; }
void napp_mutex_take(void *m) { (void)m; }
void napp_mutex_give(void *m) { (void)m; }
void napp_mutex_free(void *m) { (void)m; }
bool napp_mutex_take_ms(void *m, unsigned ms) { (void)m; (void)ms; return true; }
void napp_delay_us(unsigned us) { (void)us; }
bool napp_alert_on(void) { return true; }
void napp_ble_listen(bool on) { (void)on; }
uint32_t napp_sub_hz(void) { return 433920000u; }
void napp_ble_adverts(napp_advert_fn fn) { (void)fn; }
bool napp_prefs_load(void *p, unsigned n) { if(n != prefs_n) return false; memcpy(p, prefs, n); return true; }
void napp_prefs_save(const void *p, unsigned n) { if(n <= sizeof(prefs)) { memcpy(prefs, p, n); prefs_n = n; } }
int napp_radio_start(void) { radio_on = true; return 0; }
void napp_radio_stop(void) { radio_on = false; }
bool napp_radio_running(void) { return radio_on; }
void host_radio(bool on) { radio_on = on; }
void napp_next_frame(unsigned ms) { if(!want || ms < want) want = ms ? ms : 1; }
uint8_t *napp_fb(void) { return fb; }
void node_emit(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("emit: "); vprintf(fmt, ap); printf("\n"); va_end(ap); }
void ui_job(const char *cmd, uint32_t now) { (void)now; printf("ui_job %s\n", cmd); }
void oled_screen(const char *n) { (void)n; }
void job_band(bool s) { (void)s; }
void job_frame(unsigned ms) { (void)ms; }
int napp_rssi_open(uint32_t hz) { (void)hz; return 0; }
int napp_rssi_look(uint32_t hz, int *t) { (void)hz; *t = -1000; return 0; }
int napp_rssi_tune(uint32_t hz) { (void)hz; return 0; }
int napp_rssi_now(int *t) { *t = -1000; return 0; }
unsigned napp_radio_errors(void) { return 0; }
int napp_radio_reset(void) { return 0; }
int napp_lr_open(uint32_t hz) { (void)hz; return 0; }
int napp_lr_cmd(uint16_t op, const uint8_t *a, unsigned n) { (void)op; (void)a; (void)n; return 0; }
int napp_lr_get(uint16_t op, uint8_t *o, unsigned n) { (void)op; memset(o, 0, n); return 0; }
int napp_lr_reg(uint32_t a, uint32_t *v, bool w) { (void)a; if(!w) *v = 0; return 0; }
int napp_lr_fifo(uint8_t *b, unsigned n) { if(n) memset(b, 0, n); return 0; }
uint32_t napp_lr_hz(uint32_t hz) { return hz; }
void napp_lr_rxpath(uint8_t o[2]) { o[0] = 0; o[1] = 0; }

/* GPS */
static napp_gps_t G;
static bool have_utc;
static int64_t utc_base_ms;   /* unix ms at t_base */
static uint32_t t_base;
static bool utc_pps;
static int32_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int32_t)doe - 719468;
}
static void civil_from_days(int32_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)yoe + era * 400 + (*m <= 2);
}
void host_utc(int y, int mo, int d, int h, int mi, int s, int ms, bool pps)
{
    utc_base_ms = ((int64_t)days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + s) * 1000 + ms;
    t_base = t_ms; have_utc = true; utc_pps = pps;
}
void host_no_utc(void) { have_utc = false; }
bool napp_utc(napp_time_t *t)
{
    memset(t, 0, sizeof(*t));
    if(!have_utc) return false;
    const int64_t u = utc_base_ms + (t_ms - t_base);
    const int64_t sec = u / 1000;
    const int32_t days = (int32_t)(sec / 86400), sod = (int32_t)(sec % 86400);
    int y, m, d;
    civil_from_days(days, &y, &m, &d);
    t->year = (uint16_t)y; t->mon = (uint8_t)m; t->day = (uint8_t)d;
    t->hour = (uint8_t)(sod / 3600); t->min = (uint8_t)(sod / 60 % 60); t->sec = (uint8_t)(sod % 60);
    t->ms = (uint16_t)(u % 1000); t->wday = (uint8_t)((days + 4) % 7); t->unix = (uint32_t)sec;
    t->pps = utc_pps; t->age_ms = (uint32_t)(u % 1000) + 200;
    return true;
}
void host_gps(bool fix, int sats, int view, double lat, double lon)
{
    G.fix = fix; G.sats = (uint8_t)sats; G.view = (uint8_t)view; G.lat = lat; G.lon = lon; G.hdop = 0.9f; G.alt = 182;
    G.pps = fix; G.metric = true;
    V.gps_fix = fix; V.gps_sats = (uint8_t)sats; V.lat = lat; V.lon = lon;
}
void napp_gps_info(napp_gps_t *g) { *g = G; }
static napp_nmea_fn nmea_fn;
void napp_nmea(napp_nmea_fn fn) { nmea_fn = fn; }
void host_nmea(const char *line)
{
    char b[100];
    uint8_t c = 0;
    for(const char *p = line; *p; p++) c ^= (uint8_t)*p;
    snprintf(b, sizeof(b), "$%s*%02X", line, c);
    if(nmea_fn) nmea_fn(b);
}
/* fw 0.11.0: the node's lines, its commands and its job */
static napp_line_fn line_fn;
static int host_job_v;
void napp_lines(napp_line_fn fn) { line_fn = fn; }
void host_line(const char *line) { if(line_fn) line_fn(line); }
int napp_job(void) { return host_job_v; }
void host_job(int j) { host_job_v = j; }
int napp_node_cmd(const char *line) { printf("NODE CMD %s\n", line); return 0; }
/* pins (fw 0.12.0): a map set by the scene; the parts read back what was written */
static int host_pin_v[16];
static const char *const host_roles[] = {"keys_btns", "keys_press", "stick_sda", "stick_scl", "i2c_sda", "i2c_scl", "uart_rx", "uart_tx",
                                         "buzzer", "led", "servo", "button", "aux1", "aux2"};
static int host_level[49], host_i2c_dev[4], host_i2c_n;
static int role_ix(const char *r) { for(int i = 0; i < 14; i++) if(r && !strcmp(r, host_roles[i])) return i; return -1; }
void host_pins(const char *role, int gpio) { const int i = role_ix(role); if(i >= 0) host_pin_v[i] = gpio + 1; }
void host_level_set(int gpio, int v) { if(gpio >= 0 && gpio < 49) host_level[gpio] = v; }
void host_i2c_add(int addr) { if(host_i2c_n < 4) host_i2c_dev[host_i2c_n++] = addr; }
int napp_pin(const char *role) { const int i = role_ix(role); return i < 0 ? -1 : host_pin_v[i] - 1; }
int napp_gpio_mode(const char *role, int mode) { (void)mode; return napp_pin(role); }
int napp_gpio_set(const char *role, int level) { const int p = napp_pin(role); if(p < 0) return -1; host_level[p] = level; return 0; }
int napp_gpio_get(const char *role) { const int p = napp_pin(role); return p < 0 ? -1 : host_level[p]; }
int napp_pwm(const char *role, uint32_t hz, unsigned duty) { (void)hz; (void)duty; return napp_pin(role) < 0 ? -1 : 0; }
int napp_i2c(uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn) { (void)addr; (void)w; (void)wn; if(rn) memset(r, 0, rn); return 0; }
bool napp_i2c_probe(uint8_t addr) { if(napp_pin("i2c_sda") < 0) return false; for(int i = 0; i < host_i2c_n; i++) if(host_i2c_dev[i] == addr) return true; return false; }
int napp_uart_open(unsigned baud) { (void)baud; return -1; }
int napp_uart_read(void *b, unsigned n, unsigned ms) { (void)b; (void)n; (void)ms; return -1; }
int napp_uart_write(const void *b, unsigned n) { (void)b; (void)n; return -1; }
void napp_uart_close(void) {}
bool napp_gps(double *la, double *lo) { if(!G.fix) return false; if(la) *la = G.lat; if(lo) *lo = G.lon; return true; }

/* frames */
static void save(const char *name)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s.fb", outdir, name);
    FILE *f = fopen(p, "wb");
    if(f) { fwrite(ui_fb, 1, sizeof(ui_fb), f); fclose(f); }
}
static void frame(void)
{
    want = 0;
    if(A && A->draw) A->draw(t_ms);
    draw_toast(t_ms, 0);
}
void host_shot(const char *name) { frame(); save(name); }
void host_run(const char *name, unsigned ms, unsigned step_ms)
{
    const uint32_t end = t_ms + ms;
    int i = 0;
    while(t_ms < end) {
        frame();
        char n[160];
        snprintf(n, sizeof(n), "%s_%03d", name, i++);
        save(n);
        unsigned d = want && want < step_ms ? want : step_ms;
        t_ms += d;
    }
}
void host_key(int k) { if(A && A->key && !A->key(k, t_ms)) printf("key %d: not used (the node takes it)\n", k); }
void host_cmd(const char *line)
{
    char b[160], *v[16];
    int n = 0;
    snprintf(b, sizeof(b), "%s", line);
    for(char *p = strtok(b, " "); p && n < 16; p = strtok(NULL, " ")) v[n++] = p;
    if(A && A->cmd) A->cmd(n, v);
}

int napp_main(int argc, char **argv);
void scene(void);
int main(int argc, char **argv)
{
    if(argc > 1) outdir = argv[1];
    char *av[1] = {"APP"};
    napp_main(1, av);
    if(!A) { printf("the app did not register\n"); return 1; }
    scene();
    return 0;
}

#if !defined(__GLIBC__) && !defined(__APPLE__)
size_t strlcpy(char *d, const char *s, size_t n)
{
    const size_t l = strlen(s);
    if(n) { const size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; }
    return l;
}
#endif
