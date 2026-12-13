/* PIN DEMO: parts on the header by role, not by GPIO. Whoever wires the LED,
 * the button and the buzzer picks their pins on SETTINGS > PINS (or with
 * `pins set led P5-7`); this app only asks for "led", "button", "buzzer" and
 * the i2c bus. napp.json lists those roles, so the node says on opening which
 * are not mapped.
 *
 *   OK on LED: on / off. OK on BUZZER: a short beep. OK on I2C: scan again.
 *   BUTTON reads live (pull-up: a button to GND reads LOW when pressed).
 *   `pindemo pins` (or `app do pins`): the same as one console line.
 *   `pindemo led on|off`, `pindemo pull up|down`: from the console. */
#include "napp.h"

static int cur, top;
static bool led_on, pull_down;
static int i2c_n = -1;
static uint8_t i2c_first[4];
static uint32_t beep_until;

static void pin_val(char *v, size_t n, const char *role)
{
    const int p = napp_pin(role);
    if(p < 0) snprintf(v, n, "NOT SET");
    else snprintf(v, n, "IO%d", p);
}

static void scan(void)
{
    int n = 0;
    for(uint8_t a = 0x08; a < 0x78; a++)
        if(napp_i2c_probe(a)) { if(n < 4) i2c_first[n] = a; n++; }
    i2c_n = napp_pin("i2c_sda") < 0 ? -1 : n;
}

static void setup(void)
{
    if(napp_gpio_mode("led", NAPP_PIN_OUT) >= 0) napp_gpio_set("led", led_on);
    napp_gpio_mode("button", pull_down ? NAPP_PIN_IN_DOWN : NAPP_PIN_IN_UP);
}

static void draw(uint32_t now)
{
    static char hint_i2c[32];
    crow_t r[4];
    memset(r, 0, sizeof(r));
    r[0].label = "LED"; r[0].kind = RK_VAL; r[0].hint = "OK: ON / OFF";
    if(napp_pin("led") < 0) pin_val(r[0].val, sizeof(r[0].val), "led");
    else snprintf(r[0].val, sizeof(r[0].val), "IO%d %s", napp_pin("led"), led_on ? "ON" : "OFF");
    r[1].label = "BUTTON"; r[1].kind = RK_INFO; r[1].hint = pull_down ? "PULL-DOWN: HIGH = PRESSED" : "PULL-UP: LOW = PRESSED";
    const int b = napp_gpio_get("button");
    if(b < 0) pin_val(r[1].val, sizeof(r[1].val), "button");
    else snprintf(r[1].val, sizeof(r[1].val), "IO%d %s", napp_pin("button"), b ? "HIGH" : "LOW");
    r[2].label = "BUZZER"; r[2].kind = RK_ACT; r[2].hint = "OK: BEEP 2 KHZ";
    if(napp_pin("buzzer") < 0) pin_val(r[2].val, sizeof(r[2].val), "buzzer");
    else snprintf(r[2].val, sizeof(r[2].val), "IO%d%s", napp_pin("buzzer"), beep_until ? " BEEP" : "");
    r[3].label = "I2C"; r[3].kind = RK_ACT;
    if(i2c_n < 0) { snprintf(r[3].val, sizeof(r[3].val), "NOT SET"); r[3].hint = "MAP I2C SDA + SCL"; }
    else {
        snprintf(r[3].val, sizeof(r[3].val), "%u FOUND", (unsigned)(uint8_t)i2c_n);
        int o = snprintf(hint_i2c, sizeof(hint_i2c), "IO%d/IO%d:", napp_pin("i2c_sda"), napp_pin("i2c_scl"));
        for(int k = 0; k < i2c_n && k < 4 && o < (int)sizeof(hint_i2c) - 4; k++) o += snprintf(hint_i2c + o, sizeof(hint_i2c) - (size_t)o, " %02X", i2c_first[k]);
        r[3].hint = hint_i2c;
    }
    cfg_draw("PIN DEMO", r, 4, &cur, &top);
    napp_next_frame(200);   /* the button reads live */
    (void)now;
}

static bool key(int k, uint32_t now)
{
    if(k == UI_UP) { cur = (cur + 3) % 4; return true; }
    if(k == UI_DOWN) { cur = (cur + 1) % 4; return true; }
    if(k != UI_OK && k != UI_RIGHT) return false;
    if(cur == 0) {
        if(napp_gpio_mode("led", NAPP_PIN_OUT) < 0) { toast("LED NOT SET", now); return true; }
        led_on = !led_on;
        napp_gpio_set("led", led_on);
    } else if(cur == 1) {
        pull_down = !pull_down;
        setup();
    } else if(cur == 2) {
        if(napp_pwm("buzzer", 2000, 500)) toast("BUZZER NOT SET", now);
        else beep_until = now + 150;
    } else scan();
    return true;
}

static void tick(uint32_t now)
{
    if(beep_until && (int32_t)(now - beep_until) >= 0) { napp_pwm("buzzer", 2000, 0); beep_until = 0; }
}

static void say(void)
{
    char l[4][24];
    static const char *const R[4] = {"led", "button", "buzzer", "i2c_sda"};
    for(int i = 0; i < 4; i++) {
        const int p = napp_pin(R[i]);
        if(p < 0) snprintf(l[i], sizeof(l[i]), "%s=off", R[i]);
        else snprintf(l[i], sizeof(l[i]), "%s=IO%d", R[i], p);
    }
    node_emit("AH pindemo %s %s %s %s led=%s button_level=%d pull=%s i2c_devices=%d", l[0], l[1], l[2], l[3], led_on ? "on" : "off",
              napp_gpio_get("button"), pull_down ? "down" : "up", i2c_n);
}

static int cmd(int argc, char **argv)
{
    if(argc >= 2 && !strcmp(argv[0], "led")) {
        led_on = !strcmp(argv[1], "on");
        if(napp_gpio_mode("led", NAPP_PIN_OUT) >= 0) napp_gpio_set("led", led_on);
    } else if(argc >= 2 && !strcmp(argv[0], "pull")) {
        pull_down = !strcmp(argv[1], "down");
        setup();
    } else if(argc >= 1 && !strcmp(argv[0], "scan")) scan();
    else if(argc >= 1 && !strcmp(argv[0], "beep")) { if(!napp_pwm("buzzer", 2000, 500)) beep_until = napp_ms() + 150; }
    say();
    return 0;
}

static void close_app(void)
{
    napp_pwm("buzzer", 2000, 0);   /* the node lets go of the pins too; this just stops the tone first */
}

static const napp_t APP = {NAPP_API, "PIN DEMO", draw, key, tick, NULL, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    setup();
    scan();
    napp_register(&APP);
    return 0;
}
