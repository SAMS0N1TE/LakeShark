#include <assert.h>
#include <stdbool.h>
#include <string.h>

/* Include the board-independent TX timing with the no-radio API names kept
   out of the way of the implementation under test. */
#define ls_deviation_tx_start unsupported_deviation_start
#define ls_deviation_tx_feed unsupported_deviation_feed
#define ls_deviation_tx_end unsupported_deviation_end
#define ls_deviation_tx_abort unsupported_deviation_abort
#include "ls_deviation_timing.h"
#undef ls_deviation_tx_start
#undef ls_deviation_tx_feed
#undef ls_deviation_tx_end
#undef ls_deviation_tx_abort

enum { LS_LORA_CHIP_SX126X, LS_LORA_CHIP_LR20XX };
#define LR20XX_BACKEND_BUILT 1
#define portTICK_PERIOD_MS 1
typedef uint32_t TickType_t;

static int s_chip;
static int64_t clock_us;
static bool locked = true, attached = true, done = true;
static esp_err_t route = ESP_OK;
static unsigned starts, frames, stops, lr_feeds, lr_finishes;
static uint8_t contents[2 * LS_DEVIATION_PACKET_MAX];
static size_t sent;

static bool ls_lora_hw_locked_by_me(void) { return locked; }
static bool bound_locked(void) { return attached; }
static void tx_route_settle(void) {}
static esp_err_t ls_board_hw_antenna_tx_begin(void) { return route; }
static int64_t esp_timer_get_time(void) { return clock_us; }
static void esp_rom_delay_us(uint32_t us) { clock_us += us; }
static void vTaskDelay(TickType_t ticks) { clock_us += ticks * 1000u; }

static esp_err_t sx_deviation_begin(uint32_t hz)
{
    assert(hz == 433920000);
    starts++;
    return ESP_OK;
}

static esp_err_t sx_deviation_send(const uint8_t *data, size_t len, uint32_t budget, int64_t until)
{
    assert(len > 0 && len <= LS_DEVIATION_PACKET_MAX);
    assert(budget == ls_deviation_timeout(len));
    assert(budget > ls_deviation_airtime(len) && clock_us + budget < until);
    assert(sent + len <= sizeof(contents));
    memcpy(contents + sent, data, len);
    sent += len;
    frames++;
    return ESP_OK;
}

static esp_err_t sx_deviation_status(bool *finished)
{
    *finished = done;
    return ESP_OK;
}

static esp_err_t sx_deviation_end(void) { stops++; return ESP_OK; }

static int requested;
static esp_err_t lr_deviation_begin(uint32_t hz, int dbm) { requested=dbm; return sx_deviation_begin(hz); }
static esp_err_t lr_deviation_feed(const uint8_t *data, size_t len, int64_t until)
{
    assert(data && len && until > clock_us);
    lr_feeds++;
    return ESP_OK;
}
static esp_err_t lr_deviation_finish(int64_t until)
{
    assert(until > clock_us);
    lr_finishes++;
    return ESP_OK;
}
static esp_err_t lr_deviation_end(void) { return sx_deviation_end(); }

#include "lora_deviation_session.inc"

int main(void)
{
    uint8_t data[430];
    for (unsigned i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i ^ (i >> 3));

    assert(ls_deviation_airtime(255) == 20400);
    assert(ls_deviation_ticks(1000, 64000) == 64);
    assert(ls_deviation_ticks(1000, 32768) == 33);

    assert(ls_deviation_tx_start(433920000, -9) == ESP_OK);
    assert(ls_deviation_tx_feed(data, 101) == ESP_OK && frames == 0);
    assert(ls_deviation_tx_feed(data + 101, 200) == ESP_OK && frames == 1);
    assert(ls_deviation_tx_feed(data + 301, sizeof(data) - 301) == ESP_OK && frames == 1);
    assert(ls_deviation_tx_end() == ESP_OK && frames == 2 && stops == 1);
    assert(sent == sizeof(data) && memcmp(data, contents, sizeof(data)) == 0);

    assert(ls_deviation_tx_start(433920000, 0) == ESP_ERR_INVALID_ARG && starts == 1);
    s_chip = LS_LORA_CHIP_LR20XX;
    assert(ls_deviation_tx_start(433920000, 0) == ESP_OK && requested == 0);
    assert(ls_deviation_tx_feed(data, 200) == ESP_OK);
    ls_deviation_tx_abort();
    assert(starts == 2 && frames == 2 && stops == 2 && lr_feeds == 1 && lr_finishes == 0);
    assert(ls_deviation_tx_start(433920000, -9) == ESP_OK);
    assert(requested == -9);
    assert(ls_deviation_tx_feed(data, 100) == ESP_OK);
    assert(ls_deviation_tx_end() == ESP_OK && lr_feeds == 2 && lr_finishes == 1 && stops == 3);

    s_chip = LS_LORA_CHIP_SX126X;
    sent = 0;
    assert(ls_deviation_tx_start(433920000, -9) == ESP_OK);
    assert(ls_deviation_tx_feed(data, 255) == ESP_OK);
    done = false;
    assert(ls_deviation_tx_end() == ESP_ERR_TIMEOUT && stops == 4);
    assert(!s_deviation.radio);

    assert(ls_deviation_tx_start(433920000, -9) == ESP_OK);
    clock_us += LS_DEVIATION_SESSION_US;
    assert(ls_deviation_tx_feed(data, 100) == ESP_ERR_TIMEOUT && stops == 5 && frames == 3);

    assert(ls_deviation_tx_start(433920000, -9) == ESP_OK);
    clock_us += LS_DEVIATION_SESSION_US - 1000;
    assert(ls_deviation_tx_feed(data, 11) == ESP_OK);
    assert(ls_deviation_tx_end() == ESP_ERR_TIMEOUT && stops == 6 && frames == 3);

    route = ESP_ERR_INVALID_STATE;
    assert(ls_deviation_tx_start(433920000, -9) == route && stops == 7 && frames == 3);
    assert(ls_deviation_tx_start(150000000, -9) == ESP_ERR_INVALID_ARG);
    locked = false;
    assert(ls_deviation_tx_start(433920000, -9) == ESP_ERR_INVALID_STATE);
    return 0;
}
