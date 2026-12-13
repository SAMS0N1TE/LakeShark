#include "ls_tx_unlock.h"
#include "ls_lora_port.h"
#include "ls_upin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ls_board.h"
#include "ls_pins.h"
#include "settings.h"
#include "ls_textpack.h"
#ifdef ESP_PLATFORM
#include "ls_nvs_safe.h"
#include "nvs.h"
#endif

#define PORT_VERSION 1
#define GPIO_MAX 54                 /* ESP32-P4 GPIO0..GPIO54 */
#define LR_DIO_MIN 5
#define LR_DIO_MAX 11
#define RFSW_TX_HF 0x10             /* SetDioRfSwitchConfig bit 4 */

/* ------------------------------------------------------------ the board -- */

static const int8_t TCXO_DV[8] = { 16, 17, 18, 22, 24, 27, 30, 33 };

int ls_lora_port_tcxo_dv(uint8_t code) { return code < 8 ? TCXO_DV[code] : -1; }
int ls_lora_port_tcxo_code(int dv)
{
    for (int i = 0; i < 8; i++) if (TCXO_DV[i] == dv) return i;
    return -1;
}

void ls_lora_port_board(ls_lora_port_t *out)
{
    memset(out, 0, sizeof(*out));
    out->header = false;
#ifdef LS_BOARD_LORA_CS_GPIO
    out->cs = LS_BOARD_LORA_CS_GPIO;
#else
    out->cs = LS_LORA_PORT_NONE;
#endif
#ifdef LS_BOARD_LORA_BUSY_GPIO
    out->busy = LS_BOARD_LORA_BUSY_GPIO;
#else
    out->busy = LS_LORA_PORT_NONE;
#endif
    out->rst = LS_LORA_PORT_RST_BOARD;
    out->irq_gpio = LS_LORA_PORT_NONE;
    if (ls_pins_runtime()) {
        /* No expander: the socket is wherever the pin table says. */
        out->cs = (int8_t)ls_pin(LS_PIN_LORA_CS);
        out->busy = (int8_t)ls_pin(LS_PIN_LORA_BUSY);
        const int rst = ls_pin(LS_PIN_LORA_RST);
        out->rst = rst >= 0 ? (int8_t)rst : LS_LORA_PORT_RST_BOARD;
        out->irq_gpio = (int8_t)ls_pin(LS_PIN_LORA_IRQ);
    }
#ifdef LS_BOARD_LR20XX_IRQ_DIO
    out->irq_dio = LS_BOARD_LR20XX_IRQ_DIO;
#else
    out->irq_dio = LS_LORA_PORT_NONE;
#endif
#if defined(CONFIG_LS_LRB) && CONFIG_LS_LRB
    out->tcxo_code = 3;             /* 2.2 V: the dual-LR build's Ebyte E80 modules */
#else
    out->tcxo_code = 7;             /* 3.3 V, as the board's module wants */
#endif
#ifdef LS_BOARD_LR20XX_RFSW_TABLE
    static const struct { uint8_t dio, config; } rfsw[] = { LS_BOARD_LR20XX_RFSW_TABLE };
    for (size_t i = 0; i < sizeof(rfsw) / sizeof(rfsw[0]) && i < LS_LORA_PORT_RFSW_MAX; i++) {
        out->rfsw[i].dio = rfsw[i].dio;
        out->rfsw[i].config = rfsw[i].config;
        out->rfsw_n = (uint8_t)(i + 1);
    }
#if LS_TX_UNLOCKED_BUILD && defined(LS_BOARD_LR20XX_RFSW_TX_HF)
    static const struct { uint8_t dio, config; } tx_hf[] = { LS_BOARD_LR20XX_RFSW_TX_HF };
    for (size_t k = 0; k < sizeof(tx_hf) / sizeof(tx_hf[0]); k++)
        for (int i = 0; i < out->rfsw_n; i++)
            if (out->rfsw[i].dio == tx_hf[k].dio) out->rfsw[i].config |= tx_hf[k].config;
#endif
#endif
}

static void tlr2021_port(ls_lora_port_t *out)
{
    static const struct { uint8_t dio, config; } t[] = {
        { 6, 0x08 }, { 7, LS_TX_UNLOCKED_BUILD ? 0x10 : 0x00 }, { 8, 0x06 }, { 10, LS_TX_UNLOCKED_BUILD ? 0x18 : 0x08 } };
    out->rfsw_n = 0;
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]) && i < LS_LORA_PORT_RFSW_MAX; i++) {
        out->rfsw[i].dio = t[i].dio;
        out->rfsw[i].config = t[i].config;
        out->rfsw_n = (uint8_t)(i + 1);
    }
    out->irq_dio = 11;
    out->tcxo_code = 7;
}

