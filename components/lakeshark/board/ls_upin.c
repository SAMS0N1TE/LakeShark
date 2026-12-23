/* See ls_upin.h. */
#include "ls_upin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(d, m) _mkdir(d)
#endif

#include "ls_board.h"

static const struct { char name[9]; uint8_t kind; } ROLE[LS_UPIN_ROLES] = {
    { "i2c2.sda", LS_UPK_SDA }, { "i2c2.scl", LS_UPK_SCL },
    { "uart.rx", LS_UPK_RX },   { "uart.tx", LS_UPK_TX },
    { "spi.cs", LS_UPK_OUT },   { "spi.irq", LS_UPK_IN },
    { "spi.busy", LS_UPK_IN },  { "spi.rst", LS_UPK_OUT },
    { "btn1", LS_UPK_IN }, { "btn2", LS_UPK_IN }, { "btn3", LS_UPK_IN }, { "btn4", LS_UPK_IN },
    { "buzzer", LS_UPK_PWM }, { "led1", LS_UPK_OUT }, { "led2", LS_UPK_OUT },
    { "pwm1", LS_UPK_PWM }, { "pwm2", LS_UPK_PWM },
    { "adc1", LS_UPK_ADC }, { "adc2", LS_UPK_ADC },
};

const char *ls_upin_name(int r) { return r >= 0 && r < LS_UPIN_ROLES ? ROLE[r].name : NULL; }
ls_upin_kind_t ls_upin_kind(int r) { return r >= 0 && r < LS_UPIN_ROLES ? (ls_upin_kind_t)ROLE[r].kind : LS_UPK_OUT; }

int ls_upin_find(const char *s, size_t len)
{
    for (int r = 0; s && r < LS_UPIN_ROLES; r++)
        if (strlen(ROLE[r].name) == len && !strncmp(ROLE[r].name, s, len)) return r;
    return -1;
}

void ls_upin_clear(ls_upin_map_t *m) { memset(m->g, LS_UPIN_NONE, sizeof(m->g)); }

static ls_upin_dyn_t s_dyn;
void ls_upin_set_dyn(ls_upin_dyn_t fn) { s_dyn = fn; }

/* ------------------------------------------------------------ the board */

enum { W_SD, W_AUDIO, W_RADIO, W_GPS, W_DISPLAY, W_KEYBOARD, W_USBPWR, W_LINK, W_C6,
       W_SDPWR, W_CONSOLE, W_ETH, W_STRAP, W_I2C };
static const char *const WHY[] = {
    "SD card", "audio", "radio", "GPS", "display", "keyboard", "USB power switch",
    "Flipper link", "C6/C5 link", "SD power: driving it kills the card",
    "console UART", "Ethernet", "boot strap", "board I2C",
};

