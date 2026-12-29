/* See ls_board_hw.h. */
#include "ls_board_hw.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_system.h"
#include <stdatomic.h>
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_board.h"
#include "ls_caps.h"
#if LS_LORA_WIRED
#include "ls_lora_priv.h"
#define ANT_LOCK() ls_lora_hw_lock_for(400)
#define ANT_SESSION() ls_lora_hw_session_active()
#define ANT_UNLOCK() ls_lora_hw_unlock()
#define ANT_IDLE() ls_lora_send_done()
#else
#define ANT_LOCK() true
#define ANT_SESSION() false
#define ANT_UNLOCK() ((void)0)
#define ANT_IDLE() true
#endif

#if LS_HAS_IO_EXPANDER
#include "ls_xl9535.h"
#endif
#ifdef LS_BOARD_XL_GPS_WAKE
#include "settings.h"
#endif
#if defined(LS_BOARD_PIO_ADDRS)
#include "ls_pio.h"
#include "esp_ldo_regulator.h"
#endif
#if defined(LS_BOARD_PMIC_M5PM1_ADDR)
#include "ls_i2c.h"
#endif
/* A touch chip that drives INT itself: the pin stays an input. */
#if defined(LS_BOARD_TOUCH_INT_GPIO) && !defined(LS_BOARD_TOUCH_INT_INPUT)
#define TOUCH_INT_STRAP 1
#else
#define TOUCH_INT_STRAP 0
#endif

static const char *TAG = "board_hw";

/* Which mechanism drives C6 enable on this board, if any. */
#if LS_HAS_IO_EXPANDER && defined(LS_BOARD_XL_C6_EN)
#define C6_VIA_EXPANDER 1
#else
#define C6_VIA_EXPANDER 0
#endif

#if LS_HAS_C6_HOST_REJOIN
/* A trial selects its predecessor at entry. Even a short EN pulse would
   boot that predecessor before the host can query the trial. */
#define C6_REJOIN_MAGIC 0x4336524au
static RTC_NOINIT_ATTR volatile uint32_t s_rejoin;
static bool s_rejoining;
void ls_board_hw_c6_restart_host(void)
{
    s_rejoin = C6_REJOIN_MAGIC;
    esp_restart();
}
bool ls_board_hw_c6_rejoining(void) { return s_rejoining; }
#else
bool ls_board_hw_c6_rejoining(void) { return false; }
#endif
#if defined(LS_BOARD_C6_EN_GPIO) && (LS_BOARD_C6_EN_GPIO >= 0)
#define C6_VIA_GPIO 1
#else
#define C6_VIA_GPIO 0
#endif