#ifdef LS_BOARD_LORA_CON1_CS
/* The board's module on the CON1 header: the socket's switch table,
   interrupt DIO and TCXO, the header's lines. */
static void con1_table(ls_lora_port_t *out, bool v02)
{
    static const struct { uint8_t dio, config; } v02_rfsw[] = { LS_BOARD_LORA_CON1_V02_RFSW_TABLE };
    ls_lora_port_t board;
    ls_lora_port_board(&board);                 /* the V0.3 / V1.0 table */
    out->rfsw_n = 0;
    for (size_t i = 0; i < LS_LORA_PORT_RFSW_MAX; i++) {
        if (v02 ? i >= sizeof(v02_rfsw) / sizeof(v02_rfsw[0]) : i >= board.rfsw_n) break;
        out->rfsw[i].dio = v02 ? v02_rfsw[i].dio : board.rfsw[i].dio;
        out->rfsw[i].config = v02 ? v02_rfsw[i].config : board.rfsw[i].config;
        out->rfsw_n = (uint8_t)(i + 1);
    }
}

static void con1_port(ls_lora_port_t *out, bool v02)
{
    ls_lora_port_board(out);
    out->header = true;
    out->cs = LS_BOARD_LORA_CON1_CS;
    out->busy = LS_BOARD_LORA_CON1_BUSY;
    out->rst = LS_BOARD_LORA_CON1_RST;
    out->irq_gpio = LS_BOARD_LORA_CON1_IRQ;
    con1_table(out, v02);
}
#endif

/* GPIOs the board itself drives, which a header radio cannot have. The
   radio bus (SCLK/MOSI/MISO) is shared with the header module, not taken by
   it, and stays listed: a chip select cannot be one of those lines. */
static const int BOARD_PINS[] = {
#ifdef LS_BOARD_I2C_SDA_GPIO
    LS_BOARD_I2C_SDA_GPIO, LS_BOARD_I2C_SCL_GPIO,
#endif
#ifdef LS_BOARD_I2C2_SDA_GPIO
    LS_BOARD_I2C2_SDA_GPIO, LS_BOARD_I2C2_SCL_GPIO,
#endif
#ifdef LS_BOARD_I2S_MCLK_GPIO
    LS_BOARD_I2S_MCLK_GPIO, LS_BOARD_I2S_BCK_GPIO, LS_BOARD_I2S_WS_GPIO,
    LS_BOARD_I2S_DOUT_GPIO, LS_BOARD_I2S_DIN_GPIO,
#endif
#ifdef LS_BOARD_SDIO_CLK_GPIO
    LS_BOARD_SDIO_CLK_GPIO, LS_BOARD_SDIO_CMD_GPIO, LS_BOARD_SDIO_D0_GPIO,
    LS_BOARD_SDIO_D1_GPIO, LS_BOARD_SDIO_D2_GPIO, LS_BOARD_SDIO_D3_GPIO,
#endif
#ifdef LS_BOARD_LCD_BL_GPIO
    LS_BOARD_LCD_BL_GPIO,
#endif
#ifdef LS_BOARD_SPI_SCLK_GPIO
    LS_BOARD_SPI_SCLK_GPIO, LS_BOARD_SPI_MOSI_GPIO, LS_BOARD_SPI_MISO_GPIO,
#endif
#ifdef LS_BOARD_GPS_RX_GPIO
    LS_BOARD_GPS_RX_GPIO, LS_BOARD_GPS_TX_GPIO,
#endif
    -1,
};

/* What the keyboard expansion and its MixRF radios use on the header. */
static const int KEYBOARD_PINS[] = {
#ifdef LS_BOARD_KEYBOARD_I2C_SDA_GPIO
    LS_BOARD_KEYBOARD_I2C_SDA_GPIO, LS_BOARD_KEYBOARD_I2C_SCL_GPIO,
#endif
#ifdef LS_BOARD_KEYPAD_INT_GPIO
    LS_BOARD_KEYPAD_INT_GPIO,
#endif
#ifdef LS_BOARD_KEYPAD_BL_GPIO
    LS_BOARD_KEYPAD_BL_GPIO,
#endif
#ifdef LS_BOARD_MIX_CC_CS
    LS_BOARD_MIX_CC_CS, LS_BOARD_MIX_CC_GDO0, LS_BOARD_MIX_NRF_CS, LS_BOARD_MIX_NRF_CE,
    LS_BOARD_MIX_NFC_CS,
#endif
    -1,
};

static bool listed(const int *list, int pin)
{
    for (int i = 0; list[i] >= 0; i++) if (list[i] == pin) return true;
    return false;
}

