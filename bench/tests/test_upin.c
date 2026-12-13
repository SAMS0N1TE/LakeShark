/* LS_TEST_SOURCES: ls_upin.c
 *
 * The user pin map (PINS, /sdcard/lakeshark/pins.txt): the file's parse,
 * the board's blocked pins with their reasons, and the rule that two roles
 * never share a pin unless both are the same line of one I2C bus. Built
 * twice: as the T-Display-P4 (a listed header) and as the P4-NANO (runtime
 * wiring through the dynamic hook, GPIO45 the SD power switch).
 */

#include "ls_test.h"
#include "ls_upin.h"
#include "ls_board.h"

#include <string.h>

static int role(const char *name) { return ls_upin_find(name, strlen(name)); }

static const char *blocked(int g, const char *r) { return ls_upin_blocked(g, role(r)); }

LS_CASE(roles_have_names_and_kinds)
{
    LS_EQ_INT(LS_UP_I2C_SDA, role("i2c2.sda"));
    LS_EQ_INT(LS_UP_ADC2, role("adc2"));
    LS_EQ_INT(-1, role("i2c2"));
    LS_EQ_INT(-1, role("i2c2.sdax"));
    LS_EQ_INT(LS_UPK_SDA, ls_upin_kind(LS_UP_I2C_SDA));
    LS_EQ_INT(LS_UPK_PWM, ls_upin_kind(LS_UP_BUZZER));
    LS_EQ_INT(LS_UPK_IN, ls_upin_kind(LS_UP_SPI_BUSY));
    for (int r = 0; r < LS_UPIN_ROLES; r++) {
        LS_CHECK(ls_upin_name(r) != NULL);
        LS_EQ_INT(r, role(ls_upin_name(r)));
    }
    LS_CHECK(ls_upin_name(LS_UPIN_ROLES) == NULL);
}

LS_CASE(no_file_means_nothing_mapped)
{
    ls_upin_map_t m;
    char errs[128];
    LS_EQ_INT(0, ls_upin_parse("", &m, errs, sizeof errs));
    for (int r = 0; r < LS_UPIN_ROLES; r++) LS_EQ_INT(LS_UPIN_NONE, m.g[r]);
    LS_EQ_STR("", errs);
    LS_EQ_INT(0, ls_upin_parse("# only a comment\n\n   \n", &m, errs, sizeof errs));
}

LS_CASE(strap_and_console_pins_are_blocked_everywhere)
{
    const char *b = blocked(36, "btn1");
    LS_CHECK(b && strstr(b, "flashing"));
    LS_CHECK(blocked(37, "uart.tx") && strstr(blocked(37, "uart.tx"), "console"));
    LS_CHECK(blocked(38, "uart.rx") != NULL);
    LS_CHECK(blocked(34, "led1") && strstr(blocked(34, "led1"), "strap"));
    LS_CHECK(blocked(-1, "led1") != NULL);
    LS_CHECK(blocked(55, "led1") != NULL);
}

LS_CASE(adc_needs_an_adc_pin)
{
    const char *b = blocked(26, "adc1");
    LS_CHECK(b && strstr(b, "ADC"));
}

LS_CASE(two_roles_never_share_a_pin)
{
    ls_upin_map_t m;
    ls_upin_clear(&m);
    m.g[LS_UP_LED1] = 26;
    char why[64];
    LS_CHECK(!ls_upin_check(&m, LS_UP_BTN1, 26, why, sizeof why));
    LS_CHECK(strstr(why, "led1") != NULL);
    LS_CHECK(ls_upin_check(&m, LS_UP_LED1, 26, why, sizeof why));   /* itself */
    LS_CHECK(ls_upin_check(&m, LS_UP_BTN1, LS_UPIN_NONE, why, sizeof why));
    /* SDA and SCL of one bus are still two pins */
    ls_upin_clear(&m);
    m.g[LS_UP_I2C_SDA] = 27;
    LS_CHECK(!ls_upin_check(&m, LS_UP_I2C_SCL, 27, why, sizeof why));
}