typedef struct { int8_t g; uint8_t why; } own_t;
static const own_t OWN[] = {
    { LS_BOARD_SDIO_CLK_GPIO, W_SD }, { LS_BOARD_SDIO_CMD_GPIO, W_SD },
    { LS_BOARD_SDIO_D0_GPIO, W_SD }, { LS_BOARD_SDIO_D1_GPIO, W_SD },
    { LS_BOARD_SDIO_D2_GPIO, W_SD }, { LS_BOARD_SDIO_D3_GPIO, W_SD },
#ifdef LS_BOARD_SD_PWR_GPIO
    { LS_BOARD_SD_PWR_GPIO, W_SDPWR },
#endif
#ifdef LS_BOARD_C6_GPIOS
    LS_BOARD_C6_GPIOS
#else
    /* the other P4 boards have their Wi-Fi chip on these SDIO slot 1 pins */
    { 14, W_C6 }, { 15, W_C6 }, { 16, W_C6 }, { 17, W_C6 }, { 18, W_C6 }, { 19, W_C6 },
#endif
    { LS_BOARD_I2S_MCLK_GPIO, W_AUDIO }, { LS_BOARD_I2S_BCK_GPIO, W_AUDIO },
    { LS_BOARD_I2S_WS_GPIO, W_AUDIO }, { LS_BOARD_I2S_DOUT_GPIO, W_AUDIO },
    { LS_BOARD_I2S_DIN_GPIO, W_AUDIO }, { LS_BOARD_PA_EN_GPIO, W_AUDIO }, { LS_BOARD_C6_EN_GPIO, W_C6 },
#if defined(LS_BOARD_VBUS_EN_GPIO)
    { LS_BOARD_VBUS_EN_GPIO, W_USBPWR },
#endif
#ifdef LS_BOARD_LCD_BL_GPIO
    { LS_BOARD_LCD_BL_GPIO, W_DISPLAY },
#endif
#ifdef LS_BOARD_LCD_RST_GPIO
    { LS_BOARD_LCD_RST_GPIO, W_DISPLAY },
#endif
#ifdef LS_BOARD_TOUCH_RST_GPIO
    { LS_BOARD_TOUCH_RST_GPIO, W_DISPLAY }, { LS_BOARD_TOUCH_INT_GPIO, W_DISPLAY },
#endif
#ifdef LS_BOARD_KEYBOARD_I2C_SDA_GPIO
    { LS_BOARD_KEYBOARD_I2C_SDA_GPIO, W_KEYBOARD }, { LS_BOARD_KEYBOARD_I2C_SCL_GPIO, W_KEYBOARD },
    { LS_BOARD_KEYPAD_INT_GPIO, W_KEYBOARD }, { LS_BOARD_KEYPAD_BL_GPIO, W_KEYBOARD },
#endif
#if defined(LS_BOARD_I2C2_SDA_GPIO)
    { LS_BOARD_I2C2_SDA_GPIO, W_I2C }, { LS_BOARD_I2C2_SCL_GPIO, W_I2C },
#endif
#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
    /* the parts in the wiring table (PINS) are asked through the dyn hook */
    { 28, W_ETH }, { 29, W_ETH }, { 30, W_ETH }, { 31, W_ETH },
    { 49, W_ETH }, { 50, W_ETH }, { 51, W_ETH }, { 52, W_ETH },
#else
#ifdef LS_BOARD_SPI_SCLK_GPIO
    { LS_BOARD_SPI_SCLK_GPIO, W_RADIO }, { LS_BOARD_SPI_MOSI_GPIO, W_RADIO }, { LS_BOARD_SPI_MISO_GPIO, W_RADIO },
#endif
#ifdef LS_BOARD_LORA_CS_GPIO
    { LS_BOARD_LORA_CS_GPIO, W_RADIO }, { LS_BOARD_LORA_BUSY_GPIO, W_RADIO },
#endif
#ifdef LS_BOARD_GPS_RX_GPIO
    { LS_BOARD_GPS_RX_GPIO, W_GPS }, { LS_BOARD_GPS_TX_GPIO, W_GPS },
#endif
#ifdef LS_BOARD_LINK_RX_GPIO
    { LS_BOARD_LINK_RX_GPIO, W_LINK }, { LS_BOARD_LINK_TX_GPIO, W_LINK },
#endif
#endif
    { 37, W_CONSOLE }, { 38, W_CONSOLE },
    { 34, W_STRAP }, { 35, W_STRAP },
};

#ifdef LS_BOARD_UPIN_HEADER
static const int8_t HEADER[] = { LS_BOARD_UPIN_HEADER };
#endif

int ls_upin_header_pins(int8_t *out, int max)
{
    int n = 0;
#ifdef LS_BOARD_UPIN_HEADER
    for (size_t i = 0; i < sizeof(HEADER) && n < max; i++) out[n++] = HEADER[i];
#else
    for (int g = 0; g <= LS_UPIN_GPIO_MAX && n < max; g++) out[n++] = (int8_t)g;
#endif
    return n;
}

const char *ls_upin_header_part(int i)
{
#ifdef LS_BOARD_UPIN_PARTS
    static const struct { const char *name; uint8_t n; } PART[] = { LS_BOARD_UPIN_PARTS };
    int at = 0;
    for (size_t p = 0; p < sizeof(PART) / sizeof(PART[0]); at += PART[p++].n)
        if (at == i) return PART[p].name;
#else
    (void)i;
#endif
    return NULL;
}

bool ls_upin_on_header(int g)
{
    if (g < 0 || g > LS_UPIN_GPIO_MAX) return false;
#ifdef LS_BOARD_UPIN_HEADER
    for (size_t i = 0; i < sizeof(HEADER); i++) if (HEADER[i] == g) return true;
    return false;
#else
    return true;
#endif
}

