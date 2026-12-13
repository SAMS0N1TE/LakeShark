/* PAD: the TK21 stick as a mouse, a dial and a remote (node_pad.c).
 *
 * MOUSE  the stick moves a pointer, faster the further it leans; the stick
 *        press is a left click, A the left button, Y the right, X / B the
 *        wheel, ALT the middle button.
 * DIAL   a number or a volume. Lean the stick and the value runs, faster the
 *        further and the longer it leans (a shuttle); circle it and the value
 *        clicks like a knob, 24 clicks a turn. A / Y pick the digit (or the
 *        step), X / B the next or previous dial, the press sets it.
 * KEYS   a remote: the stick gives arrow keys, the press Enter, ALT Esc;
 *        X / B volume, A / Y previous and next track.
 * MENU leaves any of them. Out go PD lines on the console and to the P4 (see
 * PROTOCOL.md); nodepad.py on a PC turns them into the PC's own mouse and keys. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { PAD_OFF, PAD_MOUSE, PAD_DIAL, PAD_KEYS } pad_mode_t;
enum { PAD_TO_LINE = 1, PAD_TO_HID = 2, PAD_TO_RADIO = 4, PAD_TO_WIFI = 8 };
#define PAD_TO_FRAMES (PAD_TO_RADIO | PAD_TO_WIFI)   /* the routes that carry keyed frames (node_padrf.c) */
enum { PAD_PCVOL, PAD_FREQ, PAD_THR, PAD_OLED, PAD_LEVEL, PAD_DIALS };

typedef struct {
    pad_mode_t mode;
    unsigned to;                 /* PAD_TO_* bits */
    bool stick_ok;               /* an ADS1115 and a rest are known */
    float sx, sy;                /* the stick after the dead zone, -1..1, x right, y down */
    uint8_t btn;                 /* mouse buttons down: 1 left, 2 right, 4 middle */
    float vx, vy;                /* pointer speed, px/s */
    int32_t px, py;              /* where the pointer is, counting from where MOUSE began */
    uint32_t moves, clicks, wheels, keys;   /* reports sent */
    uint32_t t_move, t_click, t_wheel, t_key, t_dial, t_set, t_knob;   /* ms, when it last happened */
    int wheel_dir;
    char key[10];                /* the last KEYS key */
    /* DIAL */
    int dial;                    /* PAD_PCVOL .. */
    double val[PAD_DIALS];
    bool known[PAD_DIALS];       /* PCVOL: the PC said what it is (pad val PCVOL n) */
    int place[PAD_DIALS];        /* step = 10^place */
    float rate;                  /* the shuttle, steps a second (signed) */
    float knob_deg;              /* the stick's angle while it circles, 0 = right, clockwise */
    bool knobbing;
    int net;                     /* PCVOL: clicks sent since the dial opened */
    uint32_t speed;              /* MOUSE: px/s at full lean */
    uint8_t hid;                 /* the Bluetooth mouse: 0 off, 1 waiting for a host, 2 paired */
    /* ASK: a card app's row waits on the dial (node_apps.c) */
    uint8_t ask;                 /* 0 none, 1 waiting, 2 answered, 3 left without an answer */
    char ask_app[16];
} pad_t;
extern pad_t PAD;

void pad_init(void);
void pad_cmd(int argc, char **argv);
void pad_save_route(void);   /* write the PAD route to NVS now */
bool pad_active(void);
/* A key while a mode is up (the keys_poll event numbers); false: not taken. */
bool pad_key(int ev, uint32_t now_ms);
void pad_mode(pad_mode_t m, int dial);
const char *pad_dial_name(int d);
const char *pad_dial_unit(int d);
double pad_dial_step(int d);
/* The dial's value as it reads on the screen ("433.920" MHz, "42" %). */
void pad_dial_text(int d, char *out, unsigned cap);
int pad_dial_by_word(const char *w);          /* PCVOL FREQ THRESH OLED LEVEL, any case; -1 */
/* The value as a command takes it: FREQ in MHz to 100 Hz, the rest whole. */
void pad_dial_arg(int d, char *out, unsigned cap);
/* Set a dial (FREQ in MHz), as a row's `dial FREQ 462.5625` step does. */
void pad_dial_put(int d, double v);
/* A row asks for a number: DIAL opens on d with the app's name; OK answers,
 * MENU or ALT leaves. pad_ask_state() is PAD.ask; pad_ask_end() closes a
 * dial still up for a row that stopped. */
void pad_ask(int d, const char *app);
int pad_ask_state(void);
void pad_ask_end(void);
/* A PD line on USB and the P4 link whatever the route. */
void pad_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
