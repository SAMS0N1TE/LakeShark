/* PIN KIT: the user pin map from an app.

   Every pin is asked for by role (lap_pin_get, the lap_pin_* calls), never
   by number, so the same file runs on a T-Display, a Nano or a Tab5 with the
   parts on whatever header pins were assigned in PINS. app.json lists
   the roles ("pins"); the board says which are missing when the app opens.

     led1      follows btn1, or the LED key (SPACE) toggles it
     btn1      a button to ground (the pull-up is set on the first read)
     buzzer    beeps 2 kHz while btn1 is down
     adc1      millivolts, with the lowest and highest seen
     i2c2      SCAN I2C (S) scans the bus and lists who answered

   Everything shown is read from the pins as it happens. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

enum { R_LED, R_BTN, R_BUZZ, R_ADC, R_SDA, R_SCL, R_N };
static const char *const ROLE[R_N] = { "led1", "btn1", "buzzer", "adc1", "i2c2.sda", "i2c2.scl" };
static const uint8_t HUE[R_N] = { LAP_RED, LAP_MAGENTA, LAP_BLUE, LAP_WHITE, LAP_CYAN, LAP_CYAN };

static int gpio[R_N];
static int led, pressed, was_pressed, mv = -1, mv_lo, mv_hi, presses;
static int i2c = -1, found_n = -1;
static uint8_t found[24];
static char status[64];
static uint32_t next_adc;
static int adc_err;            /* LAP_PIN_ENOTSUP: this firmware has no ADC reader */
static uint16_t hist;                   /* btn1, one bit a frame, newest low */

static void scan(void)
{
    if (i2c < 0) { snprintf(status, sizeof(status), "map i2c2.sda and i2c2.scl in PINS"); return; }
    found_n = 0;
    for (int a = 0x08; a < 0x78 && found_n < (int)sizeof(found); a++)
        if (lap_pin_i2c_xfer(i2c, (uint8_t)a, NULL, 0, NULL, 0) == 0) found[found_n++] = (uint8_t)a;
    snprintf(status, sizeof(status), "I2C: %d answered", found_n);
}

static void enter(void)
{
    for (int i = 0; i < R_N; i++) gpio[i] = lap_pin_get(ROLE[i]);
    for (int i = 0; i < R_N; i++) lap_log("%s -> %d", ROLE[i], gpio[i]);
    led = pressed = was_pressed = presses = 0;
    mv = -1; mv_lo = 1 << 30; mv_hi = -1;
    found_n = -1;
    status[0] = 0;
    i2c = gpio[R_SDA] >= 0 && gpio[R_SCL] >= 0 ? lap_pin_i2c_open("i2c2", 100000) : -1;
    if (gpio[R_LED] >= 0) lap_pin_write("led1", 0);
}

static void leave(void)
{
    /* The board puts every pin back when the app closes; saying it here
       keeps the LED and the buzzer quiet even before that. */
    if (gpio[R_BUZZ] >= 0) lap_pin_tone("buzzer", 0);
    if (gpio[R_LED] >= 0) lap_pin_write("led1", 0);
    if (i2c >= 0) lap_pin_i2c_close(i2c);
    i2c = -1;
}

static void poll(void)
{
    if (gpio[R_BTN] >= 0) {
        const int p = lap_pin_pressed("btn1");
        pressed = p > 0;
        hist = (uint16_t)(hist << 1 | (pressed ? 1 : 0));
        if (pressed && !was_pressed) presses++;
        if (pressed != was_pressed) {
            if (gpio[R_LED] >= 0) { led = pressed; lap_pin_write("led1", led); }
            if (gpio[R_BUZZ] >= 0) lap_pin_tone("buzzer", pressed ? 2000 : 0);
        }
        was_pressed = pressed;
    }
    if (gpio[R_ADC] >= 0 && lap_millis() >= next_adc) {
        next_adc = lap_millis() + 100;
        const int v = lap_pin_adc("adc1");
        adc_err = v < 0 ? v : 0;
        if (v >= 0) {
            mv = v;
            if (v < mv_lo) mv_lo = v;
            if (v > mv_hi) mv_hi = v;
        }
    }
}

/* One card per part: its role in a chip of its colour, the GPIO, and what
   the pin is doing now. Returns the card's height. */
static int card(int y, int h, int r, const char *title)
{
    const int W = lap_cols();
    char t[40];
    lap_box(0, y, W, h, NULL, LAP_ATTR(HUE[r], LAP_BLACK));
    snprintf(t, sizeof(t), " %s ", title);
    lap_put_str(2, y, t, LAP_ATTR(LAP_BLACK, HUE[r] | LAP_BRIGHT));
    if (gpio[r] >= 0) snprintf(t, sizeof(t), " GPIO%d ", gpio[r]);
    else snprintf(t, sizeof(t), " not mapped: set it in PINS ");
    lap_put_str(2 + (int)strlen(title) + 3, y, t,
                gpio[r] >= 0 ? LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK) : LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT));
    return h;
}