/* The board's own lines, with the movable ones (radio bus, GPS) read from
   the pin table on a board that has one. */
static bool board_pin(int g)
{
    if (!ls_pins_runtime()) return listed(BOARD_PINS, g);
    static const ls_pin_id_t MOVABLE[] = { LS_PIN_SPI_SCLK, LS_PIN_SPI_MOSI, LS_PIN_SPI_MISO,
                                           LS_PIN_GPS_RX, LS_PIN_GPS_TX };
    for (size_t i = 0; i < sizeof(MOVABLE) / sizeof(MOVABLE[0]); i++) {
        if (ls_pin(MOVABLE[i]) == g) return true;
        if (ls_pin_default(MOVABLE[i]) == g) return false;   /* moved away */
    }
    return listed(BOARD_PINS, g);
}

uint64_t ls_lora_port_keyboard_pins(const ls_lora_port_t *p)
{
    if (!p || !p->header) return 0;
    const int pins[] = { p->cs, p->busy, p->rst, p->irq_gpio };
    uint64_t mask = 0;
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++)
        if (pins[i] >= 0 && listed(KEYBOARD_PINS, pins[i])) mask |= 1ull << pins[i];
    return mask;
}

/* ------------------------------------------------------------- checking -- */

bool ls_lora_port_check(const ls_lora_port_t *p, char *why, size_t n)
{
    if (!p) { snprintf(why, n, "no port"); return false; }
    const struct { const char *name; int pin; bool need; } pins[] = {
        { "cs", p->cs, true }, { "busy", p->busy, true },
        { "rst", p->rst, false }, { "irq", p->irq_gpio, false },
    };
    ls_lora_port_t board;
    ls_lora_port_board(&board);
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        const int g = pins[i].pin;
        if (g == LS_LORA_PORT_NONE && !pins[i].need) continue;
        if (g == LS_LORA_PORT_RST_BOARD && i == 2) continue;
        if (g < 0 || g > GPIO_MAX) { snprintf(why, n, "%s: GPIO 0-%d", pins[i].name, GPIO_MAX); return false; }
        /* The board's own socket lines are allowed: header mode pointed at
           them is how it is tested without another module. */
        const bool socket = (i == 0 && g == board.cs) || (i == 1 && g == board.busy);
        if (!socket && board_pin(g)) {
            LS_SNPRINTF(fmt_ls_lora_port_gpio_is_the_board, why, n, "%s: GPIO %d is the board's own (bus, display, audio, SD or GPS)", pins[i].name, g);
            return false;
        }
        for (size_t j = 0; j < i; j++)
            if (pins[j].pin == g) { LS_SNPRINTF(t_ls_lora_port_s_and_s_are, why, n, "%s and %s are both GPIO %d", pins[j].name, pins[i].name, g); return false; }
    }
    if (p->rst == LS_LORA_PORT_RST_BOARD && p->header && p->cs != board.cs) {
        LS_SNPUTS(t_ls_lora_port_rst_board_resets_the, why, n, "rst=board resets the board's socket, not a header module: give it a GPIO");
        return false;
    }
    if (p->irq_dio != LS_LORA_PORT_NONE && (p->irq_dio < LR_DIO_MIN || p->irq_dio > LR_DIO_MAX)) {
        snprintf(why, n, "dio: DIO%d-%d", LR_DIO_MIN, LR_DIO_MAX);
        return false;
    }
    if (p->tcxo_code > 7) { snprintf(why, n, "tcxo: code 0-7"); return false; }
    if (p->rfsw_n > LS_LORA_PORT_RFSW_MAX) { LS_SNPRINTF(t_ls_lora_port_rfsw_at_most_d, why, n, "rfsw: at most %d entries", LS_LORA_PORT_RFSW_MAX); return false; }
    for (int i = 0; i < p->rfsw_n; i++) {
        const int d = p->rfsw[i].dio;
        if (d < LR_DIO_MIN || d > LR_DIO_MAX) { snprintf(why, n, "rfsw: DIO%d-%d", LR_DIO_MIN, LR_DIO_MAX); return false; }
        if (d == p->irq_dio) { LS_SNPRINTF(t_ls_lora_port_rfsw_dio_d_is, why, n, "rfsw: DIO%d is the interrupt", d); return false; }
        if (p->rfsw[i].config & ~0x1Fu) { LS_SNPUTS(t_ls_lora_port_rfsw_config_is_5, why, n, "rfsw: config is 5 bits (00-1F)"); return false; }
        /* the driver never transmits on the HF path */
        if (!LS_TX_UNLOCKED_BUILD && (p->rfsw[i].config & RFSW_TX_HF)) { LS_SNPRINTF(fmt_ls_lora_port_rfsw_dio_sets_the, why, n, "rfsw: DIO%d sets the HF transmit state, which is refused", d); return false; }
        for (int j = 0; j < i; j++)
            if (p->rfsw[j].dio == d) { snprintf(why, n, "rfsw: DIO%d twice", d); return false; }
    }
    return true;
}

