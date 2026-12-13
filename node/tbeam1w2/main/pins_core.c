/* The node's pin map: roles, rules, pins.txt. See pins_core.h. */
#include "pins_core.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* napp.py reads the role names from the {"name", PK_ lines below. */
const pin_role_t PIN_ROLES[PR_N] = {
    [PR_KEYS_BTNS] = {"keys_btns", PK_ADC, 2, "KEYS BTNS", "TK21 BUTTON LADDER"},
    [PR_KEYS_PRESS] = {"keys_press", PK_IN, 47, "KEYS PRESS", "TK21 STICK PRESS"},
    [PR_STICK_SDA] = {"stick_sda", PK_SDA, 8, "STICK SDA", "ADS1115 STICK I2C"},
    [PR_STICK_SCL] = {"stick_scl", PK_SCL, 9, "STICK SCL", "ADS1115 STICK I2C"},
    [PR_I2C_SDA] = {"i2c_sda", PK_SDA, 8, "I2C SDA", "SENSOR I2C BUS"},
    [PR_I2C_SCL] = {"i2c_scl", PK_SCL, 9, "I2C SCL", "SENSOR I2C BUS"},
    [PR_UART_RX] = {"uart_rx", PK_RX, -1, "UART RX", "2ND GPS, SENSOR TX"},
    [PR_UART_TX] = {"uart_tx", PK_TX, -1, "UART TX", "TO THE PART'S RX"},
    [PR_BUZZER] = {"buzzer", PK_PWM, -1, "BUZZER", "PIEZO, PWM"},
    [PR_LED] = {"led", PK_OUT, -1, "LED", "AN LED, HIGH = ON"},
    [PR_SERVO] = {"servo", PK_PWM, -1, "SERVO", "PWM 50 HZ"},
    [PR_BUTTON] = {"button", PK_IN, -1, "BUTTON", "TO GND, PULL-UP"},
    [PR_AUX1] = {"aux1", PK_IO, -1, "AUX 1", "ANY IN OR OUT"},
    [PR_AUX2] = {"aux2", PK_IO, -1, "AUX 2", "ANY IN OR OUT"},
};

/* P5 (LilyGO T-Beam_1W_V1.1 schematic): 1 VBUS 2 VBAT 3 GND 4 IO9 5 IO8 6 IO47
 * 7 IO48 8 IO45 9 IO39 10 IO42 11 3V3 12 GND 13 IO44 14 IO43 15 IO2. IO46 is
 * on P6. In the order pins_next walks them. */
static const struct { int8_t gpio, p5; } HDR[] = {
    {9, 4}, {8, 5}, {47, 6}, {48, 7}, {45, 8}, {39, 9}, {42, 10}, {44, 13}, {43, 14}, {2, 15},
};
#define NHDR ((int)(sizeof(HDR) / sizeof(HDR[0])))

void pins_defaults(int8_t map[PR_N])
{
    for(int i = 0; i < PR_N; i++) map[i] = PIN_ROLES[i].def;
}

int pins_find(const char *name)
{
    for(int i = 0; name && i < PR_N; i++)
        if(!strcasecmp(name, PIN_ROLES[i].name)) return i;
    return -1;
}

int pins_p5(int gpio)
{
    for(int i = 0; i < NHDR; i++) if(HDR[i].gpio == gpio) return HDR[i].p5;
    return 0;
}

const char *pins_board_use(int gpio)
{
    switch(gpio) {
    case 0: return "BOOT KEY";
    case 1: return "LR2021 IRQ";
    case 3: return "LR2021 RESET";
    case 4: return "BATTERY ADC";
    case 5: case 6: return "GPS UART";
    case 7: return "GPS PPS";
    case 8: return "OLED SDA";
    case 9: return "OLED SCL";
    case 10: return "SD CS";
    case 11: case 12: case 13: return "RADIO SPI";
    case 14: return "PA THERMISTOR";
    case 15: return "LR2021 CS";
    case 16: return "GPS WAKE";
    case 17: return "USER KEY";
    case 18: return "LED";
    case 19: case 20: return "USB";
    case 26: case 27: case 28: case 29: case 30: case 31: case 32: return "FLASH";
    case 33: case 34: case 35: case 36: case 37: return "PSRAM";
    case 38: return "LR2021 BUSY";
    case 40: return "RADIO POWER";
    case 41: return "FAN";
    default: return NULL;
    }
}

void pins_pin_str(int gpio, char *b, size_t n)
{
    if(gpio < 0) snprintf(b, n, "OFF");
    else snprintf(b, n, "IO%d", gpio);
}

