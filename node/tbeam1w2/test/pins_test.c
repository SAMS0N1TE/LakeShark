/* Pin map host test: main/pins_core.c (roles, rules, pins.txt, the manifest
 * section). Run: python node/tbeam1w2/test/run_pins_test.py [manifest.elf] */
#include "pins_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(c) do { checks++; if(!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while(0)

static int ok_map(const int8_t *m) { char w[PINS_ERR_MAX]; return pins_check(m, w, sizeof(w)) == 0; }
static const char *why_map(const int8_t *m) { static char w[PINS_ERR_MAX]; w[0] = 0; pins_check(m, w, sizeof(w)); return w; }

int main(int argc, char **argv)
{
    int8_t m[PR_N], d[PR_N];
    char w[PINS_ERR_MAX];
    pins_defaults(d);

    /* defaults: today's wiring (JOYSTICK.md) and valid */
    CHECK(d[PR_KEYS_BTNS] == 2 && d[PR_KEYS_PRESS] == 47);
    CHECK(d[PR_STICK_SDA] == 8 && d[PR_STICK_SCL] == 9 && d[PR_I2C_SDA] == 8 && d[PR_I2C_SCL] == 9);
    CHECK(d[PR_UART_RX] == -1 && d[PR_BUZZER] == -1 && d[PR_LED] == -1);
    CHECK(ok_map(d));

    /* pin words */
    CHECK(pins_parse_pin("47") == 47 && pins_parse_pin("IO47") == 47 && pins_parse_pin("gpio47") == 47);
    CHECK(pins_parse_pin("P5-6") == 47 && pins_parse_pin("p5-15") == 2 && pins_parse_pin("P5-4") == 9);
    CHECK(pins_parse_pin("P5-11") == -2 && pins_parse_pin("P5-1") == -2);   /* 3V3, VBUS */
    CHECK(pins_parse_pin("off") == -1 && pins_parse_pin("-") == -1 && pins_parse_pin("NONE") == -1);
    CHECK(pins_parse_pin("49") == -2 && pins_parse_pin("x2") == -2 && pins_parse_pin("") == -2 && pins_parse_pin("IO") == -2);
    CHECK(pins_find("KEYS_PRESS") == PR_KEYS_PRESS && pins_find("nope") == -1);
    CHECK(pins_p5(2) == 15 && pins_p5(47) == 6 && pins_p5(21) == 0);

    /* board pins are refused, whatever the role */
    static const int board[] = {0, 1, 3, 4, 5, 6, 7, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 26, 33, 38, 40, 41};
    for(size_t i = 0; i < sizeof(board) / sizeof(board[0]); i++)
        for(int r = 0; r < PR_N; r++) CHECK(pins_check_role(d, r, board[i], w, sizeof(w)) != NULL);
    CHECK(pins_check_role(d, PR_LED, 41, w, sizeof(w)) && strstr(w, "FAN"));
    CHECK(pins_check_role(d, PR_LED, 18, w, sizeof(w)) && strstr(w, "LED"));
    CHECK(pins_check_role(d, PR_BUTTON, 7, w, sizeof(w)) && strstr(w, "PPS"));
    /* straps, and pins not on the header */
    CHECK(pins_check_role(d, PR_LED, 45, w, sizeof(w)) && strstr(w, "STRAP"));
    CHECK(pins_check_role(d, PR_LED, 46, w, sizeof(w)) && strstr(w, "STRAP"));
    CHECK(pins_check_role(d, PR_LED, 21, w, sizeof(w)) && strstr(w, "NOT ON P5"));
    /* the OLED bus: SDA roles on 8, SCL roles on 9, nothing else */
    CHECK(!pins_check_role(d, PR_I2C_SDA, 8, w, sizeof(w)) && !pins_check_role(d, PR_STICK_SCL, 9, w, sizeof(w)));
    CHECK(pins_check_role(d, PR_I2C_SDA, 9, w, sizeof(w)) && pins_check_role(d, PR_I2C_SCL, 8, w, sizeof(w)));
    CHECK(pins_check_role(d, PR_LED, 8, w, sizeof(w)) && strstr(w, "OLED"));
    CHECK(pins_check_role(d, PR_UART_RX, 9, w, sizeof(w)) != NULL);
    /* ADC roles need ADC1: IO2 is the one free */
    CHECK(!pins_check_role(d, PR_KEYS_BTNS, 2, w, sizeof(w)));
    memcpy(m, d, sizeof(m)); m[PR_KEYS_BTNS] = -1;
    CHECK(pins_check_role(m, PR_KEYS_BTNS, 47, w, sizeof(w)) && strstr(w, "ADC1"));
    CHECK(pins_check_role(m, PR_KEYS_BTNS, 39, w, sizeof(w)) && strstr(w, "ADC1"));

    /* two roles on one pin: refused, but for one I2C line of one bus */
    CHECK(pins_check_role(d, PR_LED, 47, w, sizeof(w)) && strstr(w, "KEYS PRESS"));
    memcpy(m, d, sizeof(m)); m[PR_LED] = 48; m[PR_BUZZER] = 48;
    CHECK(!ok_map(m) && strstr(why_map(m), "IO48"));
    memcpy(m, d, sizeof(m)); m[PR_STICK_SDA] = 47; m[PR_STICK_SCL] = 48; m[PR_KEYS_PRESS] = 39;
    m[PR_I2C_SDA] = 47; m[PR_I2C_SCL] = 48;
    CHECK(ok_map(m));                                     /* stick and sensors on one bus off the OLED */
    m[PR_I2C_SDA] = 48; m[PR_I2C_SCL] = 47;
    CHECK(!ok_map(m));                                    /* SDA of one on SCL of the other */
    memcpy(m, d, sizeof(m)); m[PR_KEYS_PRESS] = 39; m[PR_STICK_SDA] = 47; m[PR_STICK_SCL] = 48;
    CHECK(ok_map(m));                                     /* stick off the OLED bus, sensors on it */
    m[PR_I2C_SDA] = 42; m[PR_I2C_SCL] = 2; m[PR_KEYS_BTNS] = -1;
    CHECK(!ok_map(m) && strstr(why_map(m), "ONE I2C BUS"));   /* three buses: the S3 has two ports */
    memcpy(m, d, sizeof(m)); m[PR_I2C_SCL] = -1;
    CHECK(!ok_map(m) && strstr(why_map(m), "PAIR"));
    memcpy(m, d, sizeof(m)); m[PR_STICK_SCL] = 48;           /* same SDA, other SCL */
    CHECK(!ok_map(m));
    memcpy(m, d, sizeof(m)); m[PR_UART_RX] = 44; m[PR_UART_TX] = 43; m[PR_LED] = 48; m[PR_BUTTON] = 39; m[PR_BUZZER] = 42;
    CHECK(ok_map(m));                                     /* a full, legal header */

    /* the stick walk: OFF, then P5 order, only pins the role may take */
    memcpy(m, d, sizeof(m));
    m[PR_LED] = -1;
    int seen[64] = {0}, p = -1, n = 0;
    for(int i = 0; i < 20; i++) {
        m[PR_LED] = (int8_t)(p = pins_next(m, PR_LED, 1));
        if(p >= 0 && !seen[p]++) n++;
        CHECK(ok_map(m));
    }
    CHECK(n == 5 && seen[48] && seen[39] && seen[42] && seen[44] && seen[43] && !seen[47] && !seen[2] && !seen[45]);
    m[PR_LED] = -1;
    CHECK(pins_next(m, PR_LED, -1) == 43 && pins_next(m, PR_LED, 1) == 48);
    m[PR_KEYS_BTNS] = 2;
    CHECK(pins_next(m, PR_KEYS_BTNS, 1) == -1 && pins_next(m, PR_KEYS_BTNS, -1) == -1);   /* ADC: IO2 or OFF */
    CHECK(pins_next(m, PR_I2C_SDA, 1) != 9);

    /* pins.txt: format, parse back, the same map */
    memcpy(m, d, sizeof(m)); m[PR_UART_RX] = 44; m[PR_LED] = 48;
    char txt[PINS_TEXT_MAX];
    const int len = pins_format(m, txt, sizeof(txt));
    CHECK(len > 200 && len < (int)sizeof(txt) && strstr(txt, "uart_rx IO44") && strstr(txt, "buzzer off"));
    int8_t back[PR_N];
    int unk = -1;
    pins_defaults(back);
    CHECK(pins_parse(txt, back, w, sizeof(w), &unk) == 0 && unk == 0 && !memcmp(back, m, sizeof(m)));
    /* hand-written lines: comments, case, P5 names, = and :, CRLF; unlisted roles keep theirs */
    pins_defaults(back);
    CHECK(pins_parse("# mine\r\nLED P5-7\r\n  buzzer = IO42  # beep\nservo:off\n\nfuture_role 5\n", back, w, sizeof(w), &unk) == 0);
    CHECK(back[PR_LED] == 48 && back[PR_BUZZER] == 42 && back[PR_SERVO] == -1 && back[PR_KEYS_PRESS] == 47 && unk == 1);
    /* bad lines are counted, the first is named */
    pins_defaults(back);
    CHECK(pins_parse("led 48\nbuzzer P5-11\nled\n", back, w, sizeof(w), &unk) == 2 && strstr(w, "LINE 2"));
    /* a parsed map can still break the rules: pins_check is the gate */
    pins_defaults(back);
    CHECK(pins_parse("led 47\n", back, w, sizeof(w), &unk) == 0 && !ok_map(back));
    CHECK(pins_parse("", back, w, sizeof(w), &unk) == 0);

    /* the manifest section: a tiny hand-made ELF32 with .napp_pins */
    {
        static uint8_t e[512];
        memset(e, 0, sizeof(e));
        memcpy(e, "\x7f" "ELF\x01\x01\x01", 7);
        const char strs[] = "\0.shstrtab\0.napp_pins\0";
        const char pins[] = "led\nbutton buzzer\0";
        memcpy(e + 100, strs, sizeof(strs));
        memcpy(e + 140, pins, sizeof(pins));
        const uint32_t shoff = 200;
        e[0x20] = (uint8_t)shoff;
        e[0x2E] = 40; e[0x30] = 3; e[0x32] = 1;
        uint8_t *s1 = e + shoff + 40, *s2 = e + shoff + 80;
        s1[0] = 1; s1[16] = 100; s1[20] = (uint8_t)sizeof(strs);
        s2[0] = 11; s2[16] = 140; s2[20] = (uint8_t)sizeof(pins);
        char out[64];
        CHECK(pins_elf_roles(e, sizeof(e), out, sizeof(out)) == 1 && !strcmp(out, "led button buzzer"));
        s2[0] = 1;   /* no such section now */
        CHECK(pins_elf_roles(e, sizeof(e), out, sizeof(out)) == 0 && !out[0]);
        e[0x20] = 250; e[0x21] = 1;   /* section headers past the end */
        CHECK(pins_elf_roles(e, sizeof(e), out, sizeof(out)) == -1);
        CHECK(pins_elf_roles((const uint8_t *)"nope", 4, out, sizeof(out)) == -1);
    }
    /* a real app built by napp.py, when the runner passes one */
    if(argc > 2) {
        FILE *f = fopen(argv[1], "rb");
        static uint8_t img[600000];
        const size_t got = f ? fread(img, 1, sizeof(img), f) : 0;
        if(f) fclose(f);
        char out[128];
        CHECK(got > 0 && pins_elf_roles(img, got, out, sizeof(out)) == 1);
        printf("manifest of %s: \"%s\"\n", argv[1], out);
        CHECK(!strcmp(out, argv[2]));
    }

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