const char *ls_upin_blocked(int g, int role)
{
    if (g < 0 || g > LS_UPIN_GPIO_MAX) return "no such GPIO";
    const int k = ls_upin_kind(role);
    /* The board's own I2C bus (the QWIIC socket) takes more devices: an I2C
       line of the same kind shares it. */
    if (g == LS_BOARD_I2C_SDA_GPIO || g == LS_BOARD_I2C_SCL_GPIO)
        return k == (g == LS_BOARD_I2C_SDA_GPIO ? LS_UPK_SDA : LS_UPK_SCL) ? NULL : WHY[W_I2C];
    /* A strap read at every reset: a part holding it low turns UART
       download into SDIO download and the board stops taking firmware. */
    if (g == 36) return "boot strap, blocks flashing";
    for (size_t i = 0; i < sizeof(OWN) / sizeof(OWN[0]); i++)
        if (OWN[i].g == g) return WHY[OWN[i].why];
    if (!ls_upin_on_header(g)) return "not on a header";
    if (k == LS_UPK_ADC && !((g >= 16 && g <= 23) || (g >= 49 && g <= 54)))
        return "no ADC here (16-23, 49-54)";
    return s_dyn ? s_dyn(g, role) : NULL;
}

bool ls_upin_check(const ls_upin_map_t *m, int role, int g, char *why, size_t n)
{
    if (!why || !n) { static char sink[4]; why = sink; n = sizeof(sink); }
    why[0] = 0;
    if (role < 0 || role >= LS_UPIN_ROLES) { snprintf(why, n, "no such role"); return false; }
    if (g == LS_UPIN_NONE) return true;
    const char *b = ls_upin_blocked(g, role);
    if (b) { snprintf(why, n, "GPIO%d: %s", g, b); return false; }
    const int k = ls_upin_kind(role);
    for (int r = 0; m && r < LS_UPIN_ROLES; r++) {
        if (r == role || m->g[r] != g) continue;
        if ((k == LS_UPK_SDA || k == LS_UPK_SCL) && (int)ls_upin_kind(r) == k) continue;   /* one bus */
        snprintf(why, n, "GPIO%d is %s", g, ROLE[r].name);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------- the file */

static void say(char *errs, size_t n, int line, const char *what)
{
    const size_t used = errs ? strlen(errs) : 0;
    if (errs && used + 1 < n) snprintf(errs + used, n - used, "%sline %d: %s", used ? "\n" : "", line, what);
}

int ls_upin_parse(const char *text, ls_upin_map_t *out, char *errs, size_t n)
{
    ls_upin_map_t want;
    short at[LS_UPIN_ROLES] = { 0 };
    ls_upin_clear(&want);
    ls_upin_clear(out);
    if (errs && n) errs[0] = 0;
    int bad = 0, line = 0;
    for (const char *p = text; p && *p; ) {
        const char *end = strchr(p, '\n');
        if (!end) end = p + strlen(p);
        line++;
        const char *hash = memchr(p, '#', (size_t)(end - p));
        const char *stop = hash ? hash : end;
        /* role, then the value, apart by spaces, '=' or ':' */
        while (p < stop && strchr(" \t\r=:", *p)) p++;
        const char *rs = p;
        while (p < stop && !strchr(" \t\r=:", *p)) p++;
        const size_t rl = (size_t)(p - rs);
        while (p < stop && strchr(" \t\r=:", *p)) p++;
        const char *vs = p;
        while (p < stop && !strchr(" \t\r", *p)) p++;
        size_t vl = (size_t)(p - vs);
        while (p < stop && strchr(" \t\r", *p)) p++;
        if (rl) {
            const int r = ls_upin_find(rs, rl);
            char v[12];
            if (vl >= sizeof(v)) vl = sizeof(v) - 1;
            memcpy(v, vs, vl);
            v[vl] = 0;
            const char *num = v;
            if (!strncmp(num, "GPIO", 4) || !strncmp(num, "gpio", 4)) num += 4;
            else if (!strncmp(num, "IO", 2) || !strncmp(num, "io", 2)) num += 2;
            char *e = NULL;
            long g = strtol(num, &e, 10);
            if (!strcmp(v, "none") || !strcmp(v, "-")) { g = LS_UPIN_NONE; e = NULL; }
            if (r < 0) { say(errs, n, line, "unknown role"); bad++; }
            else if (p != stop || (e && (e == num || *e))) { say(errs, n, line, "want: role gpio (or none)"); bad++; }
            else if (g != LS_UPIN_NONE && (g < 0 || g > LS_UPIN_GPIO_MAX)) { say(errs, n, line, "GPIO 0-54"); bad++; }
            else { want.g[r] = (int8_t)g; at[r] = (short)line; }
        }
        p = *end ? end + 1 : end;
    }
    /* In file order, each against the roles already taken: the earlier
       line keeps a pin two lines ask for. */
    for (int done = 0; done < LS_UPIN_ROLES; done++) {
        int r = -1;
        for (int i = 0; i < LS_UPIN_ROLES; i++)
            if (at[i] > 0 && (r < 0 || at[i] < at[r])) r = i;
        if (r < 0) break;
        const short line_no = at[r];
        at[r] = -1;
        char why[64];
        if (ls_upin_check(out, r, want.g[r], why, sizeof(why))) { out->g[r] = want.g[r]; continue; }
        char t[80];
        snprintf(t, sizeof(t), "%s %s", ROLE[r].name, why);
        say(errs, n, line_no, t);
        bad++;
    }
    return bad;
}

size_t ls_upin_format(const ls_upin_map_t *m, char *out, size_t n)
{
    size_t k = (size_t)snprintf(out, n, "# LakeShark pin map: role gpio, or none. PINS writes this file.\n");
    for (int r = 0; r < LS_UPIN_ROLES && k < n; r++) {
        if (m->g[r] < 0) k += (size_t)snprintf(out + k, n - k, "%s none\n", ROLE[r].name);
        else k += (size_t)snprintf(out + k, n - k, "%s %d\n", ROLE[r].name, m->g[r]);
    }
    return k < n ? k : n;
}

/* ------------------------------------------------------------ the live map */

static ls_upin_map_t s_map;
static bool s_loaded;
static char s_err[200];

void ls_upin_load(void)
{
    s_loaded = true;
    s_err[0] = 0;
    ls_upin_clear(&s_map);
    FILE *f = fopen(LS_UPIN_PATH, "rb");
    if (!f) return;
    char *text = calloc(1, 2049);
    if (text) fread(text, 1, 2048, f);
    fclose(f);
    if (!text) return;
    ls_upin_map_t m;
    if (ls_upin_parse(text, &m, s_err, sizeof(s_err))) printf("pins: %s left out:\n%s\n", LS_UPIN_PATH, s_err);
    free(text);
    s_map = m;
}

const ls_upin_map_t *ls_upin_live(void)
{
    if (!s_loaded) ls_upin_load();
    return &s_map;
}

int ls_upin_get(int role)
{
    return role >= 0 && role < LS_UPIN_ROLES ? ls_upin_live()->g[role] : LS_UPIN_NONE;
}

const char *ls_upin_errors(void) { ls_upin_live(); return s_err; }

bool ls_upin_save(const ls_upin_map_t *m, char *why, size_t n)
{
    for (int r = 0; r < LS_UPIN_ROLES; r++)
        if (!ls_upin_check(m, r, m->g[r], why, n)) return false;
    char *text = malloc(1024);
    if (!text) { snprintf(why, n, "no memory"); return false; }
    const size_t len = ls_upin_format(m, text, 1024);
    char dir[sizeof(LS_UPIN_PATH)], tmp[sizeof(LS_UPIN_PATH)];
    snprintf(dir, sizeof(dir), "%s", LS_UPIN_PATH);
    *strrchr(dir, '/') = 0;
    snprintf(tmp, sizeof(tmp), "%s", LS_UPIN_PATH);
    memcpy(strrchr(tmp, '.'), ".tmp", 4);
    mkdir(dir, 0777);                           /* a fresh card has no folder yet */
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(text, 1, len, f) == len;
    if (f && fclose(f)) ok = false;
    free(text);
    if (ok) {
        remove(LS_UPIN_PATH);                   /* FAT will not rename over a file */
        ok = !rename(tmp, LS_UPIN_PATH);
    }
    if (!ok) {
        remove(tmp);
        snprintf(why, n, "could not write %s (card in?)", LS_UPIN_PATH);
        return false;
    }
    s_map = *m;
    s_loaded = true;
    s_err[0] = 0;
    return true;
}