int pins_parse_pin(const char *s)
{
    if(!s || !*s) return -2;
    if(!strcasecmp(s, "off") || !strcmp(s, "-") || !strcasecmp(s, "none") || !strcasecmp(s, "no")) return -1;
    const char *d = s;
    if(!strncasecmp(s, "p5-", 3) || !strncasecmp(s, "p5.", 3)) {
        char *e;
        const long k = strtol(s + 3, &e, 10);
        if(*e || e == s + 3) return -2;
        for(int i = 0; i < NHDR; i++) if(HDR[i].p5 == k) return HDR[i].gpio;
        return -2;   /* a power or ground position */
    }
    if(!strncasecmp(s, "gpio", 4)) d = s + 4;
    else if(!strncasecmp(s, "io", 2)) d = s + 2;
    if(!isdigit((unsigned char)*d)) return -2;
    char *e;
    const long v = strtol(d, &e, 10);
    if(*e || v < 0 || v > 48) return -2;
    return (int)v;
}

static bool is_i2c(int kind) { return kind == PK_SDA || kind == PK_SCL; }
static bool adc1(int gpio) { return gpio >= 1 && gpio <= 10; }   /* ESP32-S3: ADC1 channels 0..9 */

const char *pins_check_role(const int8_t map[PR_N], int r, int p, char *why, size_t n)
{
    if(r < 0 || r >= PR_N) { snprintf(why, n, "NO SUCH ROLE"); return why; }
    if(p == -1) return NULL;
    const int kind = PIN_ROLES[r].kind;
    if(p < 0 || p > 48) { snprintf(why, n, "NO GPIO %d", p); return why; }
    if(p == 8 || p == 9) {
        if((p == 8 && kind == PK_SDA) || (p == 9 && kind == PK_SCL)) goto shared;
        snprintf(why, n, "IO%d IS THE OLED I2C", p);
        return why;
    }
    const char *use = pins_board_use(p);
    if(use) { snprintf(why, n, "IO%d IS THE %s", p, use); return why; }
    if(p == 45 || p == 46) { snprintf(why, n, "IO%d IS A STRAP PIN", p); return why; }
    if(!pins_p5(p)) { snprintf(why, n, "IO%d IS NOT ON P5", p); return why; }
    if(kind == PK_ADC && !adc1(p)) { snprintf(why, n, "NEEDS AN ADC1 PIN (IO2)"); return why; }
shared:
    for(int j = 0; j < PR_N; j++) {
        if(j == r || map[j] != p) continue;
        const int kj = PIN_ROLES[j].kind;
        if(is_i2c(kind) && kj == kind) continue;   /* the same line of one I2C bus */
        snprintf(why, n, "IO%d HAS %s", p, PIN_ROLES[j].label);
        return why;
    }
    return NULL;
}

void pins_bus(const int8_t map[PR_N], int bus, int *sda, int *scl)
{
    *sda = map[bus == PB_STICK ? PR_STICK_SDA : PR_I2C_SDA];
    *scl = map[bus == PB_STICK ? PR_STICK_SCL : PR_I2C_SCL];
}

int pins_check(const int8_t map[PR_N], char *why, size_t n)
{
    int bad = 0;
    char w[PINS_ERR_MAX];
#define BAD(...) do { if(!bad++ && why) snprintf(why, n, __VA_ARGS__); } while(0)
    for(int r = 0; r < PR_N; r++)
        if(pins_check_role(map, r, map[r], w, sizeof(w))) BAD("%s: %s", PIN_ROLES[r].label, w);
    int s[2], c[2];
    for(int b = 0; b < 2; b++) {
        pins_bus(map, b, &s[b], &c[b]);
        if((s[b] < 0) != (c[b] < 0)) BAD("%s WITHOUT %s", b ? "I2C SDA/SCL" : "STICK SDA/SCL", "ITS PAIR");
    }
    if(s[0] >= 0 && s[1] >= 0 && c[0] >= 0 && c[1] >= 0 && (s[0] == s[1]) != (c[0] == c[1]))
        BAD("STICK + I2C: ONE BUS OR TWO");
    /* the S3 has two I2C ports; the OLED keeps one on IO8 / IO9 */
    const bool off0 = s[0] >= 0 && !(s[0] == 8 && c[0] == 9), off1 = s[1] >= 0 && !(s[1] == 8 && c[1] == 9);
    if(off0 && off1 && !(s[0] == s[1] && c[0] == c[1])) BAD("ONE I2C BUS OFF IO8/9 ONLY");
#undef BAD
    return bad;
}

int pins_next(const int8_t map[PR_N], int r, int dir)
{
    if(r < 0 || r >= PR_N) return -1;
    /* the walk: OFF, then the header in P5 order */
    int order[NHDR + 1], k = 0, at = 0;
    order[k++] = -1;
    for(int i = 0; i < NHDR; i++) order[k++] = HDR[i].gpio;
    for(int i = 0; i < k; i++) if(order[i] == map[r]) at = i;
    char w[PINS_ERR_MAX];
    for(int step = 1; step < k; step++) {
        const int p = order[((at + (dir < 0 ? -step : step)) % k + k) % k];
        if(!pins_check_role(map, r, p, w, sizeof(w))) return p;
    }
    return map[r];
}

