/* See ls_i2c.h for why this exists at all. */
#include "ls_i2c.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "ls_board.h"
#include "ls_pins.h"
#if defined(LS_BOARD_I2C_FROM_BSP)
#include "bsp/esp-bsp.h"
#endif

static const char *TAG = "ls_i2c";

typedef struct {
    int sda;
    int scl;
    int port;
} bus_pins_t;

/* -1 means the board did not declare this bus.  The IDF port number is fixed
   per role so two boards cannot disagree about which controller is which. */
static bus_pins_t BUS[LS_I2C_BUS_COUNT] = {
    [LS_I2C_PRIMARY] = {
#if defined(LS_BOARD_I2C_SDA_GPIO) && defined(LS_BOARD_I2C_SCL_GPIO)
        LS_BOARD_I2C_SDA_GPIO, LS_BOARD_I2C_SCL_GPIO, 0
#else
        -1, -1, -1
#endif
    },
    [LS_I2C_SECONDARY] = {
#if defined(LS_BOARD_I2C2_SDA_GPIO) && defined(LS_BOARD_I2C2_SCL_GPIO)
        LS_BOARD_I2C2_SDA_GPIO, LS_BOARD_I2C2_SCL_GPIO, 1
#else
        -1, -1, -1
#endif
    },
};

static i2c_master_bus_handle_t s_bus[LS_I2C_BUS_COUNT];
static SemaphoreHandle_t s_lock;

/* app_main calls into here long before any other task exists, but the codec
   and the RTC come later and from their own tasks, so the cache needs a
   lock.  Created on the first call, which is single-threaded by
   construction. */
static void lock_init_once(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
}

/* A board with runtime pins puts the IMU bus where the saved table says.
   On the board bus's own pair it is that bus (one controller, shared). */
static bool s_secondary_is_primary;
static void sync_pins(void)
{
    static bool done;
    if (done || !ls_pins_runtime()) return;
    const int sda = ls_pin(LS_PIN_IMU_SDA), scl = ls_pin(LS_PIN_IMU_SCL);
    BUS[LS_I2C_SECONDARY].sda = sda;
    BUS[LS_I2C_SECONDARY].scl = scl;
#if defined(LS_BOARD_I2C_FROM_BSP)
    BUS[LS_I2C_SECONDARY].port = 0;   /* the BSP holds I2C1 */
#else
    BUS[LS_I2C_SECONDARY].port = 1;
#endif
    s_secondary_is_primary = sda == BUS[LS_I2C_PRIMARY].sda && scl == BUS[LS_I2C_PRIMARY].scl;
    done = ls_pins_ready();
}

bool ls_i2c_bus_present(ls_i2c_bus_id_t id)
{
    if (id < 0 || id >= LS_I2C_BUS_COUNT) return false;
    sync_pins();
    return BUS[id].sda >= 0 && BUS[id].scl >= 0;
}

bool ls_i2c_pins(ls_i2c_bus_id_t id, int *sda, int *scl)
{
    if (!ls_i2c_bus_present(id)) return false;
    if (sda) *sda = BUS[id].sda;
    if (scl) *scl = BUS[id].scl;
    return true;
}

esp_err_t ls_i2c_bus(ls_i2c_bus_id_t id, i2c_master_bus_handle_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    if (!ls_i2c_bus_present(id)) return ESP_ERR_NOT_SUPPORTED;
    if (id == LS_I2C_SECONDARY && s_secondary_is_primary) return ls_i2c_bus(LS_I2C_PRIMARY, out);
    lock_init_once();
    if (!s_lock) return ESP_ERR_NO_MEM;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
#if defined(LS_BOARD_I2C_FROM_BSP)
    /* The Waveshare BSP already runs a controller on these pins for the
       codec; a second one on the same pins would fight it. Share its bus. */
    if (!s_bus[id] && id == LS_I2C_PRIMARY) {
        err = bsp_i2c_init();
        if (err == ESP_OK) s_bus[id] = bsp_i2c_get_handle();
        if (err != ESP_OK || !s_bus[id]) {
            ESP_LOGE(TAG, "BSP I2C bus unavailable: %s", esp_err_to_name(err));
            if (err == ESP_OK) err = ESP_ERR_INVALID_STATE;
        } else {
            ESP_LOGI(TAG, "bus %d is the BSP's (SDA%d/SCL%d)", (int)id, BUS[id].sda, BUS[id].scl);
        }
    }
#endif
    if (err == ESP_OK && !s_bus[id]) {
        i2c_master_bus_config_t cfg = {
            .i2c_port = BUS[id].port,
            .sda_io_num = (gpio_num_t)BUS[id].sda,
            .scl_io_num = (gpio_num_t)BUS[id].scl,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        err = i2c_new_master_bus(&cfg, &s_bus[id]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "bus %d (SDA%d/SCL%d) init failed: %s", (int)id,
                     BUS[id].sda, BUS[id].scl, esp_err_to_name(err));
            s_bus[id] = NULL;
        } else {
            /* A reset can land in the middle of a byte, and the slave that
               was sending it keeps SDA low until it is clocked out. The
               driver's first transaction then waits for a bus that never
               goes idle, with no timeout. Clock it free before first use. */
            esp_err_t clear = i2c_master_bus_reset(s_bus[id]);
            ESP_LOGI(TAG, "bus %d up on SDA%d/SCL%d (I2C%d), bus clear %s", (int)id,
                     BUS[id].sda, BUS[id].scl, BUS[id].port, esp_err_to_name(clear));
        }
    }
    if (err == ESP_OK) *out = s_bus[id];
    xSemaphoreGive(s_lock);
    return err;
}

