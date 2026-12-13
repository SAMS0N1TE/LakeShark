/* The user pin map: which header GPIO each add-on role is wired to.

   A role is a name an add-on or an app asks for ("i2c2.sda", "uart.rx",
   "btn1"); the map says which GPIO it is on, or none. It lives on the card
   as /sdcard/lakeshark/pins.txt, one "role gpio" line each, '#' comments,
   and is read at boot. With no file every role is unmapped, which is how the
   board behaved before the map existed.

   Each board blocks the pins it uses itself (radio, SD card, display,
   keyboard, boot straps...) with the reason, and two roles never share a
   pin, except two I2C lines of the same kind (the same bus). GPIO 39-48 run
   from the P4's LDO channel 4: a role there switches it on at 3.3 V.

   This file is the parse and the checks only, so the bench can run them;
   ls_lap_pins.c keeps the live map, the file and the hardware. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LS_UPK_SDA, LS_UPK_SCL,     /* I2C lines                         */
    LS_UPK_RX, LS_UPK_TX,       /* UART, from the P4's side          */
    LS_UPK_OUT, LS_UPK_IN,      /* plain outputs and inputs          */
    LS_UPK_PWM, LS_UPK_ADC,
} ls_upin_kind_t;

enum {
    LS_UP_I2C_SDA, LS_UP_I2C_SCL,
    LS_UP_UART_RX, LS_UP_UART_TX,
    LS_UP_SPI_CS, LS_UP_SPI_IRQ, LS_UP_SPI_BUSY, LS_UP_SPI_RST,
    LS_UP_BTN1, LS_UP_BTN2, LS_UP_BTN3, LS_UP_BTN4,
    LS_UP_BUZZER, LS_UP_LED1, LS_UP_LED2,
    LS_UP_PWM1, LS_UP_PWM2,
    LS_UP_ADC1, LS_UP_ADC2,
    LS_UPIN_ROLES
};

#define LS_UPIN_GPIO_MAX 54
#define LS_UPIN_NONE     (-1)
#ifdef ESP_PLATFORM
#define LS_UPIN_PATH "/sdcard/lakeshark/pins.txt"
#else
#define LS_UPIN_PATH "sdcard/lakeshark/pins.txt"
#endif

typedef struct { int8_t g[LS_UPIN_ROLES]; } ls_upin_map_t;

const char *ls_upin_name(int role);           /* "i2c2.sda"; NULL out of range */
ls_upin_kind_t ls_upin_kind(int role);
int  ls_upin_find(const char *name, size_t len); /* -1 when unknown */
void ls_upin_clear(ls_upin_map_t *m);         /* every role unmapped */

/* Reasons that depend on what this boot runs (a radio moved in the Nano's
   wiring table, a LoRa module on the header, the keyboard's T-MixRF).
   NULL: no objection. */
typedef const char *(*ls_upin_dyn_t)(int gpio, int role);
void ls_upin_set_dyn(ls_upin_dyn_t fn);

/* Why `gpio` cannot carry `role` on this board, NULL when it can. Other
   roles are not looked at. */
const char *ls_upin_blocked(int gpio, int role);
/* True for a pin on one of the board's user headers (boards that list
   theirs; elsewhere every pin the board does not use). */
bool ls_upin_on_header(int gpio);
/* The header's pins in board order, as the board lists them (every GPIO
   0..LS_UPIN_GPIO_MAX on a board that lists none). Answers how many. */
int ls_upin_header_pins(int8_t *out, int max);
/* The connector that begins at the i'th pin of that list ("CON1 2x8"),
   NULL where none begins. */
const char *ls_upin_header_part(int i);
/* GPIO 39-48: powered from LDO channel 4. */
static inline bool ls_upin_ldo4(int gpio) { return gpio >= 39 && gpio <= 48; }

/* `role` on `gpio` against the board and every other role of `m`. NONE is
   always fine. False with the reason. */
bool ls_upin_check(const ls_upin_map_t *m, int role, int gpio, char *why, size_t n);

/* pins.txt into `out` (cleared first). A line that does not parse or does
   not pass the checks is left out and said in `errs` ("line 3: ...",
   newline separated). A role given twice keeps its last line; two roles
   asking for one pin, the earlier line keeps it. Answers how many lines
   were left out. */
int  ls_upin_parse(const char *text, ls_upin_map_t *out, char *errs, size_t n);
/* The file for `m`: every role, "none" for the unmapped. Bytes written. */
size_t ls_upin_format(const ls_upin_map_t *m, char *out, size_t n);

/* The live map: LS_UPIN_PATH as last read. (Re)read it with ls_upin_load
   (boot does, once the card is up); the first ask reads it otherwise. */
void ls_upin_load(void);
const ls_upin_map_t *ls_upin_live(void);
int  ls_upin_get(int role);                   /* the GPIO, LS_UPIN_NONE */
/* What the last read left out, newline separated; "" when nothing. */
const char *ls_upin_errors(void);
/* Check every role of `m`, write the file and use it now. */
bool ls_upin_save(const ls_upin_map_t *m, char *why, size_t n);

#ifdef __cplusplus
}
#endif
