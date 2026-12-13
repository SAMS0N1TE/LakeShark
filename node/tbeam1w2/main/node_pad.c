/* PAD: the TK21 stick as a mouse, a dial and a remote. See node_pad.h.
 *
 * A task reads the stick 50 times a second (the OLED task does the I2C; this
 * file only takes its latest reading) and sends what changed:
 *   PD m <dx> <dy> <buttons> <wheel>   pointer move, buttons 1 left 2 right 4 middle
 *   PD k <key>                         up down left right enter esc vol+ vol- mute next prev play
 *   PD d <NAME> <value>                a dial moved (at most 20 a second)
 *   PD set <NAME> <value>              the press set it
 * on the console and to the P4, never into the SD log or the LOG screen.
 *
 * The dial reads the stick two ways. Leaning is a shuttle: a short lean is
 * one step, a held lean runs, faster the further it leans, and after 1.2 s
 * fully over it speeds up again. Circling is a knob: once the stick sweeps
 * 40 degrees round the rim it clicks every 15 degrees, clockwise up, and
 * leaning does nothing until it comes back to the middle. */
#include "node.h"
#include "node_pad.h"
#include "node_keys.h"
#include "node_hid.h"
#include "node_padrf.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

pad_t PAD = {.to = PAD_TO_LINE, .speed = 1400};

static SemaphoreHandle_t mx;
#define LOCK() xSemaphoreTake(mx, portMAX_DELAY)
#define UNLOCK() xSemaphoreGive(mx)

static const struct {
    const char *name, *word, *unit;
    double lo, hi, def;
    int place, place_lo, place_hi;
    float most;                  /* the shuttle's top speed, steps a second */
} D[PAD_DIALS] = {
    [PAD_PCVOL] = {"PC VOL", "PCVOL", "%", 0, 100, 50, 0, 0, 0, 10},   /* 2 % a click: 20 % a second at most */
    [PAD_FREQ] = {"FREQ", "FREQ", "MHz", 150e6, 960e6, 433.92e6, 4, 3, 7, 40},
    [PAD_THR] = {"THRESH", "THRESH", "dB", 2, 30, 5, 0, 0, 0, 8},
    [PAD_OLED] = {"OLED", "OLED", "", 1, 255, 0xCF, 0, 0, 1, 40},
    [PAD_LEVEL] = {"LEVEL", "LEVEL", "", 0, 100, 50, 0, 0, 1, 25},
};

const char *pad_dial_name(int d) { return d >= 0 && d < PAD_DIALS ? D[d].name : ""; }
const char *pad_dial_unit(int d) { return d >= 0 && d < PAD_DIALS ? D[d].unit : ""; }
double pad_dial_step(int d) { return d >= 0 && d < PAD_DIALS ? pow(10.0, PAD.place[d]) : 1; }
void pad_dial_text(int d, char *out, unsigned cap)
{
    const double v = PAD.val[d];
    if(d == PAD_FREQ) snprintf(out, cap, "%.3f", v / 1e6);
    else if(d == PAD_PCVOL && !PAD.known[d]) snprintf(out, cap, "%+d", PAD.net);
    else snprintf(out, cap, "%d", (int)lround(v));
}