LS_CASE(i2c_lines_may_share_the_board_bus)
{
    ls_upin_map_t m;
    char errs[256];
    char text[96];
    snprintf(text, sizeof text, "i2c2.sda %d\ni2c2.scl %d\n", LS_BOARD_I2C_SDA_GPIO, LS_BOARD_I2C_SCL_GPIO);
    LS_EQ_INT(0, ls_upin_parse(text, &m, errs, sizeof errs));
    LS_EQ_INT(LS_BOARD_I2C_SDA_GPIO, m.g[LS_UP_I2C_SDA]);
    LS_EQ_INT(LS_BOARD_I2C_SCL_GPIO, m.g[LS_UP_I2C_SCL]);
    /* the same bus but the other line, or anything not I2C: refused */
    LS_CHECK(blocked(LS_BOARD_I2C_SDA_GPIO, "i2c2.scl") != NULL);
    LS_CHECK(blocked(LS_BOARD_I2C_SDA_GPIO, "uart.rx") != NULL);
}

LS_CASE(parse_reports_each_bad_line_and_keeps_the_rest)
{
    ls_upin_map_t m;
    char errs[512];
    const char *text =
        "# my add-ons\n"
        "led1 26   # a red LED\n"
        "btn1 = 36\n"            /* line 3: strap */
        "uart.rx: gpio25\n"
        "bogus 12\n"             /* line 5: unknown */
        "btn2 26\n"              /* line 6: led1 has it */
        "adc1 IO27\n"            /* line 7: no ADC on 27 */
        "led2\n"                 /* line 8: no value */
        "pwm1 99\n"              /* line 9: range */
        "pwm2 none\n"
        "buzzer 27 extra\n";     /* line 11: trailing word */
    const int bad = ls_upin_parse(text, &m, errs, sizeof errs);
    LS_EQ_INT(7, bad);
    LS_EQ_INT(26, m.g[LS_UP_LED1]);
    LS_EQ_INT(25, m.g[LS_UP_UART_RX]);
    LS_EQ_INT(LS_UPIN_NONE, m.g[LS_UP_BTN1]);
    LS_EQ_INT(LS_UPIN_NONE, m.g[LS_UP_BTN2]);
    LS_EQ_INT(LS_UPIN_NONE, m.g[LS_UP_ADC1]);
    LS_EQ_INT(LS_UPIN_NONE, m.g[LS_UP_PWM2]);
    LS_CHECK(strstr(errs, "line 3: btn1 GPIO36") != NULL);
    LS_CHECK(strstr(errs, "line 5: unknown role") != NULL);
    LS_CHECK(strstr(errs, "line 6: btn2 GPIO26 is led1") != NULL);
    LS_CHECK(strstr(errs, "line 7: adc1") != NULL);
    LS_CHECK(strstr(errs, "line 8:") != NULL);
    LS_CHECK(strstr(errs, "line 9: GPIO 0-54") != NULL);
    LS_CHECK(strstr(errs, "line 11:") != NULL);
}

LS_CASE(last_line_for_a_role_wins_and_crlf_reads)
{
    ls_upin_map_t m;
    LS_EQ_INT(0, ls_upin_parse("led1 25\r\nled1 26\r\n", &m, NULL, 0));
    LS_EQ_INT(26, m.g[LS_UP_LED1]);
}

LS_CASE(format_reads_back_the_same_map)
{
    ls_upin_map_t m, back;
    ls_upin_clear(&m);
    m.g[LS_UP_LED1] = 26;
    m.g[LS_UP_UART_RX] = 25;
    char text[1024];
    const size_t n = ls_upin_format(&m, text, sizeof text);
    LS_CHECK(n > 0 && n < sizeof text);
    LS_CHECK(strstr(text, "led1 26\n") != NULL);
    LS_CHECK(strstr(text, "adc2 none\n") != NULL);
    LS_EQ_INT(0, ls_upin_parse(text, &back, NULL, 0));
    LS_CHECK(!memcmp(&m, &back, sizeof m));
    /* a short buffer never overruns */
    char tiny[16];
    LS_CHECK(ls_upin_format(&m, tiny, sizeof tiny) <= sizeof tiny);
}