esp_err_t ls_board_hw_gps_wake(bool awake)
{
#ifdef LS_BOARD_XL_GPS_WAKE
    if (!ls_xl9535_ready()) return ESP_ERR_INVALID_STATE;
    return ls_xl9535_out(LS_BOARD_XL_GPS_WAKE, awake);
#else
    (void)awake;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t ls_board_hw_c6_enable(bool on)
{
#if C6_VIA_EXPANDER
    if (!ls_xl9535_ready()) return ESP_ERR_INVALID_STATE;
    return on ? ls_board_hw_c6_release() : ls_xl9535_out(LS_BOARD_XL_C6_EN, false);
#elif C6_VIA_GPIO
    gpio_config_t out = {
        .pin_bit_mask = 1ULL << (unsigned)LS_BOARD_C6_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_set_level((gpio_num_t)LS_BOARD_C6_EN_GPIO, on ? 1 : 0);   /* first: no dip on a line that is up */
    gpio_config(&out);
    return gpio_set_level((gpio_num_t)LS_BOARD_C6_EN_GPIO, on ? 1 : 0);
#else
    (void)on;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

/* Leave EN undriven when high so the physical reset button works. */
esp_err_t ls_board_hw_c6_release(void)
{
#if C6_VIA_EXPANDER
    if (!ls_xl9535_ready()) return ESP_ERR_INVALID_STATE;
    ESP_RETURN_ON_ERROR(ls_xl9535_set(LS_BOARD_XL_C6_EN, true), TAG, "C6 EN latch");
    return ls_xl9535_set_dir(LS_BOARD_XL_C6_EN, false);
#elif C6_VIA_GPIO
    return gpio_set_direction((gpio_num_t)LS_BOARD_C6_EN_GPIO, GPIO_MODE_INPUT);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

int ls_board_hw_c6_state(void)
{
#if C6_VIA_EXPANDER
    bool level = false;
    if (!ls_xl9535_ready()) return -1;
    if (ls_xl9535_get(LS_BOARD_XL_C6_EN, &level) != ESP_OK) return -1;
    return level ? 1 : 0;
#elif C6_VIA_GPIO
    gpio_config_t in = {
        .pin_bit_mask = 1ULL << (unsigned)LS_BOARD_C6_EN_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&in);
    return gpio_get_level((gpio_num_t)LS_BOARD_C6_EN_GPIO);
#else
    return -1;
#endif
}

bool ls_board_hw_ready(void)
{
#if LS_HAS_IO_EXPANDER
    return ls_xl9535_ready();
#else
    return true;
#endif
}

/* See the header. One pin, and the level convention is the vendor's:
   1 is the internal antenna, 0 is external through MMCX1. The route is the
   operator's choice and is never a reason to refuse a transmit: a choice
   restored at boot, or made by an app, counts the same as one made in RADIOS. */
#ifdef LS_BOARD_XL_RF_SW_VCTL
static bool s_ant_external;
/* MMCX1 also transmits (the default: a transmit goes where the operator
   pointed the switch); and a transmit moved to internal is not back yet. */
static bool s_mmcx_tx = true, s_tx_moved;
static uint32_t s_tx_moves, s_tx_returns;
#endif

static esp_err_t antenna_select(bool external)
{
#ifdef LS_BOARD_XL_RF_SW_VCTL
    esp_err_t err;
    /* An I/Q capture or LAKE TV owns the SPI mutex for its whole session and
       only receives, so there is no transmit to protect and the switch, on
       the expander's I2C bus, is free to move while it plays. */
    if (ANT_SESSION()) {
        err = ls_xl9535_out(LS_BOARD_XL_RF_SW_VCTL, !external);
        if (err == ESP_OK) s_ant_external = external;
        return err;
    }
    /* The socket lock excludes a transmit start between the idle check and
       the switch write. A busy transmitter keeps its existing route. */
    if (!ANT_LOCK()) return ESP_ERR_TIMEOUT;
    err = !ANT_IDLE() ? ESP_ERR_INVALID_STATE :
        ls_xl9535_out(LS_BOARD_XL_RF_SW_VCTL, !external);
    if (err == ESP_OK) { s_ant_external = external; s_tx_moved = false; }
    ANT_UNLOCK();
    return err;
#else
    (void)external;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t ls_board_hw_antenna_external(bool external)
{ return antenna_select(external); }

esp_err_t ls_board_hw_antenna_confirm_external(void)
{ return antenna_select(true); }

bool ls_board_hw_antenna_tx_allowed(void) { return true; }

void ls_board_hw_antenna_set_mmcx_tx(bool tx)
{
#ifdef LS_BOARD_XL_RF_SW_VCTL
    s_mmcx_tx = tx;
#else
    (void)tx;
#endif
}

bool ls_board_hw_antenna_mmcx_tx(void)
{
#ifdef LS_BOARD_XL_RF_SW_VCTL
    /* The LR2021 used to be held to receive-only on MMCX1 whatever was
       chosen, on a "port constraint" no source supports: the board has one
       SKY13453 between the module and both antennas (t_display_p4.h), the
       same switch the SX1262 transmits through. The choice is the
       operator's on every module. */
    return s_mmcx_tx;
#else
    return false;
#endif
}

/* Callers hold the LoRa socket lock, the same one antenna_select takes, so
   a route change cannot land between these and the transmit. */
void ls_board_hw_antenna_tx_counts(uint32_t *moved, uint32_t *returned)
{
#ifdef LS_BOARD_XL_RF_SW_VCTL
    if (moved) *moved = s_tx_moves;
    if (returned) *returned = s_tx_returns;
#else
    if (moved) *moved = 0;
    if (returned) *returned = 0;
#endif
}

esp_err_t ls_board_hw_antenna_tx_begin(void)
{
#ifdef LS_BOARD_XL_RF_SW_VCTL
    if (!s_ant_external || ls_board_hw_antenna_mmcx_tx() || s_tx_moved) return ESP_OK;
    const esp_err_t err = ls_xl9535_out(LS_BOARD_XL_RF_SW_VCTL, true);
    if (err == ESP_OK) { s_tx_moved = true; s_tx_moves++; }
    else ESP_LOGW(TAG, "antenna: could not move a transmit off MMCX1, not sent");
    return err;
#else
    return ESP_OK;
#endif
}

void ls_board_hw_antenna_tx_end(void)
{
#ifdef LS_BOARD_XL_RF_SW_VCTL
    if (s_tx_moved && ls_xl9535_out(LS_BOARD_XL_RF_SW_VCTL, !s_ant_external) == ESP_OK) {
        s_tx_moved = false;
        s_tx_returns++;
    }
#endif
}

bool ls_board_hw_antenna_is_external(void)
{
#ifdef LS_BOARD_XL_RF_SW_VCTL
    return s_ant_external;
#else
    return false;
#endif
}

/* ---- what is on each port, and the switch following the tuned frequency ---- */

static uint8_t s_ant_type[2];       /* [0] internal, [1] MMCX1: LS_ANT_* */
static bool s_ant_auto;
static uint32_t s_ant_hz;           /* the last frequency a driver tuned to */

static const struct { uint32_t lo, hi, mid; } ANT_BAND[LS_ANT_TYPES] = {
    [LS_ANT_VHF] = { 130000000u, 180000000u, 155000000u },
    [LS_ANT_315] = { 300000000u, 330000000u, 315000000u },
    [LS_ANT_433] = { 400000000u, 470000000u, 433920000u },
    [LS_ANT_868] = { 850000000u, 880000000u, 868000000u },
    [LS_ANT_915] = { 880000000u, 960000000u, 915000000u },
};

/* How well an antenna of type t suits hz: 3 in its band, 2 a wideband one,
   below 1 by how far (in octaves) hz is from its band, 0 nothing fitted. */
static float ant_fit(int t, uint32_t hz)
{
    if (t <= LS_ANT_NONE || t >= LS_ANT_TYPES) return 0.0f;
    if (t == LS_ANT_WIDE) return 2.0f;
    if (hz >= ANT_BAND[t].lo && hz <= ANT_BAND[t].hi) return 3.0f;
    float r = (float)hz / (float)ANT_BAND[t].mid;
    if (r < 1.0f) r = 1.0f / r;
    float oct = 0.0f;
    while (r >= 2.0f) { r *= 0.5f; oct += 1.0f; }
    oct += r - 1.0f;
    const float f = 1.0f - oct * 0.25f;
    return f > 0.01f ? f : 0.01f;
}

void ls_board_hw_antenna_set_types(int internal, int mmcx, bool autosw)
{
    s_ant_type[0] = (uint8_t)(internal > 0 && internal < LS_ANT_TYPES ? internal : LS_ANT_NONE);
    s_ant_type[1] = (uint8_t)(mmcx > 0 && mmcx < LS_ANT_TYPES ? mmcx : LS_ANT_NONE);
    s_ant_auto = autosw;
}
int  ls_board_hw_antenna_type(int port) { return s_ant_type[port ? 1 : 0]; }
bool ls_board_hw_antenna_auto(void) { return s_ant_auto; }

int ls_board_hw_antenna_pick(uint32_t hz)
{
    if (!s_ant_auto || hz >= 1500000000u) return -1;
    if (s_ant_type[0] == LS_ANT_NONE || s_ant_type[1] == LS_ANT_NONE) return -1;
    const float fi = ant_fit(s_ant_type[0], hz), fe = ant_fit(s_ant_type[1], hz);
    if (fi == fe) return -1;
    return fe > fi ? 1 : 0;
}

/* Called by the LoRa drivers as they retune, before any transmit starts, so
   it never moves a transmit in flight; one expander write, only on a change. */
void ls_board_hw_antenna_follow(uint32_t hz)
{
    s_ant_hz = hz;
#ifdef LS_BOARD_XL_RF_SW_VCTL
    const int p = ls_board_hw_antenna_pick(hz);
    if (p < 0 || (p != 0) == s_ant_external || s_tx_moved) return;
    if (ls_xl9535_out(LS_BOARD_XL_RF_SW_VCTL, !p) == ESP_OK) s_ant_external = p != 0;
#else
    (void)hz;
#endif
}

uint32_t ls_board_hw_antenna_hz(void) { return s_ant_hz; }

/* After the types or AUTO change: the port for where the radio is now, through
   the locked path, so a transmit in flight keeps its route. */
void ls_board_hw_antenna_refollow(void)
{
    const int p = s_ant_hz ? ls_board_hw_antenna_pick(s_ant_hz) : -1;
    if (p >= 0 && (p != 0) != ls_board_hw_antenna_is_external()) (void)antenna_select(p != 0);
}
#if TOUCH_INT_STRAP
/* GT911 address strap: INT high while reset rises selects 0x14. */
static void touch_int_drive_high(void)
{
    const gpio_config_t out = {
        .pin_bit_mask = 1ULL << LS_BOARD_TOUCH_INT_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&out);
    gpio_set_level((gpio_num_t)LS_BOARD_TOUCH_INT_GPIO, 1);
}

static void touch_int_release(void)
{
    const gpio_config_t in = {
        .pin_bit_mask = 1ULL << LS_BOARD_TOUCH_INT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&in);
}
#endif

esp_err_t ls_board_hw_touch_reset(void)
{
#if defined(LS_BOARD_TOUCH_CST3530)
    /* Open drain, as M5's own firmware drives it: the line has a pull-up. */
    if (!ls_pio_ready()) return ESP_ERR_INVALID_STATE;
    esp_err_t e = ls_pio_open_drain(LS_BOARD_PIO_TOUCH_RST, false);
    vTaskDelay(pdMS_TO_TICKS(10));
    if (e == ESP_OK) e = ls_pio_open_drain(LS_BOARD_PIO_TOUCH_RST, true);
    vTaskDelay(pdMS_TO_TICKS(100));
    return e;
#elif defined(LS_BOARD_PIO_TOUCH_RST)
    if (!ls_pio_ready()) return ESP_ERR_INVALID_STATE;
    touch_int_drive_high();
    esp_err_t e = ls_pio_drive(LS_BOARD_PIO_TOUCH_RST, false);
    vTaskDelay(pdMS_TO_TICKS(20));
    if (e == ESP_OK) e = ls_pio_drive(LS_BOARD_PIO_TOUCH_RST, true);
    vTaskDelay(pdMS_TO_TICKS(60));                  /* INT held past the GT911's 5 ms */
    touch_int_release();
    vTaskDelay(pdMS_TO_TICKS(50));
    return e;
#elif LS_HAS_IO_EXPANDER && defined(LS_BOARD_XL_TOUCH_RST)
    /* Match vendor InitGt9895 at a47cf73e: INT is an input,
       reset stays low for 30 ms, then allow 100 ms before I2C access.
       Do not guess a GT911 address-strapping sequence for the GT9895. */
    ESP_RETURN_ON_ERROR(ls_xl9535_set_dir(LS_BOARD_XL_TOUCH_INT, false), TAG, "touch INT");
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_TOUCH_RST, false), TAG, "touch reset low");
    vTaskDelay(pdMS_TO_TICKS(30));
    ESP_RETURN_ON_ERROR(ls_xl9535_set(LS_BOARD_XL_TOUCH_RST, true), TAG, "touch reset high");
    vTaskDelay(pdMS_TO_TICKS(100));
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#if defined(LS_BOARD_PMIC_M5PM1_ADDR)
/* M5PM1: I2C sleep (0x09) and watchdog (0x0A) off, 5 V boost on (0x06 bit 3).
   Values from M5GFX. The rails follow on the expander. */
static esp_err_t pm1_init(void)
{
    i2c_master_dev_handle_t d;
    esp_err_t e = ls_i2c_device(LS_I2C_PRIMARY, LS_BOARD_PMIC_M5PM1_ADDR, 100000, &d);
    if (e != ESP_OK) return e;
    static const uint8_t OFF[2][2] = { { 0x09, 0x00 }, { 0x0A, 0x00 } };
    for (int i = 0; i < 2; i++) {
        /* The first transfer may only wake it. */
        for (int t = 0; t < 4; t++) {
            e = i2c_master_transmit(d, OFF[i], 2, 50);
            if (e == ESP_OK) break;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (e != ESP_OK) break;
    }
    if (e == ESP_OK) {
        const uint8_t reg = 0x06;
        uint8_t v = 0;
        e = i2c_master_transmit_receive(d, &reg, 1, &v, 1, 50);
        const uint8_t on[2] = { reg, (uint8_t)(v | 0x08) };
        if (e == ESP_OK && !(v & 0x08)) e = i2c_master_transmit(d, on, 2, 50);
    }
    i2c_master_bus_rm_device(d);
    return e;
}

/* CoreP4X power-up through its one M5IOE1. The amplifier stays off:
   ls_audio_hw.c switches it once the codec is quiet. */
static esp_err_t m5ioe1_rails(void)
{
    esp_err_t e = ls_pio_init();
    if (e != ESP_OK) return e;
    esp_err_t first = ESP_OK;
#define STEP(call) do { e = (call); if (e != ESP_OK && first == ESP_OK) first = e; } while (0)
    STEP(ls_pio_drive(LS_BOARD_PIO_SPK_EN, false));
    /* The expander keeps its state through a chip reset: put out a backlight
       the last firmware left on before the panel loses its picture. */
    STEP(ls_pio_pwm(LS_BOARD_PIO_LCD_BL, 1000, 0));
    STEP(ls_pio_drive(LS_BOARD_PIO_RAIL_3V3, true));
    STEP(ls_pio_drive(LS_BOARD_PIO_CODEC_PWR, true));
    STEP(ls_pio_drive(LS_BOARD_PIO_GROVE_5V, true));
    STEP(ls_pio_drive(LS_BOARD_PIO_LCD_PWR, true));
    /* A receiver left in the USB-A port starts from cold. */
    STEP(ls_pio_drive(LS_BOARD_PIO_USB_VBUS, false));
    STEP(ls_pio_open_drain(LS_BOARD_PIO_LCD_RST, false));
    vTaskDelay(pdMS_TO_TICKS(100));
    STEP(ls_pio_open_drain(LS_BOARD_PIO_LCD_RST, true));
    STEP(ls_board_hw_touch_reset());                     /* 110 ms, inside both waits */
    vTaskDelay(pdMS_TO_TICKS(20));
    STEP(ls_pio_drive(LS_BOARD_PIO_USB_VBUS, true));
#undef STEP
    return first;
}
#endif

#if defined(LS_BOARD_C6_OPTIONAL)
static bool s_c6_fitted;
bool ls_board_hw_c6_fitted(void) { return s_c6_fitted; }
/* SDIO needs pull-ups on CMD and D0, so a module with power holds them up
   against the chip's weak pull-downs; an empty socket does not. ESP-Hosted has
   set the pins up for SDMMC before app_main: only their pulls change here, and
   they go back. */
static bool c6_pulls_up(void)
{
    static const int8_t PINS[] = LS_BOARD_C6_PROBE_GPIOS;
    bool all = true;
    for (unsigned i = 0; i < sizeof(PINS); i++) {
        const gpio_num_t pin = (gpio_num_t)PINS[i];
        gpio_io_config_t was = { 0 };
        gpio_get_io_config(pin, &was);
        gpio_set_pull_mode(pin, GPIO_PULLDOWN_ONLY);
        vTaskDelay(pdMS_TO_TICKS(5));
        all = all && gpio_get_level(pin);
        gpio_set_pull_mode(pin, was.pu ? GPIO_PULLUP_ONLY : was.pd ? GPIO_PULLDOWN_ONLY : GPIO_FLOATING);
    }
    return all;
}
/* Up to 0.2 s for its supply to come up. */
static bool c6_shows_up(void)
{
    bool found = false;
    for (int ms = 0; ms < 200 && !found; ms += 20) {
        vTaskDelay(pdMS_TO_TICKS(10));
        found = c6_pulls_up();
    }
    return found;
}
/* The module's reset line is also the switch of its 3.3 V converter: held off
   by 100K, and once on held on by the module itself. A restart finds it on; a
   power cut leaves it off until somebody drives the line high. So power
   first, then look. The line stays driven while a module is there. */
bool ls_board_hw_c6_look(void)
{
    static atomic_flag looking = ATOMIC_FLAG_INIT;
    static bool first = true;
    if (s_c6_fitted) return true;
    if (atomic_flag_test_and_set(&looking)) return false;
    const bool was_on = ls_board_hw_c6_state() == 1;
    (void)ls_board_hw_c6_enable(true);
    bool found = c6_shows_up();
    /* Seen once: powered, no pull-ups on its lines, and no restart ended it;
       its supply going off did. Only the first look, at start, takes that
       time: later ones are asked for by a page. An empty socket can read as
       on as well. */
    const bool silent = first && !found && was_on && !ls_board_hw_c6_rejoining();
    first = false;
    if (silent) {
        (void)ls_board_hw_c6_enable(false);
        vTaskDelay(pdMS_TO_TICKS(2000));
        (void)ls_board_hw_c6_enable(true);
        found = c6_shows_up();
        ESP_LOGW(TAG, "Wi-Fi add-on powered but silent, supply cycled: %s", found ? "found" : "not found");
    }
    if (!found) (void)ls_board_hw_c6_release();
    static bool said;
    if (found || !said)
        ESP_LOGW(TAG, "Wi-Fi add-on: %s%s", found ? "fitted" : "not fitted",
                 !found ? "" : was_on && !silent ? ", was on" : ", switched on");
    said = true;
    s_c6_fitted = found;
    atomic_flag_clear(&looking);
    return found;
}
#else
bool ls_board_hw_c6_fitted(void) { return true; }
bool ls_board_hw_c6_look(void) { return true; }
#endif

esp_err_t ls_board_hw_early_init(void)
{
#if LS_HAS_C6_HOST_REJOIN
    s_rejoining = s_rejoin == C6_REJOIN_MAGIC && esp_reset_reason() == ESP_RST_SW;
    s_rejoin = 0;
#endif
#if defined(LS_BOARD_PIO_ADDRS)
    /* LDO4 feeds SD and GPIO39-48: on from boot. */
#ifdef LS_BOARD_SDCARD_LDO_CHAN
    static esp_ldo_channel_handle_t bank;
    if (!bank) {
        const esp_ldo_channel_config_t ldo = { .chan_id = LS_BOARD_SDCARD_LDO_CHAN, .voltage_mv = 3300 };
        const esp_err_t le = esp_ldo_acquire_channel(&ldo, &bank);
        if (le != ESP_OK) ESP_LOGW(TAG, "GPIO39-48 rail (LDO %d): %s", LS_BOARD_SDCARD_LDO_CHAN, esp_err_to_name(le));
    }
#endif
#if TOUCH_INT_STRAP
    touch_int_drive_high();                         /* across the touch reset in the sequence */
#endif
    /* Expander init: LCD and touch reset, amp, C6, USB-A 5 V, charging. */
#if defined(LS_BOARD_PMIC_M5PM1_ADDR)
    const esp_err_t pm = pm1_init();
    if (pm != ESP_OK) ESP_LOGE(TAG, "power manager 0x%02X: %s", LS_BOARD_PMIC_M5PM1_ADDR, esp_err_to_name(pm));
    esp_err_t err = m5ioe1_rails();
#if defined(LS_BOARD_C6_OPTIONAL)
#if LS_HAS_C6_HOST_REJOIN && CONFIG_LS_BOARD_M5_COREP4X
    if (s_rejoining) {
        ESP_LOGW(TAG, "Rejoining C6 without reset");
    } else if (ls_board_hw_c6_state() == 1) {
        /* GPIO42 also controls the Stamp's regulator. Give its rail time to
           discharge before powering up a fresh SDIO slave. */
        ESP_RETURN_ON_ERROR(ls_board_hw_c6_enable(false), TAG, "C6 supply disable");
        vTaskDelay(pdMS_TO_TICKS(2000));
        ESP_LOGW(TAG, "C6 add-on supply cycled through GPIO42");
    }
#endif
    (void)ls_board_hw_c6_look();
#endif
#else
    esp_err_t err = ls_pio_init();
#endif
#if TOUCH_INT_STRAP
    touch_int_release();
#endif
    if (err != ESP_OK) {
        /* Not fatal: the console still runs; 'pio' retries and says which chip. */
        ESP_LOGE(TAG, "I/O expanders: %s - no panel, touch, amp or C6 power until 'pio' answers",
                 esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "expanders up: LCD reset released, touch, amp, C6 power, USB-A 5 V, charging");
    return ESP_OK;
#elif !LS_HAS_IO_EXPANDER
    return ESP_OK;
#else
    esp_err_t err = ls_xl9535_init((ls_i2c_bus_id_t)LS_BOARD_IO_EXPANDER_BUS,
                                   LS_BOARD_IO_EXPANDER_ADDR);
    if (err != ESP_OK) {
        /* Deliberately not fatal.  A board whose rails are all behind the
           expander will fail later anyway, and it fails somewhere that names
           the actual peripheral - which is more use than an abort here.  The
           safe-mode stage record is what turns that into a diagnosis. */
        ESP_LOGE(TAG, "IO expander did not come up (%s) - rails stay off",
                 esp_err_to_name(err));
        return err;
    }

#ifdef LS_BOARD_XL_SCREEN_RST
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_SCREEN_RST, false), TAG, "rail/reset write failed");
#endif
#ifdef LS_BOARD_XL_TOUCH_RST
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_TOUCH_RST, false), TAG, "rail/reset write failed");
#endif

#ifdef LS_BOARD_XL_PWR_3V3_EN
    /* IO0 is active-low: vendor InitXl9535 at a47cf73e drives
       kPowerEn3v3 to 0 and warns that this rail must remain enabled.
       Treating every *_EN as active-high disabled it before reset release. */
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_PWR_3V3_EN, false), TAG, "rail/reset write failed");
    /* The rail needs to be up before anything on it is released.  10 ms is
       the vendor's own settling time for this board. */
    vTaskDelay(pdMS_TO_TICKS(10));
#endif
#ifdef LS_BOARD_XL_GPS_WAKE
    /* The L76K's WAKE_UP: low is standby. The vendor drives it high as an
       output; left an input, its level is whatever the board's resistors
       make it. Driven as Settings > GPS says: high woke the module on every
       boot with GPS Off, and nothing put it back. Not fatal: nothing at
       boot needs the GPS. */
    {
        const esp_err_t wake = ls_xl9535_out(LS_BOARD_XL_GPS_WAKE, settings_peek_gps_on());
        if (wake != ESP_OK)
            ESP_LOGW(TAG, "GPS wake: %s", esp_err_to_name(wake));
    }
#endif

#ifdef LS_BOARD_XL_AUDIO_PWR_EN
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_AUDIO_PWR_EN, true), TAG, "rail/reset write failed");
#endif
#ifdef LS_BOARD_XL_SD_PWR_EN
    /* SD power is also active-low. Vendor SD init drives IO15
       low to power the card and high on teardown. */
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_SD_PWR_EN, false), TAG, "rail/reset write failed");
#endif
#ifdef LS_BOARD_XL_USB_PHY_EN
    /* Retain the vendor's PHY-enable sequence. This does not generate USB-A
       VBUS: the AMOLED V1.0 schematic (202601061148, sheet 8) feeds U19 from
       VCC_5V, while the internal battery feeds INPUT_5V. No boost connects
       the battery to VCC_5V. See docs/T_DISPLAY_P4_USB_POWER.md. */
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_USB_PHY_EN, true), TAG, "rail/reset write failed");
#endif

    /* Release resets now that the rail is up. */