/* -------------------------------------------------------------- parsing -- */

static bool num(const char *s, long lo, long hi, long *out)
{
    char *end = NULL;
    const long v = strtol(s, &end, 10);
    if (end == s || *end || v < lo || v > hi) return false;
    *out = v;
    return true;
}

bool ls_lora_port_parse(int argc, char **argv, const ls_lora_port_t *base,
                        ls_lora_port_t *out, char *why, size_t n)
{
    if (argc < 1) { LS_SNPUTS(t_ls_lora_port_onboard_header_cs_n, why, n, "onboard | header cs=N busy=N rst=N ..."); return false; }
    if (!strcmp(argv[0], "onboard")) {
        if (argc != 1) { LS_SNPUTS(t_ls_lora_port_onboard_takes_nothing_more, why, n, "onboard takes nothing more"); return false; }
        ls_lora_port_board(out);
        return true;
    }
    if (strcmp(argv[0], "header")) { snprintf(why, n, "onboard | header"); return false; }
    *out = *base;
    out->header = true;
    for (int i = 1; i < argc; i++) {
#ifdef LS_BOARD_LORA_CON1_CS
        /* the module presets; words after one still change any of its values.
           v02 is the older T-LR2021 V0.2, con1 the V0.3 and V1.0 in the board. */
        if (!strcmp(argv[i], "con1")) { con1_port(out, false); continue; }
        if (!strcmp(argv[i], "v02")) { con1_port(out, true); continue; }
#endif
        if (!strcmp(argv[i], "tlr2021")) { tlr2021_port(out); continue; }
        char key[8];
        const char *eq = strchr(argv[i], '=');
        if (!eq || eq == argv[i] || (size_t)(eq - argv[i]) >= sizeof(key)) { LS_SNPRINTF(t_ls_lora_port_s_want_key_value, why, n, "'%s': want key=value", argv[i]); return false; }
        memcpy(key, argv[i], (size_t)(eq - argv[i]));
        key[eq - argv[i]] = 0;
        const char *v = eq + 1;
        long x = 0;
        if (!strcmp(key, "cs") && num(v, 0, GPIO_MAX, &x)) out->cs = (int8_t)x;
        else if (!strcmp(key, "busy") && num(v, 0, GPIO_MAX, &x)) out->busy = (int8_t)x;
        else if (!strcmp(key, "rst") && !strcmp(v, "board")) out->rst = LS_LORA_PORT_RST_BOARD;
        else if (!strcmp(key, "rst") && num(v, 0, GPIO_MAX, &x)) out->rst = (int8_t)x;
        else if (!strcmp(key, "irq") && !strcmp(v, "none")) out->irq_gpio = LS_LORA_PORT_NONE;
        else if (!strcmp(key, "irq") && num(v, 0, GPIO_MAX, &x)) out->irq_gpio = (int8_t)x;
        else if (!strcmp(key, "dio") && !strcmp(v, "none")) out->irq_dio = LS_LORA_PORT_NONE;
        else if (!strcmp(key, "dio") && num(v, LR_DIO_MIN, LR_DIO_MAX, &x)) out->irq_dio = (int8_t)x;
        else if (!strcmp(key, "tcxo")) {
            /* "1.8" or "18": tenths of a volt */
            const char *dot = strchr(v, '.');
            long dv = -1;
            if (dot && dot[1] && !dot[2] && dot - v == 1 && v[0] >= '0' && v[0] <= '9' && dot[1] >= '0' && dot[1] <= '9')
                dv = (v[0] - '0') * 10 + (dot[1] - '0');
            else if (!dot) num(v, 0, 99, &dv);
            const int code = ls_lora_port_tcxo_code((int)dv);
            if (code < 0) { LS_SNPUTS(t_ls_lora_port_tcxo_1_6_1, why, n, "tcxo: 1.6 1.7 1.8 2.2 2.4 2.7 3.0 or 3.3"); return false; }
            out->tcxo_code = (uint8_t)code;
        } else if (!strcmp(key, "rfsw")) {
            /* "6:08,7:00,8:06,10:08" - DIO, then the config byte in hex */
            out->rfsw_n = 0;
            const char *s = v;
            while (*s) {
                char *end = NULL;
                const long d = strtol(s, &end, 10);
                if (end == s || *end != ':') { LS_SNPUTS(t_ls_lora_port_rfsw_dio_hex_dio, why, n, "rfsw: DIO:hex,DIO:hex"); return false; }
                s = end + 1;
                const long c = strtol(s, &end, 16);
                if (end == s || (*end && *end != ',')) { LS_SNPUTS(t_ls_lora_port_rfsw_dio_hex_dio, why, n, "rfsw: DIO:hex,DIO:hex"); return false; }
                if (out->rfsw_n >= LS_LORA_PORT_RFSW_MAX) { LS_SNPRINTF(t_ls_lora_port_rfsw_at_most_d, why, n, "rfsw: at most %d entries", LS_LORA_PORT_RFSW_MAX); return false; }
                out->rfsw[out->rfsw_n].dio = (uint8_t)(d < 0 || d > 255 ? 255 : d);
                out->rfsw[out->rfsw_n].config = (uint8_t)(c < 0 || c > 255 ? 255 : c);
                out->rfsw_n++;
                s = *end ? end + 1 : end;
            }
        } else {
            LS_SNPRINTF(t_ls_lora_port_s_cs_busy_rst, why, n, "'%s': cs busy rst irq dio tcxo rfsw", argv[i]);
            return false;
        }
    }
    return ls_lora_port_check(out, why, n);
}