static int kr;                          /* rows the keys take at the bottom */
static lap_btn_t keys[3];

/* Five cards over the keys and, when there is room, a wiring card. */
static void layout(int H, int *ch, int *wire_h)
{
    const int room = H - kr - 1;
    *wire_h = room >= 5 * 4 + 8 ? 8 : 0;
    *ch = (room - *wire_h) / 5;
    if (*ch > 8) *ch = 8;
    if (*ch < 3) *ch = 3;
}

/* How each part goes on its pin, drawn as the wire runs. */
static void wiring(int y, int h)
{
    const int W = lap_cols();
    char t[64];
    lap_box(0, y, W, h, NULL, LAP_ATTR(LAP_GREEN, LAP_BLACK));
    lap_put_str(2, y, " WIRING ", LAP_ATTR(LAP_BLACK, LAP_GREEN | LAP_BRIGHT));
    static const char *const PART[] = { "--[330R]--|>|-- GND", "--o/ o-- GND", "--[piezo]-- GND",
                                        "-- pot wiper (ends 3V3, GND)" };
    for (int r = 0; r < 4 && 1 + r < h - 1; r++) {
        lap_put_str(2, y + 1 + r, ROLE[r], LAP_ATTR(HUE[r] | LAP_BRIGHT, LAP_BLACK));
        if (gpio[r] >= 0) snprintf(t, sizeof(t), "GPIO%-2d %s", gpio[r], PART[r]);
        else snprintf(t, sizeof(t), "not mapped");
        lap_put_str(10, y + 1 + r, t, gpio[r] >= 0 ? LAP_UI_DIM : LAP_ATTR(LAP_YELLOW, LAP_BLACK));
    }
    if (h >= 7) {
        lap_put_str(2, y + 5, "i2c2", LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK));
        if (gpio[R_SDA] >= 0 && gpio[R_SCL] >= 0)
            snprintf(t, sizeof(t), "SDA %d  SCL %d  3V3 GND  4k7 pull-ups", gpio[R_SDA], gpio[R_SCL]);
        else snprintf(t, sizeof(t), "not mapped");
        lap_put_str(10, y + 5, t, LAP_UI_DIM);
    }
}