#ifdef LS_BOARD_XL_SCREEN_RST
    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_RETURN_ON_ERROR(ls_xl9535_set(LS_BOARD_XL_SCREEN_RST, true), TAG, "rail/reset write failed");
#endif
#ifdef LS_BOARD_XL_TOUCH_RST
    ESP_RETURN_ON_ERROR(ls_board_hw_touch_reset(), TAG, "touch reset");
#endif
#if defined(LS_BOARD_XL_SCREEN_RST) || defined(LS_BOARD_XL_TOUCH_RST)
    vTaskDelay(pdMS_TO_TICKS(20));
#endif

#if C6_VIA_EXPANDER
    /* Restart the companion with the host so SDIO receives a fresh init event. */
#if LS_HAS_C6_HOST_REJOIN
    if (s_rejoining) {
        ESP_LOGW(TAG, "Rejoining C6 without reset");
    } else
#endif
    {
        ESP_RETURN_ON_ERROR(ls_board_hw_c6_enable(false), TAG, "C6 reset assertion failed");
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_RETURN_ON_ERROR(ls_board_hw_c6_release(), TAG, "C6 reset release failed");
#endif

    /* Radios stay in reset.  There is no driver for either yet, and holding
       a part in reset is the honest default for something the firmware
       cannot talk to. */
#ifdef LS_BOARD_XL_RF_SW_VCTL
    /* Park the antenna switch before anything can transmit. */

    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_RF_SW_VCTL, true), TAG,
                        "rf switch park failed");
#endif
#ifdef LS_BOARD_XL_RADIO_RST
    ESP_RETURN_ON_ERROR(ls_xl9535_out(LS_BOARD_XL_RADIO_RST, false), TAG, "rail/reset write failed");
#endif

    ESP_LOGI(TAG, "IO expander rails up");
    return ESP_OK;
#endif
}
