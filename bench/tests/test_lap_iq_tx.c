/* lap_tx_iq on the board: which radio gets a packet session first. */
#include "ls_test.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "ls_decoded.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lr_iq_spectrum.h"
#include "ls_field.h"
#include "ls_lap_radio_io.h"
#include "ls_lora.h"
#include "ls_board_hw.h"
#include "ls_mesh.h"
#include "ls_mixrf.h"
#include "ls_nfc_suite.h"
#include "settings.h"
#include "tx_protection.h"
#include "hackrf_radio.h"
#define ESP_PLATFORM 1
#include "../../components/apps/tui/ls_lap_radio_io_hw.c"

static ls_lora_chip_t chip;
static int sessions, sent;
static esp_err_t answer;
ls_lora_chip_t ls_lora_fitted(void) { return chip; }
int ls_lap_radio_snapshot(int radio, lap_radio_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->present = 1;
    out->kind = chip == LS_LORA_CHIP_SX126X ? LAP_RADIO_KIND_SX1262 : LAP_RADIO_KIND_LR2021;
    return radio ? LAP_RX_ENODEV : 0;
}
uint64_t ls_lap_lr_tx_hz(uint64_t hz, int32_t ppb) { (void)ppb; return hz; }
bool ls_mesh_radio_held(void) { return true; }
uint32_t ls_lora_fsk_bw_snap(uint32_t hz) { return hz; }
/* An SX1262 has no 125 kHz filter, and says so. */
esp_err_t ls_lora_fsk_begin(const ls_fsk_cfg_t *c)
{ sessions++; return chip == LS_LORA_CHIP_SX126X && c->bandwidth_hz == 125000 ? ESP_ERR_INVALID_ARG : ESP_OK; }
esp_err_t ls_lora_iq_send_rate_reason(const uint8_t *d, size_t n, uint32_t hz, int dbm, uint32_t rate, const char **why)
{
    LS_CHECK(d && n == 8 && hz == 433920000 && dbm == 0 && rate == 48000);
    sent++; *why = NULL;
    return answer;
}

static int send_iq(ls_lora_chip_t with, esp_err_t says)
{
    static const int8_t iq[8] = { 100, 0, 0, 100, -100, 0, 0, -100 };
    const lap_packet_config_t c = { .size = sizeof(c), .version = 1, .frequency_hz = 433920000, .bitrate = 4800,
        .bandwidth_hz = 125000, .modulation = LAP_MOD_FSK, .deviation_hz = 5000, .sync_bits = 16 };
    chip = with; answer = says; sessions = sent = 0;
    return tx_start_hw(0, &c, LAP_RECORD_IQ16, iq, sizeof(iq), 48000, 0, false);
}

LS_CASE(the_sx1262_sends_iq_without_a_packet_session_first)
{
    LS_EQ_INT(send_iq(LS_LORA_CHIP_SX126X, ESP_OK), 0);
    LS_EQ_INT(sent, 1);
    LS_EQ_INT(sessions, 0);
    /* A level that changes: the app reads "unsupported". */
    LS_EQ_INT(send_iq(LS_LORA_CHIP_SX126X, ESP_ERR_NOT_SUPPORTED), LAP_RX_EUNSUPPORTED);
}

LS_CASE(the_lr2021_keeps_its_session)
{
    LS_EQ_INT(send_iq(LS_LORA_CHIP_LR20XX, ESP_OK), 0);
    LS_EQ_INT(sent, 1);
    LS_EQ_INT(sessions, 1);
}
