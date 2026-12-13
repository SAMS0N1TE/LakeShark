/* LakeShark Node app SDK: the app record and the napp_* calls (napp.h has
 * the rest). The firmware builds against this file too. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NAPP_API 1

typedef struct napp {
    unsigned api;                            /* NAPP_API */
    const char *name;                        /* up to 15 characters */
    void (*draw)(uint32_t now_ms);           /* one OLED frame into the frame buffer */
    bool (*key)(int key, uint32_t now_ms);   /* every UI_* key first, BACK and CFG (MENU) too; false: the
                                                node handles it (LEFT and BACK go back to the list) */
    void (*tick)(uint32_t now_ms);           /* every UI pass, whatever is on screen; may be NULL */
    void (*radio)(volatile bool *stop);      /* the app's radio job: return soon after *stop */
    int (*cmd)(int argc, char **argv);       /* `app do ARGS...` from the console */
    void (*close)(void);                     /* before the app is unloaded */
} napp_t;

/* napp_main calls this once, with a napp_t that lives as long as the app. */
void napp_register(const napp_t *app);

/* ------------------------------------------------------------ napp_* calls */
uint32_t napp_ms(void);                          /* milliseconds since boot */
void napp_sleep_ms(uint32_t ms);
void *napp_alloc(size_t n);                      /* zeroed, PSRAM; free() it */
void *napp_mutex_new(void);
void napp_mutex_take(void *m);
void napp_mutex_give(void *m);
void napp_mutex_free(void *m);
bool napp_mutex_take_ms(void *m, unsigned ms);   /* false: not had in ms */
void napp_delay_us(unsigned us);                 /* a busy wait, for gaps shorter than a tick */
bool napp_alert_on(void);                        /* DRONES' NEW DRONE toast setting, for alerting apps */
void napp_ble_listen(bool on);   /* keep the passive BLE observer on (adverts feed Remote ID) */
bool napp_gps(double *lat, double *lon);   /* false: no fix */
uint32_t napp_sub_hz(void);                /* SUB-GHZ's frequency, Hz */
/* Every BLE advert the node's observer hears, on the BLE host task, while
 * the observer is on (napp_ble_listen). Keep it short; NULL stops it. */
typedef void (*napp_advert_fn)(const uint8_t addr[6], uint8_t addr_type, uint8_t pdu, int8_t rssi, const uint8_t *ad, unsigned len);
void napp_ble_adverts(napp_advert_fn fn);
/* Shared SWEEP signature label, or NULL. Address uses the advert callback order.
 * The returned label lives in firmware and is valid until reboot. */
const char *napp_ble_signature(const uint8_t addr[6], uint8_t type, const uint8_t *ad, unsigned len, bool *hint);
/* The app's own settings, kept across power-offs (NVS, under the app's file
 * name, up to 256 bytes). load: false when none are kept, or their size differs. */
bool napp_prefs_load(void *p, unsigned n);
void napp_prefs_save(const void *p, unsigned n);

/* napp_radio_start stops any radio job and runs the app's radio() as the job;
 * the screen shows STOP on the app. Negative: refused. */
int napp_radio_start(void);
void napp_radio_stop(void);
bool napp_radio_running(void);
/* Inside radio(): the LR2021 as an RSSI meter, GFSK receive, 512.8 kHz filter.
 * napp_rssi_open sets the input (sub-GHz or 2.4 GHz) up for hz; look retunes
 * and reads after 300 us; tune retunes only; now reads. Tenths of a dBm.
 * Nonzero: a radio error. napp_radio_errors(): the command whose status
 * failed since the last open (opcode << 16 | status word), or else GetErrors
 * after that open. A setup the radio refuses once is tried again. */
int napp_rssi_open(uint32_t hz);
int napp_rssi_look(uint32_t hz, int *tenths);
int napp_rssi_tune(uint32_t hz);
int napp_rssi_now(int *tenths);
unsigned napp_radio_errors(void);
/* Inside radio(): reset the LR2021 to a clean chip (no receive session left
 * set up). The next napp_rssi_open sets it up again. */
int napp_radio_reset(void);

/* ------------------------------------------------------------ fw 0.10.0 (still API 1: names added) */
/* The OLED draws an app every 250 ms, or every 66 ms while something moves.
 * An app that animates asks for its next frame (from draw): the soonest ask
 * of a frame wins, and it is good for that one frame only. */
void napp_next_frame(unsigned ms);
/* The frame buffer, for fast fills: 128 x 64, 8 pages of 128 bytes, bit y&7
 * of byte (y>>3)*128+x is pixel (x, y). Draw calls are the same pixels. */
uint8_t *napp_fb(void);

typedef struct {
    bool fix, pps, metric;          /* metric: the GPS app's UNITS */
    uint8_t sats, view;             /* in use, in view */
    float hdop, alt, kmh, course;   /* m, km/h, degrees */
    double lat, lon;
    uint32_t pps_n;                 /* PPS edges since boot */
} napp_gps_t;
void napp_gps_info(napp_gps_t *g);

typedef struct {
    uint16_t year, ms;
    uint8_t mon, day, hour, min, sec, wday;   /* wday 0 = Sunday */
    bool pps;                       /* counted from the PPS edge, not from the NMEA line */
    uint32_t unix, age_ms;          /* seconds since 1970; how old the GPS's last time line is */
} napp_time_t;
/* UTC now from the GPS, to the millisecond. False: no time from it yet. */
bool napp_utc(napp_time_t *t);

