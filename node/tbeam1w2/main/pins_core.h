/* The node's pin map, pure C (host tests build it: test/run_pins_test.py).
 *
 * Named roles (what a part is) sit on pins of the T-Beam 1W2's P5 header.
 * The map is kept as text, one "role pin" a line: /node/pins.txt on the SD
 * card and the same text in NVS. The defaults are the wiring of fw 0.11.0
 * (JOYSTICK.md), so a node with no file behaves as before.
 *
 * Rules (pins_check): a role sits on a header pin that the board does not
 * use and that is not a strapping pin; an ADC role needs an ADC1 pin; two
 * roles never share a pin, except I2C lines of one bus (two SDA roles on one
 * pin, with their SCL roles on one pin too). IO8 / IO9 are the OLED's bus:
 * only an SDA role on IO8 and an SCL role on IO9 may use them. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* what a role needs from its pin */
enum { PK_ADC, PK_IN, PK_OUT, PK_PWM, PK_IO, PK_SDA, PK_SCL, PK_RX, PK_TX };

/* New roles go last: napp.py reads the names from pins_core.c. */
enum {
    PR_KEYS_BTNS, PR_KEYS_PRESS, PR_STICK_SDA, PR_STICK_SCL, PR_I2C_SDA, PR_I2C_SCL, PR_UART_RX, PR_UART_TX,
    PR_BUZZER, PR_LED, PR_SERVO, PR_BUTTON, PR_AUX1, PR_AUX2,
    PR_N
};

typedef struct {
    const char *name;    /* in pins.txt, napp_pin() and the app manifest */
    uint8_t kind;        /* PK_* */
    int8_t def;          /* the default pin, -1: off */
    const char *label;   /* SETTINGS > PINS row, up to 10 characters */
    const char *hint;    /* what it is, upper case, up to 22 characters */
} pin_role_t;
extern const pin_role_t PIN_ROLES[PR_N];

#define PINS_TEXT_MAX 2048
#define PINS_ERR_MAX 48

void pins_defaults(int8_t map[PR_N]);
int pins_find(const char *name);                 /* role index, -1: none */
int pins_p5(int gpio);                           /* its P5 position (1..15), 0: not on P5 */
const char *pins_board_use(int gpio);            /* what the board uses it for, NULL: free */
void pins_pin_str(int gpio, char *b, size_t n);  /* "IO47" or "OFF" */
int pins_parse_pin(const char *s);               /* 47, IO47, GPIO47, P5-6; -1 off; -2 not a pin */

/* role r on pin p in map: NULL when allowed, else why not (upper case) */
const char *pins_check_role(const int8_t map[PR_N], int r, int p, char *why, size_t n);
/* the whole map: 0 when it is good, else the number of problems, the first in why */
int pins_check(const int8_t map[PR_N], char *why, size_t n);
/* the next pin for role r in direction dir (OFF first, then the header in
 * P5 order) that pins_check_role allows; the current pin when none is */
int pins_next(const int8_t map[PR_N], int r, int dir);

/* "role pin" lines onto map (unlisted roles keep their value). Returns the
 * number of bad lines (first in err); *unknown counts roles this firmware
 * does not know, which are skipped. A map with bad lines is not to be used. */
int pins_parse(const char *text, int8_t map[PR_N], char *err, size_t errn, int *unknown);
int pins_format(const int8_t map[PR_N], char *out, size_t n);   /* the pins.txt text */

/* I2C buses: which pair (sda, scl) a bus role pair uses; -1 when off */
enum { PB_STICK, PB_USER };
void pins_bus(const int8_t map[PR_N], int bus, int *sda, int *scl);

/* An SD app's manifest: the roles in its ELF's ".napp_pins" section (napp.py
 * puts it there from napp.json), space separated into out. 1: found, 0: none,
 * -1: not an ELF32 file. */
int pins_elf_roles(const uint8_t *img, size_t len, char *out, size_t n);