static void draw(void)
{
    poll();
    const int W = lap_cols(), H = lap_rows();
    char t[96];
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    keys[0] = (lap_btn_t){ "LED", gpio[R_LED] < 0 ? "NOT MAPPED" : led ? "ON" : "OFF", 'l', led != 0, gpio[R_LED] < 0, false };
    const bool bus_mapped = gpio[R_SDA] >= 0 && gpio[R_SCL] >= 0;
    keys[1] = (lap_btn_t){ "SCAN I2C", !bus_mapped ? "NOT MAPPED" : i2c < 0 ? "NO BUS" : found_n < 0 ? "BUS 2" : "AGAIN",
                           's', false, i2c < 0, false };
    keys[2] = (lap_btn_t){ "BACK", "HOME", 'b', false, false, false };
    kr = lap_ui_keys_rows(3);
    int ch, wire_h;
    layout(H, &ch, &wire_h);
    int y = 0;
    const int in = ch - 2;                  /* rows inside a card */
    const int o = in >= 4 ? (in - 2) / 2 : 0;   /* a tall card centres its lines */

    /* led1: what the pin is driven to, as a lamp */
    card(y, ch, R_LED, "led1");
    if (gpio[R_LED] >= 0) {
        lap_put_str(3, y + 1 + o, led ? "(O)  ON " : "( )  off", LAP_ATTR(led ? LAP_RED | LAP_BRIGHT : LAP_RED, LAP_BLACK));
        if (in >= 2) lap_put_str(3, y + 2 + o, "follows btn1; the LED key toggles it", LAP_UI_DIM);
    }
    y += ch;

    /* btn1: the last frames, newest right: '_' up, '#' down */
    card(y, ch, R_BTN, "btn1");
    if (gpio[R_BTN] >= 0) {
        int n = 0;
        for (int i = 0; i < 16; i++) t[n++] = (hist >> (15 - i)) & 1 ? '#' : '_';
        snprintf(t + n, sizeof(t) - n, "  %s  x%d", pressed ? "DOWN" : "up", presses);
        lap_put_str(3, y + 1 + o, t, LAP_ATTR(pressed ? LAP_MAGENTA | LAP_BRIGHT : LAP_MAGENTA, LAP_BLACK));
        if (in >= 2) lap_put_str(3, y + 2 + o, "a button to ground; pull-up set on first read", LAP_UI_DIM);
    }
    y += ch;

    /* buzzer: sounding while btn1 is down */
    card(y, ch, R_BUZZ, "buzzer");
    if (gpio[R_BUZZ] >= 0) {
        lap_put_str(3, y + 1 + o, pressed ? "))) 2000 Hz" : "    quiet", LAP_ATTR(pressed ? LAP_BLUE | LAP_BRIGHT : LAP_BLUE, LAP_BLACK));
        if (in >= 2) lap_put_str(3, y + 2 + o, "beeps while btn1 is down", LAP_UI_DIM);
    }
    y += ch;

    /* adc1: millivolts on a 0..3300 mV rule, or why there are none */
    card(y, ch, R_ADC, "adc1");
    if (gpio[R_ADC] >= 0) {
        if (mv >= 0) snprintf(t, sizeof(t), "%4d mV   lo %d  hi %d", mv, mv_lo, mv_hi);
        else snprintf(t, sizeof(t), adc_err == LAP_PIN_ENOTSUP ? "no ADC on this build" : "reading...");
        lap_put_str(3, y + 1 + o, t, mv >= 0 ? LAP_UI_TEXT : LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK));
        if (mv >= 0 && in >= 2 && W > 8) {
            const int w = W - 6, fill = mv * w / 3300;
            for (int i = 0; i < w; i++)
                lap_put_cell(3 + i, y + 2 + o, i < fill ? '=' : (i % (w / 4 ? w / 4 : 1) ? '-' : '|'),
                             LAP_ATTR(i < fill ? LAP_GREEN | LAP_BRIGHT : LAP_BLACK | LAP_BRIGHT, LAP_BLACK));
        } else if (in >= 2)
            lap_put_str(3, y + 2 + o, "mapped; this firmware cannot read it", LAP_UI_DIM);
    }
    y += ch;

    /* i2c2: the bus, and who answered the last scan */
    card(y, ch, R_SDA, "i2c2");
    if (gpio[R_SDA] >= 0 && gpio[R_SCL] >= 0) {
        snprintf(t, sizeof(t), "SDA %d  SCL %d  %s", gpio[R_SDA], gpio[R_SCL], i2c >= 0 ? "bus open" : "bus closed");
        lap_put_str(3, y + 1 + o, t, LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK));
        if (in >= 2) {
            int n = snprintf(t, sizeof(t), found_n < 0 ? "SCAN I2C lists who answers" : found_n ? "" : "nobody answered");
            for (int i = 0; i < found_n && n < (int)sizeof(t) - 5; i++) n += snprintf(t + n, sizeof(t) - n, "%02X ", found[i]);
            lap_put_str(3, y + 2 + o, t, found_n > 0 ? LAP_ATTR(LAP_GREEN | LAP_BRIGHT, LAP_BLACK) : LAP_UI_DIM);
        }
    }
    y += ch;

    if (wire_h) wiring(y, wire_h);
    lap_put_str(1, H - kr - 1, status, LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK));
    lap_ui_keys(0, H - kr, W, kr, keys, 3, -1);
}

static void act(int k)
{
    if (k == 0) {
        if (gpio[R_LED] < 0) { snprintf(status, sizeof(status), "map led1 in PINS"); return; }
        led = !led;
        lap_pin_write("led1", led);
    } else if (k == 1) scan();
    else if (k == 2) lap_exit();
}

static bool key(lap_key_t k, char ch)
{
    if (k != LAP_KEY_CHAR) return false;
    if (ch == ' ') ch = 'l';            /* SPACE works the LED as before */
    const int i = lap_ui_key_find(ch >= 'A' && ch <= 'Z' ? (char)(ch + 32) : ch);
    if (i < 0) return false;
    act(i);
    return true;
}

static bool touch(int col, int row)
{
    const int i = lap_ui_key_hit(col, row);
    if (i >= 0) { act(i); return true; }
    /* the LED card toggles it too, the bus card scans */
    int ch, wire_h;
    layout(lap_rows(), &ch, &wire_h);
    (void)wire_h;
    if (row < ch) { act(0); return true; }
    if (row >= 4 * ch && row < 5 * ch) { act(1); return true; }
    return false;
}

LAP_APP(.id = "pin_kit", .name = "PIN KIT", .sub = "parts by role", .version = "1.1.0",
        .author = "LakeShark", .color = LAP_GREEN,
        .icon_art = { " .-------.", " | o o o |", " |=|=|=|=|", " '-------'", "  led btn ", "  by role " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