void ls_lora_port_describe(const ls_lora_port_t *p, char *out, size_t n)
{
    if (!p->header) { snprintf(out, n, "onboard socket"); return; }
    char rst[12], irq[12], dio[8], sw[64] = "";
    if (p->rst == LS_LORA_PORT_RST_BOARD) snprintf(rst, sizeof(rst), "board");
    else snprintf(rst, sizeof(rst), "%d", p->rst);
    if (p->irq_gpio < 0) snprintf(irq, sizeof(irq), "none");
    else snprintf(irq, sizeof(irq), "%d", p->irq_gpio);
    if (p->irq_dio < 0) snprintf(dio, sizeof(dio), "none");
    else snprintf(dio, sizeof(dio), "%d", p->irq_dio);
    size_t at = 0;
    for (int i = 0; i < p->rfsw_n && at + 8 < sizeof(sw); i++)
        at += (size_t)snprintf(sw + at, sizeof(sw) - at, "%s%u:%02X", i ? "," : "", p->rfsw[i].dio, p->rfsw[i].config);
    const int dv = ls_lora_port_tcxo_dv(p->tcxo_code);
    LS_SNPRINTF(fmt_ls_lora_port_header_cs_busy_rst, out, n, "header cs=%d busy=%d rst=%s irq=%s dio=%s tcxo=%d.%d rfsw=%s", p->cs, p->busy, rst, irq, dio,
             dv / 10, dv % 10, p->rfsw_n ? sw : "none");
}

/* --------------------------------------------------------------- storage -- */

/* A 16-bit fold of the table word, kept in the port word: the two are saved
   as two NVS values, and one written without the other (a failed write, a
   reset between them) must read as nothing saved, not as a port with
   another port's table. Never zero when written, so a word from before the
   check existed (zero there) is still accepted. */
static uint16_t table_check(uint64_t b)
{
    const uint16_t c = (uint16_t)(b ^ (b >> 16) ^ (b >> 32) ^ (b >> 48));
    return c ? c : 1;
}

void ls_lora_port_pack(const ls_lora_port_t *p, uint64_t *a, uint64_t *b)
{
    uint64_t x = PORT_VERSION;
    x |= (uint64_t)(p->header ? 1 : 0) << 8;
    x |= (uint64_t)((uint8_t)p->cs & 0x7F) << 9;
    x |= (uint64_t)((uint8_t)p->busy & 0x7F) << 16;
    x |= (uint64_t)((uint8_t)(p->rst + 2) & 0x7F) << 23;
    x |= (uint64_t)((uint8_t)(p->irq_gpio + 1) & 0x7F) << 30;
    x |= (uint64_t)((uint8_t)(p->irq_dio + 1) & 0x0F) << 37;
    x |= (uint64_t)(p->tcxo_code & 7) << 41;
    x |= (uint64_t)(p->rfsw_n & 7) << 44;
    uint64_t y = 0;
    for (int i = 0; i < p->rfsw_n && i < LS_LORA_PORT_RFSW_MAX; i++)
        y |= (uint64_t)((p->rfsw[i].dio & 0x0F) | (p->rfsw[i].config & 0x1F) << 4) << (9 * i);
    x |= (uint64_t)table_check(y) << 47;
    *a = x;
    *b = y;
}