LS_CASE(errs_never_overrun)
{
    ls_upin_map_t m;
    char errs[24];
    memset(errs, 'x', sizeof errs);
    LS_CHECK(ls_upin_parse("a 1\nb 2\nc 3\nd 4\n", &m, errs, sizeof errs) == 4);
    LS_CHECK(memchr(errs, 0, sizeof errs) != NULL);
}

#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4)
LS_CASE(tdisplay_board_pins_say_why)
{
    LS_CHECK(blocked(53, "led1") == NULL);
    LS_CHECK(blocked(25, "uart.rx") == NULL);
    LS_CHECK(blocked(54, "adc1") == NULL);              /* EXTEN_ADC1, ADC2 on the P4 */
    LS_CHECK(strstr(blocked(39, "led1"), "SD card"));
    LS_CHECK(strstr(blocked(46, "led1"), "keyboard"));
    LS_CHECK(strstr(blocked(48, "btn1"), "keyboard"));
    LS_CHECK(strstr(blocked(24, "spi.cs"), "radio"));
    LS_CHECK(strstr(blocked(6, "spi.busy"), "radio"));
    LS_CHECK(strstr(blocked(2, "spi.cs"), "radio"));
    LS_CHECK(strstr(blocked(22, "uart.rx"), "GPS"));
    LS_CHECK(strstr(blocked(51, "pwm1"), "display"));
    LS_CHECK(strstr(blocked(9, "led1"), "audio"));
    LS_CHECK(strstr(blocked(20, "i2c2.sda"), "I2C"));      /* the codec's bus */
    LS_CHECK(strstr(blocked(5, "led1"), "header"));
    LS_CHECK(ls_upin_on_header(26) && !ls_upin_on_header(5));
}

static const char *module_on_header(int g, int r)
{
    /* as the firmware's hook says it for a LoRa module on CON1: the spi.*
       roles drive it, nothing else may */
    if ((g == 27 || g == 33) && (r < LS_UP_SPI_CS || r > LS_UP_SPI_RST)) return "LoRa module";
    return NULL;
}

/* The card file: SAVE writes it, boot reads it back, a hand-edited line the
   board cannot use is left out and said. (One board's test touches the
   file, so the two binaries never race on it.) */
#ifdef _WIN32
#include <direct.h>
#define mkdir_(d) _mkdir(d)
#else
#include <sys/stat.h>
#define mkdir_(d) mkdir(d, 0777)
#endif
#include <stdio.h>
LS_CASE(save_then_load_round_trips_through_the_card)
{
    mkdir_("sdcard");
    remove(LS_UPIN_PATH);
    ls_upin_load();
    LS_EQ_INT(ls_upin_get(LS_UP_LED1), LS_UPIN_NONE);
    LS_EQ_STR(ls_upin_errors(), "");

    ls_upin_map_t m;
    char why[64];
    ls_upin_clear(&m);
    m.g[LS_UP_LED1] = 26;
    m.g[LS_UP_ADC1] = 53;
    LS_CHECK(ls_upin_save(&m, why, sizeof(why)));
    LS_EQ_INT(ls_upin_get(LS_UP_LED1), 26);          /* in use at once */
    ls_upin_load();
    LS_EQ_INT(ls_upin_get(LS_UP_LED1), 26);          /* and after a boot */
    LS_EQ_INT(ls_upin_get(LS_UP_ADC1), 53);
    LS_EQ_INT(ls_upin_get(LS_UP_BTN1), LS_UPIN_NONE);

    m.g[LS_UP_BTN1] = 26;                            /* two roles, one pin */
    LS_CHECK(!ls_upin_save(&m, why, sizeof(why)));
    LS_CHECK(strstr(why, "led1") != NULL);
    LS_EQ_INT(ls_upin_get(LS_UP_BTN1), LS_UPIN_NONE); /* nothing changed */

    FILE *f = fopen(LS_UPIN_PATH, "wb");
    LS_CHECK(f != NULL);
    fputs("led1 25\nbtn1 36\nbogus 3\n", f);
    fclose(f);
    ls_upin_load();
    LS_EQ_INT(ls_upin_get(LS_UP_LED1), 25);
    LS_EQ_INT(ls_upin_get(LS_UP_BTN1), LS_UPIN_NONE);
    LS_CHECK(strstr(ls_upin_errors(), "line 2") != NULL);
    LS_CHECK(strstr(ls_upin_errors(), "line 3") != NULL);
    remove(LS_UPIN_PATH);
    ls_upin_load();
}