void pad_dial_arg(int d, char *out, unsigned cap)
{
    if(d < 0 || d >= PAD_DIALS) { if(cap) out[0] = 0; return; }
    if(d == PAD_FREQ) snprintf(out, cap, "%.4f", PAD.val[d] / 1e6);
    else snprintf(out, cap, "%d", (int)lround(PAD.val[d]));
}
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...)
{
    if(!(PAD.to & PAD_TO_LINE)) return;
    char b[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if(n <= 0) return;
    if(n >= (int)sizeof(b)) n = sizeof(b) - 1;
    printf("%s\n", b);
    if(link_subscribed()) link_send_line(b, (unsigned)n);
}

/* a PD line whatever the route: pairing and the like */
void pad_say(const char *fmt, ...)
{
    char b[120];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if(n <= 0) return;
    if(n >= (int)sizeof(b)) n = sizeof(b) - 1;
    printf("%s\n", b);
    if(link_subscribed()) link_send_line(b, (unsigned)n);
}

/* the pad's own settings, kept across power-offs */
static void save(void)
{
    nvs_handle_t h;
    if(nvs_open("node", NVS_READWRITE, &h)) return;
    nvs_set_u8(h, "pad_to", (uint8_t)PAD.to);
    nvs_set_u16(h, "pad_spd", (uint16_t)PAD.speed);
    nvs_commit(h);
    nvs_close(h);
}
/* persist the route now (node_padwifi.c, once Wi-Fi comes up or goes away) */
void pad_save_route(void) { save(); }

/* ---- the stick --------------------------------------------------------- */
static struct { float x, y; uint8_t held; uint32_t until; } sim;   /* pad sim */

static bool read_stick(float *x, float *y, uint8_t *held, uint32_t now)
{
    if(sim.until && (int32_t)(now - sim.until) < 0) { *x = sim.x; *y = sim.y; *held = sim.held; return true; }
    sim.until = 0;
    *held = keys_held();
    return keys_stick(x, y);
}
/* a round dead zone of 10 %, then 0..1 again */
static void dead_zone(float *x, float *y)
{
    const float r = hypotf(*x, *y);
    if(r < 0.10f) { *x = *y = 0; return; }
    float k = (r - 0.10f) / 0.90f / r;
    if(r * k > 1.0f) k = 1.0f / r;
    *x *= k; *y *= k;
}

/* ---- MOUSE ------------------------------------------------------------- */
static float fx, fy;
static uint32_t lean_full, wheel_next, mid_until;
static uint8_t sent_btn;

static void mouse_tick(float dt, uint32_t now, uint8_t held)
{
    const float r = hypotf(PAD.sx, PAD.sy);
    if(r > 0) {
        /* fine near the middle, quick at the rim; held fully over it speeds up to twice */
        float k = 0.15f * r + 0.85f * powf(r, 2.4f);
        if(r > 0.92f) {
            if(!lean_full) lean_full = now;
            const float held_s = (float)(now - lean_full) / 1000.0f;
            if(held_s > 0.6f) k *= 1.0f + fminf((held_s - 0.6f) / 0.8f, 1.0f);
        } else lean_full = 0;
        PAD.vx = PAD.sx / r * k * (float)PAD.speed;
        PAD.vy = PAD.sy / r * k * (float)PAD.speed;
    } else { PAD.vx = PAD.vy = 0; lean_full = 0; }
    fx += PAD.vx * dt;
    fy += PAD.vy * dt;
    const int dx = (int)fx, dy = (int)fy;
    fx -= (float)dx; fy -= (float)dy;
    /* the press or A is the left button, Y the right, ALT a middle click */
    uint8_t b = 0;
    if(held & (K_PRESS | K_A)) b |= 1;
    if(held & K_Y) b |= 2;
    if(mid_until && (int32_t)(now - mid_until) < 0) b |= 4;
    else mid_until = 0;
    /* X / B: the wheel, one notch at once, then 8 a second */
    int w = 0;
    const int wd = (held & K_X) ? 1 : (held & K_B) ? -1 : 0;
    if(wd) {
        if(wd != PAD.wheel_dir) { w = wd; wheel_next = now + 300; }
        else if((int32_t)(now - wheel_next) >= 0) { w = wd; wheel_next = now + 120; }
    }
    PAD.wheel_dir = wd;
    if(dx || dy || b != sent_btn || w) {
        out("PD m %d %d %u %d", dx, dy, b, w);
        if(PAD.to & PAD_TO_HID) hid_mouse(dx, dy, b, w);
        if(PAD.to & PAD_TO_FRAMES) padrf_mouse(dx, dy, b, w);
        PAD.px += dx; PAD.py += dy;
        if(dx || dy) { PAD.moves++; PAD.t_move = now; }
        if(b != sent_btn && b) { PAD.clicks++; PAD.t_click = now; }
        if(w) { PAD.wheels++; PAD.t_wheel = now; }
        sent_btn = b;
    }
    PAD.btn = b;
}

/* ---- DIAL -------------------------------------------------------------- */
static float acc, last_deg, sweep, knob_acc;
static bool have_deg, nudged, leaning;
static int lean_sign;
static float lean_peak;
static uint32_t lean_t, dial_sent_t;
static bool dial_dirty;
static pad_mode_t ask_back = PAD_OFF;   /* the mode to go back to when an ask ends */

static void dial_step(int dir, uint32_t now)
{
    const int d = PAD.dial;
    if(d == PAD_PCVOL) {
        /* the PC's volume moves by its own clicks (2 % each on Windows) */
        out("PD k %s", dir > 0 ? "vol+" : "vol-");
        if(PAD.to & PAD_TO_HID) hid_key(dir > 0 ? "vol+" : "vol-");
        if(PAD.to & PAD_TO_FRAMES) padrf_key(dir > 0 ? "vol+" : "vol-");
        PAD.keys++;
        PAD.net += dir;
        if(PAD.known[d]) { PAD.val[d] += dir * 2.0; if(PAD.val[d] < 0) PAD.val[d] = 0; if(PAD.val[d] > 100) PAD.val[d] = 100; }
        PAD.t_dial = now;
        return;
    }
    double v = PAD.val[d] + dir * pad_dial_step(d);
    if(d == PAD_FREQ) v = round(v / pad_dial_step(d)) * pad_dial_step(d);   /* land on the step's grid */
    if(v < D[d].lo) v = D[d].lo;
    if(v > D[d].hi) v = D[d].hi;
    if(v == PAD.val[d]) return;
    PAD.val[d] = v;
    PAD.t_dial = now;
    dial_dirty = true;
    if(d == PAD_OLED) oled_contrast((int)v);   /* the panel follows at once */
}

static void dial_tick(float dt, uint32_t now)
{
    const float r = hypotf(PAD.sx, PAD.sy);
    /* the knob: the angle round the rim */
    if(r > 0.72f) {
        const float deg = atan2f(PAD.sy, PAD.sx) * 57.29578f;   /* y down: clockwise grows */
        if(have_deg) {
            float dd = deg - last_deg;
            if(dd > 180) dd -= 360;
            if(dd < -180) dd += 360;
            sweep += dd;
            if(!PAD.knobbing && fabsf(sweep) > 40.0f) { PAD.knobbing = true; knob_acc = 0; leaning = false; acc = 0; PAD.rate = 0; }
            if(PAD.knobbing) {
                knob_acc += dd;
                while(knob_acc >= 15.0f) { dial_step(1, now); knob_acc -= 15.0f; PAD.t_knob = now; }
                while(knob_acc <= -15.0f) { dial_step(-1, now); knob_acc += 15.0f; PAD.t_knob = now; }
            }
        }
        last_deg = deg;
        PAD.knob_deg = deg < 0 ? deg + 360 : deg;
        have_deg = true;
    } else {
        have_deg = false;
        if(r < 0.4f) { PAD.knobbing = false; sweep = 0; }
    }
    sweep *= expf(-dt / 0.35f);   /* only a quick sweep counts */
    /* the shuttle: right or up is more */
    const float s = fabsf(PAD.sx) >= fabsf(PAD.sy) ? PAD.sx : -PAD.sy, a = fabsf(s);
    if(PAD.knobbing || a < 0.18f) {
        /* a short lean that never ran is one step, on letting go */
        if(leaning && !nudged && !PAD.knobbing && now - lean_t >= 30) dial_step(lean_sign, now);
        leaning = false;
        PAD.rate = 0;
        acc = 0;
        return;
    }
    if(!leaning) { leaning = true; nudged = false; lean_t = now; lean_peak = 0; lean_full = 0; }
    if(a > lean_peak) { lean_peak = a; lean_sign = s > 0 ? 1 : -1; }
    if(now - lean_t < 350) return;   /* it may yet be a short lean, or the start of a circle */
    if(!nudged) { nudged = true; dial_step(lean_sign, now); }
    const float t = (a - 0.18f) / 0.82f;
    const float most = D[PAD.dial].most;
    float rr = 1.5f + (most - 1.5f) * powf(t, 2.5f);
    if(a > 0.9f && most >= 25) {   /* only the long dials speed up again */
        if(!lean_full) lean_full = now;
        if(now - lean_full > 1200) rr *= 1.0f + 5.0f * fminf((float)(now - lean_full - 1200) / 2000.0f, 1.0f);
    } else lean_full = 0;
    PAD.rate = s > 0 ? rr : -rr;
    acc += PAD.rate * dt;
    while(acc >= 1.0f) { dial_step(1, now); acc -= 1.0f; }
    while(acc <= -1.0f) { dial_step(-1, now); acc += 1.0f; }
}

static void dial_emit(uint32_t now, bool force)
{
    if(!dial_dirty || (!force && now - dial_sent_t < 50)) return;
    char v[16];
    pad_dial_text(PAD.dial, v, sizeof(v));
    out("PD d %s %s", D[PAD.dial].word, v);
    if(PAD.to & PAD_TO_FRAMES)   /* PC volume with no word from the PC: the clicks sent */
        padrf_dial(PAD.dial, PAD.dial == PAD_PCVOL && !PAD.known[PAD_PCVOL] ? PAD.net : PAD.val[PAD.dial], PAD.place[PAD.dial]);
    dial_sent_t = now;
    dial_dirty = false;
}

/* the press: put the number to work */
static void dial_set(uint32_t now)
{
    const int d = PAD.dial;
    char v[16], c[64] = "";
    pad_dial_text(d, v, sizeof(v));
    out("PD set %s %s", D[d].word, v);
    PAD.t_set = now;
    if(PAD.ask == 1) { PAD.ask = 2; return; }   /* the row that asked puts it to work */
    if(d == PAD_FREQ) {
        if(job_current() == JOB_WATCH) snprintf(c, sizeof(c), "watch %.4f", PAD.val[d] / 1e6);
        else snprintf(c, sizeof(c), "census %.4f thr=%d", PAD.val[d] / 1e6, (int)PAD.val[PAD_THR]);
    } else if(d == PAD_THR) {
        const double hz = job_current() == JOB_CENSUS && V.xt_hz ? V.xt_hz : PAD.val[PAD_FREQ];
        snprintf(c, sizeof(c), "census %.4f thr=%d", hz / 1e6, (int)PAD.val[d]);
    }
    if(c[0]) node_submit(c);
}

/* the dial opens on what the radio is doing now */
static void dial_open(int d)
{
    if(d == PAD_FREQ) {
        if(job_current() == JOB_CENSUS && V.xt_hz) PAD.val[d] = V.xt_hz;
        else if(job_current() == JOB_WATCH && V.w_n) PAD.val[d] = V.w[0].hz;
    }
    if(d == PAD_PCVOL) PAD.net = 0;
    PAD.dial = d;
    PAD.knobbing = false;
    leaning = false;
    acc = sweep = 0;
    dial_dirty = true;
}

/* ---- the task ---------------------------------------------------------- */
static void pad_task(void *arg)
{
    (void)arg;
    uint32_t last = now_ms();
    for(;;) {
        PAD.hid = !hid_enabled() ? 0 : hid_ready() ? 2 : 1;
        if(PAD.mode == PAD_OFF) { vTaskDelay(pdMS_TO_TICKS(100)); last = now_ms(); continue; }
        vTaskDelay(pdMS_TO_TICKS(20));
        const uint32_t now = now_ms();
        float dt = (float)(now - last) / 1000.0f;
        if(dt > 0.1f) dt = 0.1f;
        last = now;
        float x = 0, y = 0;
        uint8_t held = 0;
        LOCK();
        PAD.stick_ok = read_stick(&x, &y, &held, now);
        if(!PAD.stick_ok) x = y = 0;
        dead_zone(&x, &y);
        PAD.sx = x; PAD.sy = y;
        if(PAD.mode == PAD_MOUSE) mouse_tick(dt, now, held);
        else if(PAD.mode == PAD_DIAL) { dial_tick(dt, now); dial_emit(now, false); }
        UNLOCK();
    }
}

void pad_mode(pad_mode_t m, int dial)
{
    LOCK();
    if(PAD.mode == PAD_MOUSE && m != PAD_MOUSE && sent_btn) {   /* let go of any button */
        out("PD m 0 0 0 0");
        if(PAD.to & PAD_TO_HID) hid_mouse(0, 0, 0, 0);
        if(PAD.to & PAD_TO_FRAMES) padrf_mouse(0, 0, 0, 0);
        sent_btn = 0;
    }
    if(PAD.mode == PAD_DIAL) dial_emit(now_ms(), true);
    if(PAD.ask == 1 && !(m == PAD_DIAL && (dial < 0 || dial == PAD.dial))) PAD.ask = 3;
    PAD.mode = m;
    fx = fy = 0;
    PAD.px = PAD.py = 0;
    PAD.btn = 0;
    if(m == PAD_DIAL) dial_open(dial >= 0 && dial < PAD_DIALS ? dial : PAD.dial);
    static const char *const MN[] = {"off", "mouse", "dial", "keys"};
    out("PD mode %s%s%s", MN[m], m == PAD_DIAL ? " " : "", m == PAD_DIAL ? D[PAD.dial].word : "");
    UNLOCK();
    oled_screen(m == PAD_OFF ? "pad" : "padmode");
}

bool pad_active(void) { return PAD.mode != PAD_OFF; }

void pad_dial_put(int d, double v)
{
    if(d < 0 || d >= PAD_DIALS || d == PAD_PCVOL) return;   /* the PC's volume is the PC's */
    if(d == PAD_FREQ) v *= 1e6;
    if(v < D[d].lo) v = D[d].lo;
    if(v > D[d].hi) v = D[d].hi;
    LOCK();
    PAD.val[d] = v;
    if(PAD.dial == d) dial_dirty = true;
    UNLOCK();
    if(d == PAD_OLED) oled_contrast((int)v);
}

void pad_ask(int d, const char *app)
{
    if(d < 0 || d >= PAD_DIALS) return;
    ask_back = PAD.mode == PAD_DIAL ? PAD_OFF : PAD.mode;
    snprintf(PAD.ask_app, sizeof(PAD.ask_app), "%.15s", app ? app : "");
    pad_mode(PAD_DIAL, d);
    PAD.ask = 1;
    out("PD ask %s %s", D[d].word, PAD.ask_app);
}
int pad_ask_state(void) { return PAD.ask; }
void pad_ask_end(void)
{
    if(PAD.ask == 1) pad_mode(ask_back, -1);
    PAD.ask = 0;
    ask_back = PAD_OFF;
}

static void key_out(const char *k, uint32_t now)
{
    out("PD k %s", k);
    if(PAD.to & PAD_TO_HID) hid_key(k);
    if(PAD.to & PAD_TO_FRAMES) padrf_key(k);
    strlcpy(PAD.key, k, sizeof(PAD.key));
    PAD.keys++;
    PAD.t_key = now;
}

bool pad_key(int ev, uint32_t now)
{
    if(PAD.mode == PAD_OFF) return false;
    if(ev == KE_MENU) { pad_mode(ask_back, -1); return true; }
    LOCK();
    switch(PAD.mode) {
    case PAD_MOUSE:
        if(ev == KE_ALT) { mid_until = now + 80; PAD.t_click = now; }
        break;
    case PAD_DIAL: {
        const int d = PAD.dial;
        if(ev == KE_ALT) { UNLOCK(); pad_mode(PAD.ask == 1 ? ask_back : PAD_OFF, -1); return true; }
        if(ev == KE_LEFT && PAD.place[d] < D[d].place_hi) PAD.place[d]++;        /* A: a bigger step */
        else if(ev == KE_RIGHT && PAD.place[d] > D[d].place_lo) PAD.place[d]--;  /* Y: a finer one */
        else if(PAD.ask == 1 && (ev == KE_UP || ev == KE_DOWN)) {                /* asking: X / B step, no stick needed */
            dial_step(ev == KE_UP ? 1 : -1, now);
        } else if(PAD.ask == 1 && ev == KE_OK) {                                 /* the answer */
            dial_set(now);
            UNLOCK();
            pad_mode(ask_back, -1);
            return true;
        } else if(ev == KE_UP || ev == KE_DOWN) {                                /* X / B: the next dial */
            dial_emit(now, true);
            dial_open((d + (ev == KE_DOWN ? 1 : PAD_DIALS - 1)) % PAD_DIALS);
            out("PD mode dial %s", D[PAD.dial].word);
        } else if(ev == KE_OK) dial_set(now);
        break;
    }
    case PAD_KEYS: {
        static const struct { int ev; const char *k; } M[] = {
            {KE_STICK_U, "up"}, {KE_STICK_D, "down"}, {KE_STICK_L, "left"}, {KE_STICK_R, "right"},
            {KE_OK, "enter"}, {KE_ALT, "esc"}, {KE_UP, "vol+"}, {KE_DOWN, "vol-"}, {KE_LEFT, "prev"}, {KE_RIGHT, "next"},
        };
        for(unsigned i = 0; i < sizeof(M) / sizeof(M[0]); i++)
            if(M[i].ev == ev) { key_out(M[i].k, now); break; }
        break;
    }
    default: break;
    }
    UNLOCK();
    return true;
}

int pad_dial_by_word(const char *w)
{
    for(int d = 0; d < PAD_DIALS; d++)
        if(!strcasecmp(w, D[d].word)) return d;
    return -1;
}
#define dial_by_word pad_dial_by_word

static void status(void)
{
    static const char *const MN[] = {"off", "mouse", "dial", "keys"};
    char to[32] = "";
    static const char *const TN[] = {"line", "hid", "radio", "wifi"};
    for(int i = 0; i < 4; i++)
        if(PAD.to & (1u << i)) { if(to[0]) strlcat(to, ",", sizeof(to)); strlcat(to, TN[i], sizeof(to)); }
    char v[16];
    pad_dial_text(PAD.dial, v, sizeof(v));
    char h[80], rf[160];
    hid_status(h, sizeof(h));
    padrf_status(rf, sizeof(rf));
    node_emit("PD st mode=%s to=%s speed=%lu dial=%s val=%s stick=%s moves=%lu clicks=%lu keys=%lu %s", MN[PAD.mode],
              to[0] ? to : "none", (unsigned long)PAD.speed, D[PAD.dial].word, v, PAD.stick_ok ? "ok" : "none",
              (unsigned long)PAD.moves, (unsigned long)PAD.clicks, (unsigned long)PAD.keys, h);
    node_emit("PD rf %s", rf);
}

/* pad [mouse|dial [NAME]|keys|off]
 * pad to line,hid,radio,wifi     where the pad goes
 * pad val NAME V                 a dial's value (nodepad.py reports the PC's volume)
 * pad speed PX_S                 MOUSE at full lean (100..6000)
 * pad sim X Y MS [HELD]          lean the stick (-1..1, x right, y down) for MS, buttons HELD (keys bits) */
void pad_cmd(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "";
    if(!a[0]) { status(); return; }
    if(!strcmp(a, "mouse")) pad_mode(PAD_MOUSE, -1);
    else if(!strcmp(a, "keys")) pad_mode(PAD_KEYS, -1);
    else if(!strcmp(a, "off")) pad_mode(PAD_OFF, -1);
    else if(!strcmp(a, "dial")) {
        const int d = argc > 2 ? dial_by_word(argv[2]) : PAD.dial;
        if(d < 0) { node_emit("ER pad dial: PCVOL FREQ THRESH OLED LEVEL"); return; }
        pad_mode(PAD_DIAL, d);
    } else if(!strcmp(a, "to") && argc > 2) {   /* pad to line,radio  or  pad to +hid / -radio */
        unsigned to = 0;
        static const char *const TN[] = {"line", "hid", "radio", "wifi"};
        const char c0 = argv[2][0];
        if(c0 == '+' || c0 == '-') to = PAD.to;
        for(char *t = strtok(argv[2], ","); t; t = strtok(NULL, ",")) {
            const char op = *t == '+' || *t == '-' ? *t++ : 0;
            int i = 0;
            while(i < 4 && strcmp(t, TN[i])) i++;
            if(i == 4) { node_emit("ER pad to: line hid radio wifi, or +name / -name"); return; }
            if(op == '-') to &= ~(1u << i);
            else to |= 1u << i;
        }
        if((to & PAD_TO_WIFI) && !padwifi_ready()) { node_emit("ER pad to wifi: no network yet (pad wifi join SSID PASS)"); return; }
        PAD.to = to;
        hid_enable(to & PAD_TO_HID);
        link_readvertise();
        save();
    } else if(!strcmp(a, "val") && argc > 3) {
        const int d = dial_by_word(argv[2]);
        if(d < 0) { node_emit("ER pad val: no dial %s", argv[2]); return; }
        LOCK();
        PAD.val[d] = atof(argv[3]);
        PAD.known[d] = true;
        UNLOCK();
    } else if(!strcmp(a, "speed") && argc > 2) {
        const int s = atoi(argv[2]);
        if(s < 100 || s > 6000) { node_emit("ER pad speed 100..6000"); return; }
        PAD.speed = (uint32_t)s;
        save();
    } else if(!strcmp(a, "sim") && argc > 4) {
        sim.x = (float)atof(argv[2]);
        sim.y = (float)atof(argv[3]);
        sim.held = argc > 5 ? (uint8_t)strtoul(argv[5], NULL, 0) : 0;
        sim.until = now_ms() + (uint32_t)atoi(argv[4]);
        if(!sim.until) sim.until = 1;
    } else if(!strcmp(a, "pair")) {   /* pad pair [new|off] */
        padrf_pair(argc, argv);   /* answers with its PD pair line or an ER */
        return;
    } else if(!strcmp(a, "wifi")) {   /* pad wifi ... (node_padwifi.c) */
        padwifi_cmd(argc, argv);   /* answers with its PD wifi line or an ER */
        return;
    } else if(!strcmp(a, "nudge") && argc > 2) {   /* pad nudge N: N steps on the dial that is up (the P4's +/-) */
        if(PAD.mode != PAD_DIAL) { node_emit("ER pad nudge: no dial up"); return; }
        int k = atoi(argv[2]);
        if(k > 50) k = 50;
        if(k < -50) k = -50;
        LOCK();
        for(int i = 0; i < (k < 0 ? -k : k); i++) dial_step(k < 0 ? -1 : 1, now_ms());
        dial_emit(now_ms(), true);
        UNLOCK();
    } else if(!strcmp(a, "set")) {   /* pad set [value]: the press, from afar (answers an ask) */
        if(PAD.mode != PAD_DIAL) { node_emit("ER pad set: no dial up"); return; }
        if(argc > 2) pad_dial_put(PAD.dial, strtod(argv[2], NULL));
        if(PAD.ask == 1) pad_key(KE_OK, now_ms());
        else { LOCK(); dial_set(now_ms()); UNLOCK(); }
    } else if(!strcmp(a, "press") && argc > 2) {   /* pad press KEY: as if the pad sent it (tests, remotes) */
        static const char *const OKK[] = {"up", "down", "left", "right", "enter", "esc", "vol+", "vol-", "mute", "next", "prev", "play"};
        unsigned i = 0;
        while(i < sizeof(OKK) / sizeof(OKK[0]) && strcmp(argv[2], OKK[i])) i++;
        if(i == sizeof(OKK) / sizeof(OKK[0])) { node_emit("ER pad press: up down left right enter esc vol+ vol- mute next prev play"); return; }
        LOCK();
        key_out(OKK[i], now_ms());
        UNLOCK();
    } else if(!strcmp(a, "move") && argc > 3) {   /* pad move DX DY [BUTTONS]: one exact pointer move (tests, remotes) */
        const int dx = atoi(argv[2]), dy = atoi(argv[3]);
        const unsigned b = argc > 4 ? (unsigned)strtoul(argv[4], NULL, 0) & 7u : 0;
        if(dx < -32768 || dx > 32767 || dy < -32768 || dy > 32767) { node_emit("ER pad move: -32768..32767"); return; }
        LOCK();
        out("PD m %d %d %u 0", dx, dy, b);
        if(PAD.to & PAD_TO_HID) hid_mouse(dx, dy, b, 0);
        if(PAD.to & PAD_TO_FRAMES) padrf_mouse(dx, dy, b, 0);
        UNLOCK();
    } else if(!strcmp(a, "radio")) {   /* pad radio [MHz] [pwr=] [gap=] [inv|norm] */
        padrf_cmd(argc, argv);
        return;
    } else if(!strcmp(a, "hid")) {   /* pad hid: how the Bluetooth mouse stands; pad hid forget: unpair every host */
        if(argc > 2 && !strcmp(argv[2], "forget")) hid_forget();
        char h[80];
        hid_status(h, sizeof(h));
        node_emit("PD %s", h);
    } else { node_emit("ER pad: mouse dial keys off to val speed sim press move pair wifi radio hid"); return; }
    node_emit("OK pad %s", a);
}

void pad_init(void)
{
    mx = xSemaphoreCreateMutex();
    for(int d = 0; d < PAD_DIALS; d++) { PAD.val[d] = D[d].def; PAD.place[d] = D[d].place; }
    nvs_handle_t h;
    if(!nvs_open("node", NVS_READONLY, &h)) {
        uint8_t to;
        uint16_t sp;
        if(!nvs_get_u8(h, "pad_to", &to)) PAD.to = to & (PAD_TO_LINE | PAD_TO_HID | PAD_TO_RADIO | PAD_TO_WIFI);
        if(!nvs_get_u16(h, "pad_spd", &sp) && sp >= 100 && sp <= 6000) PAD.speed = sp;
        nvs_close(h);
    }
    PAD.to &= ~PAD_TO_WIFI;   /* Wi-Fi comes back once the network is joined (node_padwifi.c) */
    hid_enable(PAD.to & PAD_TO_HID);   /* the advert carries HID from the start */
    xTaskCreatePinnedToCore(pad_task, "node_pad", 4096, NULL, 4, NULL, 0);
}