bool ls_lora_port_unpack(uint64_t a, uint64_t b, ls_lora_port_t *out)
{
    if ((a & 0xFF) != PORT_VERSION) return false;
    const uint16_t check = (uint16_t)((a >> 47) & 0xFFFF);
    if (check && check != table_check(b)) return false;
    memset(out, 0, sizeof(*out));
    out->header = (a >> 8) & 1;
    out->cs = (int8_t)((a >> 9) & 0x7F);
    out->busy = (int8_t)((a >> 16) & 0x7F);
    out->rst = (int8_t)((int)((a >> 23) & 0x7F) - 2);
    out->irq_gpio = (int8_t)((int)((a >> 30) & 0x7F) - 1);
    out->irq_dio = (int8_t)((int)((a >> 37) & 0x0F) - 1);
    out->tcxo_code = (uint8_t)((a >> 41) & 7);
    out->rfsw_n = (uint8_t)((a >> 44) & 7);
    for (int i = 0; i < out->rfsw_n; i++) {
        const unsigned e = (unsigned)((b >> (9 * i)) & 0x1FF);
        out->rfsw[i].dio = (uint8_t)(e & 0x0F);
        out->rfsw[i].config = (uint8_t)(e >> 4);
    }
    return true;
}

bool ls_lora_port_saved(ls_lora_port_t *out)
{
    uint64_t a = 0, b = 0;
    char why[96];
    if (settings_get_lora_port(&a, &b) && ls_lora_port_unpack(a, b, out) && ls_lora_port_check(out, why, sizeof(why)))
        return true;
    ls_lora_port_board(out);
    return false;
}

bool ls_lora_port_save(const ls_lora_port_t *p, char *why, size_t n)
{
    if (!ls_lora_port_check(p, why, n)) return false;
    uint64_t a, b;
    ls_lora_port_pack(p, &a, &b);
    if (!settings_set_lora_port(a, b)) { LS_SNPUTS(t_ls_lora_port_could_not_save_to, why, n, "could not save to NVS"); return false; }
    return true;
}

bool ls_lora_port_on_socket(const ls_lora_port_t *p)
{
    ls_lora_port_t board;
    ls_lora_port_board(&board);
    return p->cs == board.cs;
}

bool ls_lora_port_toggle(char *why, size_t n)
{
    ls_lora_port_t p;
    ls_lora_port_saved(&p);
    p.header = !p.header;
    /* With no module pins saved, header mode would drive the socket's own
       lines: the onboard radio under another name, which is what a header
       module's owner saw instead of their module (issue 11). */
    if (p.header && ls_lora_port_on_socket(&p) && ls_upin_get(LS_UP_SPI_CS) >= 0 &&
        ls_upin_get(LS_UP_SPI_BUSY) >= 0 && ls_upin_get(LS_UP_SPI_RST) >= 0) {
        /* the user pin map (PINS) says where an extra radio's lines are */
        ls_lora_port_board(&p);
        p.header = true;
        p.cs = (int8_t)ls_upin_get(LS_UP_SPI_CS);
        p.busy = (int8_t)ls_upin_get(LS_UP_SPI_BUSY);
        p.rst = (int8_t)ls_upin_get(LS_UP_SPI_RST);
        p.irq_gpio = (int8_t)ls_upin_get(LS_UP_SPI_IRQ);
    } else if (p.header && ls_lora_port_on_socket(&p)) {
#ifdef LS_BOARD_LORA_CON1_CS
        /* the board's own module on its CON1 header, the usual way one is
           wired, so the Settings row alone sets it up */
        con1_port(&p, false);
#else
        snprintf(why, n, "no header pins saved: 'lora port header cs=N busy=N rst=N' first");
        return false;
#endif
    }
    return ls_lora_port_save(&p, why, n);
}

#ifdef LS_BOARD_LORA_CON1_CS
static bool con1_table_is(const ls_lora_port_t *p, bool v02)
{
    if (!ls_lora_port_is_con1(p)) return false;
    ls_lora_port_t v;
    con1_port(&v, v02);
    if (v.rfsw_n != p->rfsw_n) return false;
    for (int i = 0; i < v.rfsw_n; i++)
        if (v.rfsw[i].dio != p->rfsw[i].dio || v.rfsw[i].config != p->rfsw[i].config) return false;
    return true;
}
#endif

bool ls_lora_port_is_v02(const ls_lora_port_t *p)
{
#ifdef LS_BOARD_LORA_CON1_CS
    return con1_table_is(p, true);
#else
    (void)p;
    return false;
#endif
}

bool ls_lora_port_is_v03(const ls_lora_port_t *p)
{
#ifdef LS_BOARD_LORA_CON1_CS
    return con1_table_is(p, false);
#else
    (void)p;
    return false;
#endif
}