void ls_i2c_line_levels(ls_i2c_bus_id_t id, int *sda, int *scl)
{
    if (sda) *sda = -1;
    if (scl) *scl = -1;
    if (!ls_i2c_bus_present(id)) return;
    /* The driver leaves both pins open-drain with the input path enabled,
       so reading them does not disturb the bus. */
    if (sda) *sda = gpio_get_level((gpio_num_t)BUS[id].sda);
    if (scl) *scl = gpio_get_level((gpio_num_t)BUS[id].scl);
}

#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4)

/* IDF 5.5 uses a binary semaphore for synchronous transfers. If a busy
   receiver preempts a low-priority bus owner, the touch task can time out
   waiting for that semaphore before the first byte goes out. Take the
   board mutex first so the owner inherits the waiting task's priority.
   ls_i2c_bus() creates the mutex before handing out any device. */
static esp_err_t primary_transfer(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t nt,
                                  uint8_t *rx, size_t nr, int timeout_ms)
{
    if (!xSemaphoreTake(s_lock, pdMS_TO_TICKS(timeout_ms))) return ESP_ERR_TIMEOUT;
    const int64_t start = esp_timer_get_time();
    const esp_err_t err = rx ? i2c_master_transmit_receive(dev, tx, nt, rx, nr, timeout_ms)
                             : i2c_master_transmit(dev, tx, nt, timeout_ms);
    const int64_t elapsed = esp_timer_get_time() - start;
    xSemaphoreGive(s_lock);
    if (elapsed >= 30000)
        ESP_LOGW(TAG, "primary %s held by %s for %lu ms (%s)", rx ? "read" : "write",
                 pcTaskGetName(NULL), (unsigned long)(elapsed / 1000), esp_err_to_name(err));
    return err;
}

esp_err_t ls_i2c_primary_read(i2c_master_dev_handle_t dev, const uint8_t *reg, size_t nreg,
                              uint8_t *data, size_t n, int timeout_ms)
{
    return primary_transfer(dev, reg, nreg, data, n, timeout_ms);
}

esp_err_t ls_i2c_primary_write(i2c_master_dev_handle_t dev, const uint8_t *data,
                               size_t n, int timeout_ms)
{
    return primary_transfer(dev, data, n, NULL, 0, timeout_ms);
}
#endif

static bool bus_enter(ls_i2c_bus_id_t id, TickType_t wait)
{
#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4)
    if (id == LS_I2C_PRIMARY) return xSemaphoreTake(s_lock, wait) == pdTRUE;
#endif
    return true;
}

static esp_err_t bus_leave(ls_i2c_bus_id_t id, esp_err_t result)
{
#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4)
    if (id == LS_I2C_PRIMARY) xSemaphoreGive(s_lock);
#endif
    return result;
}

esp_err_t ls_i2c_bus_clear(ls_i2c_bus_id_t id)
{
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = ls_i2c_bus(id, &bus);
    if (err != ESP_OK) return err;
    if (!bus_enter(id, portMAX_DELAY)) return ESP_ERR_TIMEOUT;
    return bus_leave(id, i2c_master_bus_reset(bus));
}

esp_err_t ls_i2c_probe(ls_i2c_bus_id_t id, uint8_t addr, int timeout_ms)
{
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = ls_i2c_bus(id, &bus);
    if (err != ESP_OK) return err;
    if (!bus_enter(id, pdMS_TO_TICKS(timeout_ms))) return ESP_ERR_TIMEOUT;
    return bus_leave(id, i2c_master_probe(bus, addr, timeout_ms));
}

esp_err_t ls_i2c_device(ls_i2c_bus_id_t id, uint8_t addr, uint32_t hz,
                        i2c_master_dev_handle_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = ls_i2c_bus(id, &bus);
    if (err != ESP_OK) return err;

    i2c_device_config_t dev = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = hz,
    };
    if (!bus_enter(id, portMAX_DELAY)) return ESP_ERR_TIMEOUT;
    return bus_leave(id, i2c_master_bus_add_device(bus, &dev, out));
}