/* PINS draws the header in board order, one housing per connector. */
LS_CASE(tdisplay_header_is_drawn_in_board_order_by_connector)
{
    int8_t pins[LS_UPIN_GPIO_MAX + 1];
    const int n = ls_upin_header_pins(pins, (int)sizeof(pins));
    LS_EQ_INT(12, n);
    LS_EQ_INT(25, pins[0]);
    LS_EQ_INT(54, pins[7]);
    LS_EQ_INT(45, pins[8]);
    LS_EQ_INT(48, pins[11]);
    LS_CHECK(ls_upin_header_part(0) && strstr(ls_upin_header_part(0), "CON1"));
    LS_CHECK(ls_upin_header_part(1) == NULL);
    LS_CHECK(ls_upin_header_part(8) && strstr(ls_upin_header_part(8), "P2"));
    LS_CHECK(ls_upin_header_part(10) && strstr(ls_upin_header_part(10), "P1"));
    LS_CHECK(ls_upin_header_part(12) == NULL);
    LS_EQ_INT(4, ls_upin_header_pins(pins, 4));               /* never past the caller's room */
}

LS_CASE(tdisplay_dynamic_reasons_come_last)
{
    ls_upin_set_dyn(module_on_header);
    LS_CHECK(strstr(blocked(27, "led1"), "LoRa module"));
    LS_CHECK(blocked(27, "spi.rst") == NULL);
    LS_CHECK(strstr(blocked(36, "led1"), "strap"));          /* the board's reason first */
    ls_upin_map_t m;
    char errs[128];
    LS_EQ_INT(1, ls_upin_parse("spi.busy 33\nled2 27\n", &m, errs, sizeof errs));
    LS_EQ_INT(33, m.g[LS_UP_SPI_BUSY]);
    LS_CHECK(strstr(errs, "line 2: led2 GPIO27: LoRa module") != NULL);
    ls_upin_set_dyn(NULL);
}
#endif

#if defined(CONFIG_LS_BOARD_P4_NANO)
static const char *nano_wiring(int g, int r)
{
    (void)r;
    return g == 47 ? "wiring lora.cs" : NULL;    /* what ls_pins says this boot */
}

/* No listed header: every GPIO in number order, no connector names. */
LS_CASE(nano_header_is_every_gpio_without_connectors)
{
    int8_t pins[LS_UPIN_GPIO_MAX + 1];
    LS_EQ_INT(LS_UPIN_GPIO_MAX + 1, ls_upin_header_pins(pins, (int)sizeof(pins)));
    LS_EQ_INT(0, pins[0]);
    LS_EQ_INT(LS_UPIN_GPIO_MAX, pins[LS_UPIN_GPIO_MAX]);
    LS_CHECK(ls_upin_header_part(0) == NULL);
}

LS_CASE(nano_board_pins_say_why)
{
    LS_CHECK(strstr(blocked(45, "led1"), "SD power"));
    LS_CHECK(strstr(blocked(40, "led1"), "SD card"));
    LS_CHECK(strstr(blocked(50, "led1"), "Ethernet"));
    LS_CHECK(strstr(blocked(15, "led1"), "C5"));
    LS_CHECK(blocked(26, "led1") == NULL);           /* the left header */
    LS_CHECK(blocked(20, "adc2") == NULL);
    LS_CHECK(strstr(blocked(53, "led1"), "audio"));  /* the amplifier enable */
    LS_CHECK(blocked(48, "btn1") == NULL);           /* LDO 4, but free */
    LS_CHECK(ls_upin_ldo4(48) && !ls_upin_ldo4(38) && !ls_upin_ldo4(49));
    ls_upin_set_dyn(nano_wiring);
    LS_CHECK(strstr(blocked(47, "spi.cs"), "lora.cs"));
    ls_upin_set_dyn(NULL);
    LS_CHECK(blocked(47, "spi.cs") == NULL);
}
#endif