bool ls_lora_port_same(const ls_lora_port_t *a, const ls_lora_port_t *b)
{
    if (a->header != b->header) return false;
    if (!a->header) return true;                 /* onboard: the board's own, whatever pins are kept */
    if (a->cs != b->cs || a->busy != b->busy || a->rst != b->rst || a->irq_gpio != b->irq_gpio ||
        a->irq_dio != b->irq_dio || a->tcxo_code != b->tcxo_code || a->rfsw_n != b->rfsw_n)
        return false;
    for (int i = 0; i < a->rfsw_n; i++)
        if (a->rfsw[i].dio != b->rfsw[i].dio || a->rfsw[i].config != b->rfsw[i].config) return false;
    return true;
}

bool ls_lora_port_next_module(char *why, size_t n)
{
#ifdef LS_BOARD_LORA_CON1_CS
    ls_lora_port_t p;
    ls_lora_port_saved(&p);
    if (ls_lora_port_on_socket(&p)) {
        /* nothing of the module saved yet: its pins and the V0.2 table, with
           the radio choice left as it is */
        const bool header = p.header;
        con1_port(&p, true);
        p.header = header;
        return ls_lora_port_save(&p, why, n);
    }
    if (!ls_lora_port_is_v02(&p) && !ls_lora_port_is_v03(&p)) {
        /* custom pins or a custom table: never overwritten from here */
        LS_SNPUTS(t_ls_lora_port_custom_settings_change_them, why, n, "custom settings: change them with 'lora port header ...'");
        return false;
    }
    con1_table(&p, !ls_lora_port_is_v02(&p));
    return ls_lora_port_save(&p, why, n);
#else
    snprintf(why, n, "no header module preset on this board");
    return false;
#endif
}

bool ls_lora_port_is_con1(const ls_lora_port_t *p)
{
#ifdef LS_BOARD_LORA_CON1_CS
    return p->cs == LS_BOARD_LORA_CON1_CS && p->busy == LS_BOARD_LORA_CON1_BUSY &&
           p->rst == LS_BOARD_LORA_CON1_RST;
#else
    (void)p;
    return false;
#endif
}

static ls_lora_port_t s_port;
static bool s_port_read;

const ls_lora_port_t *ls_lora_port(void)
{
    /* Read once, at the first radio start; a saved change waits for a boot.
       A saved onboard choice keeps its header pins for the next switch and
       uses the board's own lines. */
    if (!s_port_read) {
        ls_lora_port_t p;
        if (!ls_lora_port_saved(&p) || !p.header) ls_lora_port_board(&p);
#if defined(CONFIG_LS_LRB) && CONFIG_LS_LRB && defined(CONFIG_LS_LRA_IRQ) && CONFIG_LS_LRA_IRQ >= 0
        /* The dual-LR bench: the main module's interrupt DIO wired by the build,
           not the pin table (no settings write needed) */
        if (p.irq_gpio < 0) {
            p.irq_gpio = CONFIG_LS_LRA_IRQ;
            p.irq_dio = CONFIG_LS_LRA_IRQ_DIO;
            /* the Nano's table drives DIO8 as an RF switch; on the E80 nothing
               needs it, and the interrupt DIO must be only that */
            uint8_t n = 0;
            for (uint8_t i = 0; i < p.rfsw_n; i++)
                if (p.rfsw[i].dio != CONFIG_LS_LRA_IRQ_DIO) p.rfsw[n++] = p.rfsw[i];
            p.rfsw_n = n;
        }
#endif
        s_port = p;
        __atomic_store_n(&s_port_read, true, __ATOMIC_RELEASE);
    }
    return &s_port;
}

bool ls_lora_port_is_header(void) { return ls_lora_port()->header; }
/* The keypad asks at board bring-up, before settings are loaded, so this
   reads afresh until the radio has fixed the boot's port; caching what an
   early read saw would hide a saved header port for the whole boot. */
bool ls_lora_port_blocks_keyboard(void)
{
    if (__atomic_load_n(&s_port_read, __ATOMIC_ACQUIRE)) return ls_lora_port_keyboard_pins(&s_port) != 0;
    ls_lora_port_t p;
    if (!ls_lora_port_saved(&p) || !p.header) return false;
    return ls_lora_port_keyboard_pins(&p) != 0;
}

/* -------------------------------------------------------------- console -- */

static void print_keyboard(const ls_lora_port_t *p)
{
    const uint64_t kb = ls_lora_port_keyboard_pins(p);
    if (!kb) return;
    printf("lora port: GPIO");
    for (int g = 0; g <= GPIO_MAX; g++) if (kb & (1ull << g)) printf(" %d", g);
    LS_PRINTF(fmt_ls_lora_port_the_keyboard_s_so, " %s the keyboard's, so the keyboard and MixRF stay off in header mode\n",
           __builtin_popcountll(kb) > 1 ? "are" : "is");
}