int pins_parse(const char *text, int8_t map[PR_N], char *err, size_t errn, int *unknown)
{
    int bad = 0, unk = 0, ln = 0;
    if(err && errn) err[0] = 0;
    const char *s = text ? text : "";
    while(*s) {
        const char *e = strchr(s, '\n');
        const size_t len = e ? (size_t)(e - s) : strlen(s);
        char l[96];
        snprintf(l, sizeof(l), "%.*s", (int)(len < sizeof(l) - 1 ? len : sizeof(l) - 1), s);
        s += len + (e ? 1 : 0);
        ln++;
        char *h = strchr(l, '#');
        if(h) *h = 0;
        char *tok[3] = {0};
        int nt = 0;
        for(char *p = strtok(l, " \t\r=:,"); p && nt < 3; p = strtok(NULL, " \t\r=:,")) tok[nt++] = p;
        if(!nt) continue;
        if(nt != 2) { if(!bad++ && err) snprintf(err, errn, "LINE %d: WANT ROLE PIN", ln); continue; }
        const int r = pins_find(tok[0]);
        if(r < 0) { unk++; continue; }
        const int p = pins_parse_pin(tok[1]);
        if(p == -2) { if(!bad++ && err) snprintf(err, errn, "LINE %d: %.12s IS NO PIN", ln, tok[1]); continue; }
        map[r] = (int8_t)p;
    }
    if(unknown) *unknown = unk;
    return bad;
}

int pins_format(const int8_t map[PR_N], char *out, size_t n)
{
    size_t o = 0;
#define PUT(...) do { const int k_ = snprintf(out + o, o < n ? n - o : 0, __VA_ARGS__); if(k_ > 0) o += (size_t)k_; } while(0)
    PUT("# LakeShark Node pin map: one \"role pin\" a line (SETTINGS > PINS, console `pins`).\n");
    PUT("# pin: 47, IO47, P5-6, or off. Read at boot and by `pins load`; the node writes it back.\n");
    PUT("# Free on P5: P5-6 IO47, P5-7 IO48, P5-9 IO39, P5-10 IO42, P5-13 IO44 (RXD0),\n");
    PUT("#   P5-14 IO43 (TXD0, boot messages), P5-15 IO2 (the only free ADC1 pin).\n");
    PUT("# P5-5 IO8 / P5-4 IO9 are the OLED's I2C bus: SDA roles on IO8, SCL roles on IO9 only.\n");
    PUT("# P5-8 IO45 is a strapping pin and stays off. 3V3 is P5-11, GND P5-3 and P5-12.\n");
    for(int r = 0; r < PR_N; r++) {
        char p[8];
        pins_pin_str(map[r], p, sizeof(p));
        char l[64];
        snprintf(l, sizeof(l), "%s %s", PIN_ROLES[r].name, map[r] < 0 ? "off" : p);
        PUT("%-18s # %s\n", l, PIN_ROLES[r].hint);
    }
#undef PUT
    return (int)o;
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int pins_elf_roles(const uint8_t *img, size_t len, char *out, size_t n)
{
    if(n) out[0] = 0;
    if(!img || len < 52 || memcmp(img, "\x7f" "ELF", 4) || img[4] != 1 || img[5] != 1) return -1;
    const uint32_t shoff = rd32(img + 0x20);
    const uint16_t shentsize = rd16(img + 0x2E), shnum = rd16(img + 0x30), shstrndx = rd16(img + 0x32);
    if(shentsize < 40 || shstrndx >= shnum || shoff > len || (uint64_t)shnum * shentsize > len - shoff) return -1;
    const uint8_t *str = img + shoff + (size_t)shstrndx * shentsize;
    const uint32_t stroff = rd32(str + 16), strsz = rd32(str + 20);
    if(stroff > len || strsz > len - stroff) return -1;
    for(unsigned i = 0; i < shnum; i++) {
        const uint8_t *sh = img + shoff + (size_t)i * shentsize;
        const uint32_t nm = rd32(sh), off = rd32(sh + 16), sz = rd32(sh + 20);
        if(nm >= strsz || strsz - nm < 11 || memcmp(img + stroff + nm, ".napp_pins", 11)) continue;
        if(off > len || sz > len - off) return -1;
        size_t o = 0;
        for(uint32_t k = 0; k < sz && o + 1 < n; k++) {
            const char c = (char)img[off + k];
            out[o++] = (c == 0 || c == '\n' || c == ',' || c == '\t') ? ' ' : c;
        }
        while(o && out[o - 1] == ' ') o--;
        if(n) out[o] = 0;
        return 1;
    }
    return 0;
}