/* The LR2021's own modems, raw (inside radio() only). napp_lr_open: a clean
 * chip set up for receive at hz on the right input, left in standby; then
 * the app sets its packet type and modem (SetPacketType 0x0207, ...) with
 * napp_lr_cmd and starts receive (SetRx 0x020C), as the node's MESH job does
 * for LoRa, BLE, Zigbee and Z-Wave. napp_lr_hz: the SetRfFrequency (0x0200)
 * value for hz, with the board's crystal correction. Nonzero: a bus error. */
/* Every GPS line as it comes ("$GPGSV,...*hh", checksum not yet checked), on
 * the GPS task, before the node reads it: for satellites, the sky, anything
 * the node does not keep. Keep it short; NULL stops it. */
typedef void (*napp_nmea_fn)(const char *line);
void napp_nmea(napp_nmea_fn fn);
int napp_lr_open(uint32_t hz);
int napp_lr_cmd(uint16_t op, const uint8_t *args, unsigned n);
int napp_lr_get(uint16_t op, uint8_t *out, unsigned n);
int napp_lr_reg(uint32_t addr, uint32_t *v, bool write);
int napp_lr_fifo(uint8_t *buf, unsigned n);   /* read n bytes of the receive FIFO; n = 0 clears it */
uint32_t napp_lr_hz(uint32_t hz);
/* ------------------------------------------------------------ fw 0.11.0 (still API 1: names added) */
/* Every line the node emits (the console and P4 protocol: WF, BL, MS, OK,
 * ER, JOB ...), on the task that emits it, to every loaded app that asked.
 * Keep it short and take no lock an app holds while it emits; NULL stops it. */
typedef void (*napp_line_fn)(const char *line);
void napp_lines(napp_line_fn fn);
/* A node command, as if typed ("wd on", "mesh MC", "stop"); queued, its
 * OK/ER line comes back through napp_lines. The screen stays on the app.
 * Commands only the P4 or the USB console may send (mesh arm, mtx) refuse. */
int napp_node_cmd(const char *line);
/* The node's job now: NAPP_JOB_IDLE .. NAPP_JOB_APP in the low byte, the
 * MESH preset index in bits 16..23 while MESH runs, NAPP_JOB_WARDRIVE set
 * while the Wi-Fi/BLE wardrive runs (beside any radio job). */
enum { NAPP_JOB_IDLE, NAPP_JOB_WATCH, NAPP_JOB_SURVEY, NAPP_JOB_CENSUS, NAPP_JOB_MESH, NAPP_JOB_APP };
#define NAPP_JOB_WARDRIVE 0x100
int napp_job(void);
void napp_lr_rxpath(uint8_t out[2]);          /* the board's SetRxPath (0x0201) arguments */
/* ------------------------------------------------------------ fw 0.12.0 (still API 1: names added) */
/* Pins by role (SETTINGS > PINS, the console's `pins`, /node/pins.txt). An
 * app asks for a role, never a GPIO number, so whoever wires the part picks
 * the pin. The roles: keys_btns keys_press stick_sda stick_scl i2c_sda
 * i2c_scl uart_rx uart_tx buzzer led servo button aux1 aux2. List the ones
 * an app needs under "pins" in its napp.json: the node says which are not
 * mapped when it opens the app. */
int napp_pin(const char *role);   /* its GPIO; -1: not mapped (or no such role) */
/* A digital role (led, button, aux1, aux2, buzzer, servo; not the node's own
 * keys_*, the I2C or the UART roles). mode: NAPP_PIN_*. Returns the GPIO, -1
 * when the role is not mapped or may not be used that way. */
enum { NAPP_PIN_IN, NAPP_PIN_IN_UP, NAPP_PIN_IN_DOWN, NAPP_PIN_OUT, NAPP_PIN_OUT_OD };
int napp_gpio_mode(const char *role, int mode);
int napp_gpio_set(const char *role, int level);   /* 0: done; -1: not an output the app set up */
int napp_gpio_get(const char *role);              /* 0 or 1; -1: not mapped */
/* PWM on a role (buzzer, servo, led, aux1, aux2): hz 20..40000, duty in
 * thousandths; duty 0 stops it and leaves the pin low. Two PWM roles at once.
 * A servo: hz 50, 1..2 ms = duty 50..100. 0: done, negative: refused. */
int napp_pwm(const char *role, uint32_t hz, unsigned duty_permille);
/* I2C on the i2c_sda / i2c_scl bus (the OLED's own on IO8 / IO9 unless moved;
 * mind RF HOLD: the bus is heard below 1 GHz). 7-bit address; write wn bytes,
 * then read rn (either may be 0). 0: done, negative: no answer or no bus. */
int napp_i2c(uint8_t addr, const uint8_t *w, unsigned wn, uint8_t *r, unsigned rn);
bool napp_i2c_probe(uint8_t addr);
/* A UART on uart_rx / uart_tx (8N1; either pin may be off). One app at a
 * time; it is closed when the app is unloaded. read waits up to ms. */
int napp_uart_open(unsigned baud);                       /* 0: open; negative: refused */
int napp_uart_read(void *buf, unsigned n, unsigned ms);  /* bytes read, negative: not open */
int napp_uart_write(const void *buf, unsigned n);        /* bytes written */
void napp_uart_close(void);