#ifdef ESP_PLATFORM
static esp_err_t nvs_stats_job(void *ctx) { return nvs_get_stats(NULL, (nvs_stats_t *)ctx); }
#endif

/* How full the settings store is: a full one refuses new values. */
static void print_nvs(void)
{
#ifdef ESP_PLATFORM
    nvs_stats_t st;
    memset(&st, 0, sizeof(st));
    if (ls_nvs_run(nvs_stats_job, &st, 0) == ESP_OK)
        LS_PRINTF(fmt_ls_lora_port_lora_port_settings_store, "lora port: settings store %u of %u entries used, %u free\n",
               (unsigned)st.used_entries, (unsigned)st.total_entries, (unsigned)st.free_entries);
#endif
}

static void print_socket_note(void)
{
    LS_PUTS(msg_ls_lora_port_lora_port_cs_and, "lora port: cs and busy are the onboard socket's own lines, so this is the onboard radio; "
         "give a header module's pins with 'lora port header cs=N busy=N rst=N'");
}

/* Every T-LR2021 design feeds its TCXO from VCC, always on, so SetTcxoMode's
   voltage changes nothing there (SoftRF author, T-Display-P4 issue 20). It
   still matters for a module whose TCXO runs from the chip's VTCXO pin. */
static void print_tcxo_note(const ls_lora_port_t *p)
{
    if (p->header && ls_lora_port_is_con1(p))
        LS_PUTS(msg_ls_lora_port_lora_port_tcxo_has, "lora port: tcxo has no effect on LilyGO's T-LR2021 modules, their TCXO is always powered");
}

int ls_lora_port_command(int argc, char **argv)
{
    /* argv[0] "lora", argv[1] "port" */
    char line[160], why[112];
    const ls_lora_port_t *now = ls_lora_port();
    ls_lora_port_t next;
    const bool saved = ls_lora_port_saved(&next);
    if (argc <= 2) {
        ls_lora_port_describe(now, line, sizeof(line));
        LS_PRINTF(t_ls_lora_port_lora_port_this_boot, "lora port: this boot %s\n", line);
        ls_lora_port_t eff = next;
        if (!eff.header) ls_lora_port_board(&eff);
        ls_lora_port_describe(&eff, line, sizeof(line));
        LS_PRINTF(t_ls_lora_port_lora_port_next_boot, "lora port: next boot %s%s\n", line, saved ? "" : " (nothing saved)");
        if (eff.header && ls_lora_port_on_socket(&eff)) print_socket_note();
        print_tcxo_note(&eff);
        if (saved && !next.header && !ls_lora_port_on_socket(&next)) {
            ls_lora_port_t h = next;
            h.header = true;
            ls_lora_port_describe(&h, line, sizeof(line));
            LS_PRINTF(t_ls_lora_port_lora_port_header_pins, "lora port: header pins kept: %s\n", line);
        }
        print_keyboard(now);
        print_nvs();
        LS_PUTS(msg_ls_lora_port_usage_lora_port_onboard, "usage: lora port onboard | header [con1|v02] [cs=N busy=N rst=N|board irq=N|none dio=5-11|none "
             "tcxo=1.6..3.3 rfsw=DIO:hex,...]");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[2], "onboard")) {
        /* the header pins stay saved, for 'lora port header' or the settings
           toggle to come back to */
        ls_lora_port_t want = next;
        want.header = false;
        if (!ls_lora_port_save(&want, why, sizeof(why))) { printf("lora port: %s\n", why); return 1; }
        LS_FPUTS(msg_ls_lora_port_lora_port_saved_onboard, "lora port: saved onboard socket - reboot to use it\n", stdout);
        return 0;
    }
    /* A header line starts from what was saved, so changing one pin does not
       mean typing all of them. */
    ls_lora_port_t base = next;
    base.header = true;
    ls_lora_port_t want;
    if (!ls_lora_port_parse(argc - 2, argv + 2, &base, &want, why, sizeof(why))) {
        printf("lora port: %s\n", why);
        return 1;
    }
    if (!ls_lora_port_save(&want, why, sizeof(why))) {
        printf("lora port: %s\n", why);
        return 1;
    }
    ls_lora_port_describe(&want, line, sizeof(line));
    LS_PRINTF(t_ls_lora_port_lora_port_saved_s, "lora port: saved %s - reboot to use it\n", line);
    if (ls_lora_port_on_socket(&want)) print_socket_note();
    print_tcxo_note(&want);
    print_keyboard(&want);
    return 0;
}
