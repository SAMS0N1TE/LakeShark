/* LS_TEST_SOURCES: ls_lora.c, ls_lora_sx126x.c, ls_lora_lr20xx.c and ls_spi.c against the SPI and GPIO shims */

#include "ls_test.h"
#include "ls_lora.h"
#include "ls_lora_priv.h"
#include "esp_heap_caps.h"
#include "ls_spi.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_timer.h"

#include <string.h>

/* ---------------------------------------------------------------- fakes -- */

/* The expander carries reset; the driver only writes it. */
static int s_rst_writes;
esp_err_t ls_xl9535_out(int pin, bool level)
{
    (void)pin; (void)level;
    s_rst_writes++;
    return ESP_OK;
}

bool ls_xl9535_ready(void) { return true; }

/* Linked in for the LR20xx backend's antenna choice; an SX1262 never asks. */
bool ls_board_hw_antenna_is_external(void) { return false; }
bool ls_board_hw_antenna_tx_allowed(void) { return true; }
esp_err_t ls_board_hw_antenna_tx_begin(void) { return ESP_OK; }
void ls_board_hw_antenna_tx_end(void) { }
static bool s_stub_mmcx_tx;
void ls_board_hw_antenna_set_mmcx_tx(bool tx) { s_stub_mmcx_tx = tx; }
bool ls_board_hw_antenna_mmcx_tx(void) { return s_stub_mmcx_tx; }

/* Direction, which the driver sets once for DIO1 so a later change to the
   board bring-up cannot turn the radio's interrupt line into an output. The
   fake records it because "asking is possible" is the whole contract. */
static bool s_dio1_is_output = true;
esp_err_t ls_xl9535_set_dir(int pin, bool output)
{
    (void)pin;
    s_dio1_is_output = output;
    return ESP_OK;
}

/* DIO1 as the part would drive it: the driver polls this for packet done.
   Low is the resting state, which is what a test that is not sending sees. */
static bool s_dio1_level;
esp_err_t ls_xl9535_get(int pin, bool *level)
{
    (void)pin;
    if (level) *level = s_dio1_level;
    return ESP_OK;
}

/* BUSY, as the part would drive it: high for `s_busy_for` reads after each
   command, then low. */
static int s_busy_for;
static int s_busy_reads;

/* The driver configures BUSY as an input once at start; nothing here depends
   on what it asked for, only that asking is possible. */
esp_err_t gpio_config(const gpio_config_t *cfg) { (void)cfg; return ESP_OK; }
esp_err_t gpio_set_level(gpio_num_t pin, uint32_t level)
{
    (void)pin; (void)level;
    return ESP_OK;
}

int gpio_get_level(gpio_num_t pin)
{
    (void)pin;
    s_busy_reads++;
    ls_shim_time_advance(200);
    if (s_busy_for > 0) { s_busy_for--; return 1; }
    return 0;
}

/* ------------------------------------------------------------ responder -- */

/* What the part says back. Opcode 0xC0 is GetStatus, 0x1D is ReadRegister. */
typedef struct {
    uint8_t status;        /* the byte GetStatus returns                   */
    uint8_t reg[2];        /* the two bytes at the requested register      */
    int     commands;      /* how many transfers arrived                   */
    uint8_t last_opcode;
    size_t  last_len;
} part_t;

static void respond(const uint8_t *tx, uint8_t *rx, size_t len, void *ctx)
{
    part_t *p = (part_t *)ctx;
    p->commands++;
    p->last_opcode = len ? tx[0] : 0;
    p->last_len = len;

    if (!rx || !len) return;
    uint8_t op = tx[0];

    /* Full duplex: the reply lands in the same buffer, one byte later than
       the opcode, which is what the driver's offsets assume. */
    if (op == 0xC0 && len >= 2) {
        rx[1] = p->status;
    } else if (op == 0x1D && len >= 6) {
        /* opcode, addr hi, addr lo, NOP, then the data. */
        rx[4] = p->reg[0];
        rx[5] = p->reg[1];
    }
    /* Every command is answered with BUSY going high, as the part does. */
    s_busy_for = 2;
}

static part_t s_part;

static void bring_up(uint8_t status, uint8_t r0, uint8_t r1)
{
    ls_shim_spi_reset_counters();
    memset(&s_part, 0, sizeof(s_part));
    s_part.status = status;
    s_part.reg[0] = r0;
    s_part.reg[1] = r1;
    s_busy_for = 0;
    s_busy_reads = 0;
    s_rst_writes = 0;
    ls_shim_spi_on_transfer(respond, &s_part);
    /* start() returns early once it has succeeded, so a case that wants the
       liveness check to run has to forget the previous one first. */
    ls_lora_stop();
}


static uint8_t fsk_mod[9], fsk_packet[10], fsk_sync[4];
static int fsk_rx_starts, fsk_txs;
static bool fsk_ready;
static void respond_fsk(const uint8_t *tx, uint8_t *rx, size_t n, void *ctx)
{
    uint8_t op = tx[0];
    if (op == 0x8b && n == 9) memcpy(fsk_mod, tx, n);
    if (op == 0x8c && n == 10) memcpy(fsk_packet, tx, n);
    if (op == 0x0d && n == 4 && tx[1] == 6 && tx[2] >= 0xc0 && tx[2] < 0xc4)
        fsk_sync[tx[2] - 0xc0] = tx[3];
    if (op == 0x82) fsk_rx_starts++;
    if (op == 0x83) fsk_txs++;
    respond(tx, rx, n, ctx);
    if (!rx) return;
    if (op == 0x12 && n == 4) { rx[2] = 0; rx[3] = fsk_ready ? 2 : 0; }
    if (op == 0x13 && n == 4) { rx[2] = 64; rx[3] = 192; }
    if (op == 0x1e && n == 67) {
        for (int i = 0; i < 64; i++) rx[i + 3] = (uint8_t)i;
    }
    if (op == 0x14 && n == 5) { rx[2] = 0; rx[3] = 180; rx[4] = 190; }
}

/* Cases register in reverse order; keep the existing cold-start case first. */

static uint8_t rssi_status;
static void respond_rssi(const uint8_t *tx,uint8_t *rx,size_t n,void *ctx)
{
    uint8_t op=tx[0];respond(tx,rx,n,ctx);
    if(op==0x15 && n==3 && rx){rx[1]=rssi_status;rx[2]=200;}
}
static uint16_t activity_irq;
static void respond_activity(const uint8_t *tx,uint8_t *rx,size_t n,void *ctx) {
    uint8_t op=n?tx[0]:0;respond_rssi(tx,rx,n,ctx);
    if(op==0x12 && n==4 && rx) {rx[2]=activity_irq>>8;rx[3]=activity_irq;}
    if(op==0x02)activity_irq=0;
}
/* DOPPLER RADAR's tone: SetTxContinuousWave only inside the ISM limits,
   nothing else on the radio meanwhile, and the LoRa receive back after. */
static int cw_starts, cw_rx_starts, cw_standbys;
static uint8_t cw_freq[5], cw_power[3];
static void respond_cw(const uint8_t *tx, uint8_t *rx, size_t n, void *ctx)
{
    const uint8_t op = n ? tx[0] : 0;
    if (op == 0xD1) cw_starts++;
    if (op == 0x82) cw_rx_starts++;
    if (op == 0x80) cw_standbys++;
    if (op == 0x86 && n == 5) memcpy(cw_freq, tx, 5);
    if (op == 0x8E && n == 3) memcpy(cw_power, tx, 3);
    respond(tx, rx, n, ctx);
}
/* A code sent as edges: one carrier on or off for each of them, in order,
   and the carrier off at the end. The host has no clock to time them by. */
static uint8_t key_op[32];
static int keys_seen;
static void respond_keyed(const uint8_t *tx, uint8_t *rx, size_t n, void *ctx)
{
    const uint8_t op = n ? tx[0] : 0;
    if ((op == 0xD1 || op == 0x80) && keys_seen < 32) key_op[keys_seen++] = op;
    respond_cw(tx, rx, n, ctx);
}
LS_CASE(a_code_sent_as_edges_keys_the_carrier_once_for_each)
{
    bring_up(0x22, 0x14, 0x24);
    ls_lora_cfg_t cfg; ls_lora_cfg_default(&cfg);
    LS_EQ_INT(ls_lora_configure(&cfg), ESP_OK);
    ls_shim_spi_on_transfer(respond_keyed, &s_part);
    static const int32_t edges[] = {400, -400, 1200, -400, 400, -12400, 400, -400, 1200, -400};
    const int n = (int)(sizeof(edges) / sizeof(edges[0]));
    keys_seen = 0;
    ls_shim_time_live(1);
    LS_EQ_INT(ls_lora_ook_edges(433920000u, -9, edges, (size_t)n), ESP_OK);
    ls_shim_time_live(0);
    int k = 0;
    while (k < keys_seen && key_op[k] != 0xD1) k++;
    LS_CHECK(k + n <= keys_seen);
    for (int i = 0; i < n; i++) LS_EQ_UINT(key_op[k + i], edges[i] > 0 ? 0xD1 : 0x80);
    for (int i = k + n; i < keys_seen; i++) LS_EQ_UINT(key_op[i], 0x80);
    LS_CHECK(!ls_lora_is_transmitting());
}
LS_CASE(the_radar_tone_is_a_low_power_ism_carrier_and_lora_comes_back)
{
    bring_up(0x22, 0x14, 0x24);
    ls_lora_cfg_t cfg; ls_lora_cfg_default(&cfg);
    LS_EQ_INT(ls_lora_configure(&cfg), ESP_OK);
    LS_EQ_INT(ls_lora_receive(), ESP_OK);
    ls_shim_spi_on_transfer(respond_cw, &s_part);
    cw_starts = cw_rx_starts = cw_standbys = 0;
    /* outside the band or over the power cap: refused, nothing sent */
    LS_EQ_INT(ls_lora_cw_begin(915000000u, 0, false), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(ls_lora_cw_begin(915000000u, -10, false), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(ls_lora_cw_begin(940000000u, -9, false), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(ls_lora_cw_begin(446000000u, -9, false), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(cw_starts, 0);
    LS_CHECK(ls_lora_cw_allowed(433920000u, -3) && ls_lora_cw_allowed(902000000u, -9));
    LS_EQ_INT(ls_lora_cw_begin(915000000u, -9, false), ESP_OK);
    LS_EQ_INT(cw_starts, 1);
    const uint64_t steps = ((uint64_t)915000000u << 25) / 32000000u;
    LS_EQ_UINT(cw_freq[1], (uint8_t)(steps >> 24)); LS_EQ_UINT(cw_freq[4], (uint8_t)steps);
    LS_EQ_INT((int8_t)cw_power[1], -9);
    LS_CHECK(ls_lora_is_transmitting());
    uint8_t b = 1;
    LS_EQ_INT(ls_lora_send(&b, 1), ESP_ERR_INVALID_STATE);      /* nothing else meanwhile */
    LS_EQ_INT(ls_lora_cw_begin(915000000u, -9, false), ESP_ERR_INVALID_STATE);
    const int rx_before = cw_rx_starts;
    LS_EQ_INT(ls_lora_cw_end(), ESP_OK);
    LS_CHECK(!ls_lora_is_transmitting());
    LS_CHECK(cw_standbys >= 1);
    LS_EQ_INT(cw_rx_starts, rx_before + 1);                   /* receiving again */
    LS_EQ_INT((int8_t)cw_power[1], cfg.power_dbm);            /* its own power back */
    LS_EQ_INT(ls_lora_cw_end(), ESP_OK);                      /* twice is harmless */
}

LS_CASE(detector_activity_sx1262_irq_and_no_transmit) {
    bring_up(0x22,0x14,0x24);ls_lora_cfg_t cfg;ls_lora_cfg_default(&cfg);cfg.implicit_rx_bytes=8;cfg.crc_on=false;
    LS_EQ_INT(ls_lora_configure(&cfg),ESP_OK);LS_EQ_INT(ls_lora_receive(),ESP_OK);
    uint8_t payload=0;LS_EQ_INT(ls_lora_send(&payload,1),ESP_ERR_INVALID_STATE);
    rssi_status=0x54;ls_shim_spi_on_transfer(respond_activity,&s_part);
    activity_irq=4|16;float dbm=0;
    LS_EQ_INT(ls_lora_activity(&dbm),LS_LORA_PREAMBLE|LS_LORA_HEADER);
    LS_NEAR(dbm,-100,.01);LS_EQ_INT(activity_irq,0);LS_CHECK(!ls_lora_is_transmitting());
    LS_EQ_INT(ls_lora_activity(&dbm),0);
    activity_irq=2;LS_EQ_INT(ls_lora_activity(&dbm),LS_LORA_END|LS_LORA_HEADER);LS_CHECK(ls_lora_is_receiving());
    activity_irq=4;rssi_status=0xff;LS_EQ_INT(ls_lora_activity(&dbm),-1);
}

static uint8_t hop_ops[48], hop_mod[5], hop_pkt[7], hop_irq[9], hop_sync[2], hop_stby;
static int hop_n;
static uint16_t peek_irq;
static void respond_hop(const uint8_t *tx, uint8_t *rx, size_t n, void *ctx)
{
    respond(tx, rx, n, ctx);
    const uint8_t op = n ? tx[0] : 0;
    if (hop_n < 48) hop_ops[hop_n++] = op;
    if (op == 0x8B && n == 5) memcpy(hop_mod, tx, 5);
    if (op == 0x8C && n == 7) memcpy(hop_pkt, tx, 7);
    if (op == 0x08 && n == 9) memcpy(hop_irq, tx, 9);
    if (op == 0x80 && n >= 2) hop_stby = tx[1];
    if (op == 0x0D && n == 4 && tx[1] == 0x07 && (tx[2] == 0x40 || tx[2] == 0x41)) hop_sync[tx[2] - 0x40] = tx[3];
    if (op == 0x12 && n == 4 && rx) { rx[2] = (uint8_t)(peek_irq >> 8); rx[3] = (uint8_t)peek_irq; }
    if (op == 0x02) peek_irq = 0;
}

LS_CASE(a_receive_hop_changes_preset_without_calibrating_and_peek_never_clears)
{
    bring_up(0x22, 0x14, 0x24);
    ls_lora_cfg_t mc; ls_lora_cfg_default(&mc);
    LS_EQ_INT(ls_lora_configure(&mc), ESP_OK);
    LS_EQ_INT(ls_lora_receive(), ESP_OK);
    ls_shim_spi_on_transfer(respond_hop, &s_part);
    hop_n = 0;
    ls_lora_cfg_t mt = mc;
    mt.freq_hz = 913125000u; mt.sf = 9; mt.bw_hz = 250000; mt.preamble = 16; mt.sync_word = 0x2B;
    LS_EQ_INT(ls_lora_rx_hop(&mt), ESP_OK);
    LS_EQ_INT(hop_stby, 0x01);
    for (int i = 0; i < hop_n; i++)
        LS_CHECK(hop_ops[i] != 0x89 && hop_ops[i] != 0x98 && hop_ops[i] != 0x8A && hop_ops[i] != 0x8E);
    LS_EQ_INT(hop_ops[hop_n - 1], 0x82);
    LS_EQ_INT(hop_mod[1], 9); LS_EQ_INT(hop_mod[2], 0x05); LS_EQ_INT(hop_mod[3], 1); LS_EQ_INT(hop_mod[4], 0);
    LS_EQ_INT(hop_pkt[2], 16);
    LS_EQ_INT(hop_sync[0], 0x24); LS_EQ_INT(hop_sync[1], 0xB4);
    LS_EQ_INT(((hop_irq[1] << 8) | hop_irq[2]) & 0x14, 0x14);
    LS_EQ_INT(((hop_irq[3] << 8) | hop_irq[4]) & 0x14, 0);
    LS_EQ_INT(ls_lora_cfg()->sf, 9);
    LS_EQ_INT(ls_lora_cfg()->freq_hz, 913125000);
    LS_EQ_INT(ls_lora_cfg()->power_dbm, mc.power_dbm);
    LS_CHECK(ls_lora_is_receiving());
    hop_n = 0; peek_irq = 4;
    LS_EQ_INT(ls_lora_rx_peek(), LS_LORA_PREAMBLE);
    peek_irq = 4 | 16 | 2;
    LS_EQ_INT(ls_lora_rx_peek(), LS_LORA_PREAMBLE | LS_LORA_HEADER | LS_LORA_END);
    for (int i = 0; i < hop_n; i++) LS_CHECK(hop_ops[i] != 0x02);
    LS_EQ_INT(peek_irq, 4 | 16 | 2);
    ls_lora_cfg_t hot = mt; hot.power_dbm = 10;
    LS_EQ_INT(ls_lora_rx_hop(&hot), ESP_ERR_NOT_SUPPORTED);
    ls_lora_cfg_t far = mt; far.freq_hz = 868000000u;
    LS_EQ_INT(ls_lora_rx_hop(&far), ESP_ERR_NOT_SUPPORTED);
    LS_EQ_INT(ls_lora_rx_hop(NULL), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(ls_lora_cfg()->sf, 9);
    LS_EQ_INT(ls_lora_rx_hop(&mc), ESP_OK);
    LS_EQ_INT(hop_mod[1], 7); LS_EQ_INT(hop_mod[2], 0x03); LS_EQ_INT(hop_pkt[2], 32);
    LS_EQ_INT(hop_sync[0], 0x14); LS_EQ_INT(hop_sync[1], 0x24);
    uint8_t b = 1;
    LS_EQ_INT(ls_lora_send(&b, 1), ESP_OK);
    LS_EQ_INT(ls_lora_rx_peek(), -1);
    LS_EQ_INT(ls_lora_rx_hop(&mt), ESP_ERR_INVALID_STATE);
}

static uint8_t pkt_hdr;
static void respond_pkt(const uint8_t *tx, uint8_t *rx, size_t n, void *ctx)
{
    respond(tx, rx, n, ctx);
    if (!rx || !n) return;
    if (tx[0] == 0x12 && n == 4) { rx[2] = 0; rx[3] = 2; }                        /* RxDone */
    if (tx[0] == 0x13 && n == 4) { rx[2] = 3; rx[3] = 0; }
    if (tx[0] == 0x1E) for (size_t i = 3; i < n; i++) rx[i] = (uint8_t)i;
    if (tx[0] == 0x1D && tx[1] == 0x07 && tx[2] == 0x6B) rx[4] = pkt_hdr;
}

LS_CASE(a_packet_that_says_it_has_no_checksum_is_delivered_marked)
{
    bring_up(0x22, 0x14, 0x24);
    ls_lora_cfg_t c; ls_lora_cfg_default(&c);
    LS_EQ_INT(ls_lora_configure(&c), ESP_OK);
    LS_EQ_INT(ls_lora_receive(), ESP_OK);
    ls_shim_spi_on_transfer(respond_pkt, &s_part);
    uint8_t buf[16];
    s_dio1_level = true;
    pkt_hdr = 0x00;
    LS_EQ_INT(ls_lora_poll(buf, sizeof(buf), NULL, NULL), 3);
    LS_CHECK(ls_lora_rx_no_crc());
    pkt_hdr = 0x10;
    LS_EQ_INT(ls_lora_poll(buf, sizeof(buf), NULL, NULL), 3);
    LS_CHECK(!ls_lora_rx_no_crc());
    c.implicit_rx_bytes = 3; pkt_hdr = 0x00;
    LS_EQ_INT(ls_lora_configure(&c), ESP_OK);
    LS_EQ_INT(ls_lora_receive(), ESP_OK);
    LS_EQ_INT(ls_lora_poll(buf, sizeof(buf), NULL, NULL), 3);
    LS_CHECK(!ls_lora_rx_no_crc());
    s_dio1_level = false;
}

LS_CASE(short_radio_frames_use_inline_dma_and_failures_preserve_the_reply)
{
    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ls_lora_start(), ESP_OK);
    uint8_t tx[5] = {0xC0, 0, 0, 0, 0}, rx[5];
    const unsigned before = ls_shim_spi_inline_transfers();
    const unsigned heap_before = ls_shim_heap_call_count();
    ls_lora_hw_lock();
    for (size_t n = 1; n <= 4; n++)
        LS_EQ_INT(ls_lora_hw_transfer_bytes(tx, rx, n), ESP_OK);
    LS_EQ_UINT(ls_shim_spi_inline_transfers() - before, 4);
    LS_EQ_INT(ls_lora_hw_transfer_bytes(tx, rx, 5), ESP_OK);
    LS_EQ_UINT(ls_shim_spi_inline_transfers() - before, 4);
    LS_EQ_UINT(ls_shim_heap_call_count(), heap_before);
    memset(rx, 0xA5, sizeof(rx));
    ls_shim_spi_fail_next_transfer(ESP_ERR_NO_MEM);
    LS_EQ_INT(ls_lora_hw_transfer_bytes(tx, rx, 3), ESP_ERR_NO_MEM);
    for (unsigned i = 0; i < sizeof(rx); i++) LS_EQ_UINT(rx[i], 0xA5);
    ls_lora_hw_unlock();
}

LS_CASE(rssi_and_spectrum_reject_absent_or_failed_radio_responses)
{
    bring_up(0x22,0x14,0x24);
    ls_lora_cfg_t cfg;ls_lora_cfg_default(&cfg);
    LS_EQ_INT(ls_lora_configure(&cfg),ESP_OK);LS_EQ_INT(ls_lora_receive(),ESP_OK);
    ls_shim_spi_on_transfer(respond_rssi,&s_part);
    float dbm=42;rssi_status=0xff;
    LS_CHECK(ls_lora_rssi_inst(&dbm)!=ESP_OK);LS_NEAR(dbm,42,.01);
    rssi_status=0;LS_CHECK(ls_lora_rssi_inst(&dbm)!=ESP_OK);
    rssi_status=0x58;LS_CHECK(ls_lora_rssi_inst(&dbm)!=ESP_OK);
    rssi_status=0x52;LS_EQ_INT(ls_lora_rssi_inst(&dbm),ESP_OK);
    rssi_status=0x54;LS_EQ_INT(ls_lora_rssi_inst(&dbm),ESP_OK);LS_NEAR(dbm,-100,.01);
    LS_EQ_INT(ls_lora_scan_begin(909525000,911525000),ESP_OK);
    float bins[64];bool done=true;rssi_status=0xff;
    LS_EQ_INT(ls_lora_scan_pass(bins,64,&done),0);LS_CHECK(!done);
    rssi_status=0x54;LS_EQ_INT(ls_lora_scan_pass(bins,64,&done),64);
    LS_CHECK(!done);int passes=1;
    while(!done && passes<65){LS_EQ_INT(ls_lora_scan_pass(bins,64,&done),64);passes++;}
    LS_CHECK(done && passes>1);
    for(int i=0;i<64;i++)LS_NEAR(bins[i],-100,.01);
    LS_EQ_INT(ls_lora_scan_end(),ESP_OK);ls_lora_stop();
}

/* As measured on the board: 300 us at 500 kHz, through 125 kHz and less twice
   what the plan says, for hops and for full starts. */
extern uint32_t ls_shim_delay_longest_us;
LS_CASE(a_narrow_sweep_waits_until_the_level_is_true)
{
    bring_up(0x22,0x14,0x24);
    ls_lora_cfg_t cfg;ls_lora_cfg_default(&cfg);
    LS_EQ_INT(ls_lora_configure(&cfg),ESP_OK);LS_EQ_INT(ls_lora_receive(),ESP_OK);
    ls_shim_spi_on_transfer(respond_rssi,&s_part);rssi_status=0x54;
    static const struct { uint32_t step, us; } T[] = { { 400000, 300 }, { 100000, 2400 }, { 25000, 9600 } };
    float bins[21];bool done;
    for (unsigned i = 0; i < 3; i++) for (unsigned hop = 0; hop < 2; hop++) {
        ls_lora_sx_hop(hop ? 300 : 0, 4000000);
        LS_EQ_INT(ls_lora_scan_begin(910000000, 910000000 + 20 * T[i].step), ESP_OK);
        LS_EQ_INT(ls_lora_scan_pass(bins, 21, &done), 21);
        ls_shim_delay_longest_us = 0;
        LS_EQ_INT(ls_lora_scan_pass(bins, 21, &done), 21);
        LS_EQ_UINT(ls_shim_delay_longest_us, T[i].us);
        LS_EQ_INT(ls_lora_scan_end(), ESP_OK);
    }
    ls_lora_sx_hop(300, 4000000);ls_lora_stop();
}

/* A scanner's step: standby on the crystal, image calibration only when the
   step leaves the window the last one covered, the new frequency and receive
   again; nothing that would reconfigure the part. */
static int rt_cal, rt_cfg, rt_rx, rt_standby_xosc;
static uint8_t rt_freq[5], rt_cal_args[3];
static void respond_retune(const uint8_t *tx, uint8_t *rx, size_t n, void *ctx)
{
    const uint8_t op = n ? tx[0] : 0;
    if (op == 0x98 && n == 3) { rt_cal++; memcpy(rt_cal_args, tx, 3); }
    if (op == 0x86 && n == 5) memcpy(rt_freq, tx, 5);
    if (op == 0x82) rt_rx++;
    if (op == 0x80 && n == 2 && tx[1] == 0x01) rt_standby_xosc++;
    if (op == 0x8B || op == 0x89 || op == 0x96) rt_cfg++;   /* modulation, calibrate, regulator */
    respond_rssi(tx, rx, n, ctx);
}
LS_CASE(rx_retune_moves_receive_and_calibrates_once_per_window)
{
    bring_up(0x22, 0x14, 0x24);
    ls_lora_cfg_t cfg; ls_lora_cfg_default(&cfg);                /* 902-928 calibrated */
    LS_CHECK(ls_lora_rx_retune(915000000) != ESP_OK);             /* nothing started or configured yet */
    LS_EQ_INT(ls_lora_configure(&cfg), ESP_OK);
    LS_EQ_INT(ls_lora_receive(), ESP_OK);
    ls_shim_spi_on_transfer(respond_retune, &s_part);
    rt_cal = rt_cfg = rt_rx = rt_standby_xosc = 0;
    LS_EQ_INT(ls_lora_rx_retune(915000000), ESP_OK);
    LS_EQ_INT(rt_cal, 0); LS_EQ_INT(rt_cfg, 0); LS_EQ_INT(rt_rx, 1); LS_EQ_INT(rt_standby_xosc, 1);
    const uint32_t steps = (uint32_t)(((uint64_t)915000000 << 25) / 32000000u);
    LS_EQ_INT(rt_freq[1], (steps >> 24) & 0xFF); LS_EQ_INT(rt_freq[4], steps & 0xFF);
    LS_CHECK(ls_lora_is_receiving());
    LS_EQ_UINT(ls_lora_cfg()->freq_hz, 915000000u);
    LS_EQ_INT(ls_lora_rx_retune(703000000), ESP_OK);             /* a new band: one calibration */
    LS_EQ_INT(rt_cal, 1); LS_EQ_INT(rt_cal_args[1], 700 / 4); LS_EQ_INT(rt_cal_args[2], 732 / 4);
    for (uint32_t f = 705000000; f <= 731000000; f += 2000000) LS_EQ_INT(ls_lora_rx_retune(f), ESP_OK);
    LS_EQ_INT(rt_cal, 1);                                         /* the window covers the band */
    LS_EQ_INT(ls_lora_rx_retune(733000000), ESP_OK);
    LS_EQ_INT(rt_cal, 2);
    LS_EQ_INT(rt_cfg, 0);
    LS_EQ_INT(ls_lora_rx_retune(100000000), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(ls_lora_scan_begin(902000000, 928000000), ESP_OK);
    LS_EQ_INT(ls_lora_rx_retune(915000000), ESP_ERR_INVALID_STATE);  /* the sweep has the part */
    LS_EQ_INT(ls_lora_scan_end(), ESP_OK);
    LS_EQ_INT(ls_lora_rx_retune(915000000), ESP_OK);
    ls_lora_stop();
}

LS_CASE(fsk_receive_preserves_lora_and_has_no_packet_restart)
{
    bring_up(0x22, 0x14, 0x24);
    ls_lora_cfg_t saved; ls_lora_cfg_default(&saved);
    LS_EQ_INT(ls_lora_configure(&saved), ESP_OK);
    LS_EQ_INT(ls_lora_receive(), ESP_OK);
    ls_shim_spi_on_transfer(respond_fsk, &s_part);
    fsk_ready = false; fsk_rx_starts = fsk_txs = 0;
    ls_fsk_cfg_t cfg = {929000000, 1200, 4500, 19500, 0x7cd215d8, 64};
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_OK);
    LS_CHECK(ls_lora_fsk_active());
    LS_EQ_INT(fsk_mod[1], 0x0d); LS_EQ_INT(fsk_mod[2], 0x05); LS_EQ_INT(fsk_mod[3], 0x55);
    LS_EQ_INT(fsk_mod[5], 0x1d);
    LS_EQ_INT(fsk_packet[3], 0); LS_EQ_INT(fsk_packet[4], 32);
    LS_EQ_INT(fsk_packet[7], 64); LS_EQ_INT(fsk_packet[8], 1); LS_EQ_INT(fsk_packet[9], 0);
    LS_EQ_INT(fsk_sync[0], 0x7c); LS_EQ_INT(fsk_sync[3], 0xd8);
    LS_EQ_INT(ls_lora_configure(&saved), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(ls_lora_scan_begin(902000000, 928000000), ESP_ERR_INVALID_STATE);
    uint8_t packet[64]; float rssi;
    LS_EQ_INT(ls_lora_send(packet, 64), ESP_ERR_INVALID_STATE);
    LS_EQ_INT(ls_lora_fsk_poll(packet, 64, &rssi), 0);
    fsk_ready = true;
    LS_EQ_INT(ls_lora_fsk_poll(packet, 63, &rssi), -1);
    LS_EQ_INT(ls_lora_fsk_poll(packet, 64, &rssi), 64);
    LS_EQ_INT(packet[0], 0); LS_EQ_INT(packet[63], 63); LS_NEAR(rssi, -95, 0.01);
    LS_EQ_INT(ls_lora_fsk_poll(packet, 64, &rssi), 64);
    LS_EQ_INT(fsk_rx_starts, 1); LS_EQ_INT(fsk_txs, 0);
    LS_EQ_INT(ls_lora_fsk_end(), ESP_OK);
    cfg.rssi_at_sync = true;                     /* the level at the sync word, not the average */
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_OK);
    LS_EQ_INT(ls_lora_fsk_poll(packet, 64, &rssi), 64); LS_NEAR(rssi, -90, 0.01);
    LS_EQ_INT(ls_lora_fsk_end(), ESP_OK);
    cfg.rssi_at_sync = false;
    LS_CHECK(!ls_lora_fsk_active());
    LS_CHECK(ls_lora_is_receiving());
    LS_EQ_UINT(ls_lora_cfg()->freq_hz, saved.freq_hz);
    LS_EQ_UINT(ls_lora_cfg()->sf, saved.sf);
    cfg.bitrate = 512;
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_ERR_INVALID_ARG);
    cfg.bitrate = 2400; cfg.bandwidth_hz = 4800;
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_ERR_INVALID_ARG);
    cfg.bandwidth_hz = 19500;
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_OK);
    LS_EQ_INT(fsk_mod[1], 0x06); LS_EQ_INT(fsk_mod[2], 0x82); LS_EQ_INT(fsk_mod[3], 0xab);
    LS_EQ_INT(ls_lora_fsk_end(), ESP_OK);

    /* A sync word match can only be as long as the sync word. The part will
       match 64 bits and begin writes four registers from a uint32_t, so 40 is
       a whole byte of match against a register nobody set - which does not
       fail, it just never hears anything. 40 is a multiple of eight on
       purpose: it is refused for its length and nothing else. */
    cfg.sync_bits = 32;
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_OK);
    LS_EQ_INT(ls_lora_fsk_end(), ESP_OK);
    cfg.sync_bits = 40;
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_ERR_INVALID_ARG);
    cfg.sync_bits = 8;
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_OK);
    LS_EQ_INT(ls_lora_fsk_end(), ESP_OK);
    cfg.sync_bits = 0;
}

/* ---------------------------------------------------------------- cases -- */

LS_CASE(bringing_the_radio_up_takes_the_bus_and_releases_reset)
{
    /* 0x22 is what the board actually reports: standby, last command fine. */
    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());
    LS_CHECK(ls_lora_present());

    LS_CHECK_MSG(ls_shim_spi_bus_up(SPI2_HOST), "the radio bus was not opened");
    LS_CHECK_MSG(ls_shim_spi_devices() >= 1, "no device was registered");
    /* Reset is driven low then high; the driver owns that, not the board. */
    LS_CHECK_MSG(s_rst_writes >= 2,
                 "reset was written %d times, expected a pulse", s_rst_writes);
}

LS_CASE(probe_devices_can_be_removed_without_exhausting_the_shared_bus)
{
    LS_EQ_INT(ls_spi_bus(LS_SPI_RADIO),ESP_OK);
    unsigned before=ls_shim_spi_devices();
    for(int i=0;i<32;i++) {
        spi_device_handle_t dev=NULL;
        LS_EQ_INT(ls_spi_device(LS_SPI_RADIO,-1,0,1000000,1,&dev),ESP_OK);
        LS_EQ_UINT(ls_shim_spi_devices(),before+1);
        LS_EQ_INT(ls_spi_remove(LS_SPI_RADIO,dev),ESP_OK);
        LS_EQ_UINT(ls_shim_spi_devices(),before);
    }
    LS_EQ_INT(ls_spi_remove(LS_SPI_RADIO,NULL),ESP_ERR_INVALID_ARG);
}

LS_CASE(a_bus_that_is_already_open_is_not_opened_twice)
{
    /* Four parts share this bus and each will call ls_spi_bus. The real
       driver returns an error on a second initialise of the same host, so
       the caching is what keeps the second radio from failing to start. */
    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());
    unsigned devices = ls_shim_spi_devices();

    LS_EQ_INT(ESP_OK, ls_lora_start());
    LS_EQ_INT((int)devices, (int)ls_shim_spi_devices());
}

LS_CASE(every_command_waits_for_busy_to_fall_first)
{
    /* The handshake. Each command answered by the part raises BUSY for two
       reads, so a driver that waits will poll it and a driver that does not
       will show no reads at all beyond the first. */
    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());

    int before = s_busy_reads;
    uint8_t st = 0;
    LS_EQ_INT(ESP_OK, ls_lora_status(&st));
    LS_CHECK_MSG(s_busy_reads > before,
                 "a command was issued without reading BUSY");
}

LS_CASE(a_busy_line_stuck_high_is_reported_not_waited_on_forever)
{

    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());

    s_busy_for = 1000000;            /* never falls */
    uint8_t st = 0;
    esp_err_t err = ls_lora_status(&st);
    LS_CHECK_MSG(err != ESP_OK, "a stuck BUSY was reported as success");
    s_busy_for = 0;
}

LS_CASE(get_status_returns_the_byte_the_part_sent)
{
    bring_up(0x5A, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());

    uint8_t st = 0;
    LS_EQ_INT(ESP_OK, ls_lora_status(&st));
    LS_EQ_INT(0x5A, st);
}

LS_CASE(a_part_that_drives_nothing_is_reported_as_absent)
{
    /* A floating MISO reads as all ones or all zeros depending on the pull.
       Reporting a status of zero as though it were real is how an absent
       radio looks configured. */
    bring_up(0x00, 0, 0);
    LS_CHECK_MSG(ls_lora_start() != ESP_OK,
                 "a status of 0x00 was accepted as a working part");

    bring_up(0xFF, 0, 0);
    LS_CHECK_MSG(ls_lora_start() != ESP_OK,
                 "a status of 0xFF was accepted as a working part");
}

LS_CASE(read_register_skips_the_status_byte_the_part_inserts)
{
    /* The second trap. ReadRegister is opcode, address high, address low,
       then one byte the part inserts before the data. Dropping that NOP
       shifts everything by one and the sync word reads as plausible rubbish.

       0x1424 is the value the board actually returns, so a driver reading it
       correctly here is reading it the same way it does on hardware. */
    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());

    uint8_t sync[2] = { 0, 0 };
    LS_EQ_INT(ESP_OK, ls_lora_read_reg(0x0740, sync, sizeof(sync)));
    LS_EQ_INT(0x14, sync[0]);
    LS_EQ_INT(0x24, sync[1]);
}

LS_CASE(read_register_sends_the_address_the_caller_asked_for)
{
    /* Big-endian, high byte first. A byte-swapped address reads a different
       register that also exists and also returns something. */
    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());

    uint8_t buf[2];
    ls_lora_read_reg(0x0740, buf, sizeof(buf));

    size_t len = 0;
    const uint8_t *tx = ls_shim_spi_last_tx(&len);
    LS_CHECK_MSG(len >= 3, "the read was only %d bytes", (int)len);
    LS_EQ_INT(0x1D, tx[0]);
    LS_EQ_INT(0x07, tx[1]);
    LS_EQ_INT(0x40, tx[2]);
}

LS_CASE(a_read_larger_than_the_command_buffer_is_refused)
{
    /* The driver builds its transfer in a fixed buffer. A caller asking for
       more than fits has to be told, not quietly given a short read. */
    bring_up(0x22, 0x14, 0x24);
    LS_EQ_INT(ESP_OK, ls_lora_start());

    uint8_t big[64];
    LS_CHECK_MSG(ls_lora_read_reg(0x0740, big, sizeof(big)) != ESP_OK,
                 "an oversized read was accepted");
}

LS_CASE(nothing_talks_to_the_part_before_it_is_started)
{
    /* The console can ask for status at any time. */
    ls_shim_spi_reset();
    memset(&s_part, 0, sizeof(s_part));
    ls_shim_spi_on_transfer(respond, &s_part);

    /* No start call: a command must not reach the bus. */
    uint8_t buf[2];
    ls_lora_read_reg(0x0740, buf, sizeof(buf));
    LS_EQ_INT(0, (int)s_part.commands);
}

LS_CASE(the_mesh_default_spreading_factor_stays_at_seven)
{
    ls_lora_cfg_t cfg;
    memset(&cfg, 0xAA, sizeof(cfg));
    ls_lora_cfg_default(&cfg);

    LS_CHECK_MSG(cfg.sf == 7,
                 "default SF is %u, not 7 - SF8 cannot hear the stock "
                 "'Canada, USA' MeshCore preset and has been reverted here "
                 "three times; read the note above this case", cfg.sf);

    /* The rest of the preset, pinned with it: on their own each is harmless
       and together they are what makes a node audible. */
    LS_EQ_UINT(910525000u, cfg.freq_hz);
    LS_EQ_UINT(62500u, cfg.bw_hz);
    LS_EQ_UINT(5u, cfg.cr);

    /* MeshCore's own rule, from RadioLibWrappers.h: 32 symbols at or below
       SF8. SF7 is below it, so this must not have moved either. */
    LS_EQ_UINT(32u, cfg.preamble);
}
LS_CASE(sx1262_refuses_the_lr20xx_preamble_detector_and_stream_requests)
{
    bring_up(0x22, 0x14, 0x24);
    ls_fsk_cfg_t cfg = {.freq_hz = 929000000, .bitrate = 1200,
        .deviation_hz = 4500, .bandwidth_hz = 19500, .sync_word = 0x7cd215d8,
        .payload_bytes = 64, .preamble_detect_bits = 16};
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_ERR_NOT_SUPPORTED);
    cfg.preamble_detect_bits = 0;
    cfg.stream = true;
    LS_EQ_INT(ls_lora_fsk_begin(&cfg), ESP_ERR_NOT_SUPPORTED);
    LS_CHECK(!ls_lora_fsk_active());
    uint8_t buf[300]; bool restarted = true;
    LS_EQ_INT(ls_lora_fsk_stream_read(buf, sizeof(buf), &restarted), -1);
    LS_CHECK(!restarted);
}

/* LR backend is linked even when this fake identifies an SX1262. */
bool settings_get_lr_tcxo(void) { return true; }
bool settings_get_lr_dcdc(void) { return false; }
int32_t settings_get_lr_fcorr_ppb(void) { return 0; }
bool settings_set_lr_fcorr_ppb(int32_t ppb) { (void)ppb; return true; }
uint32_t settings_get_lr_spi_hz(void) { return 0; }
bool settings_set_lr_spi_hz(uint32_t hz) { (void)hz; return true; }
/* Where the LoRa radio is wired (ls_lora_port.c): nothing saved unless a test saves it. */
static uint64_t fk_port_a, fk_port_b;
static bool fk_port_have;
bool settings_get_lora_port(uint64_t *a, uint64_t *b)
{
    if (!fk_port_have) return false;
    *a = fk_port_a;
    *b = fk_port_b;
    return true;
}
bool settings_set_lora_port(uint64_t a, uint64_t b) { fk_port_a = a; fk_port_b = b; fk_port_have = true; return true; }
bool settings_set_lr_tcxo(bool value) { (void)value; return true; }
bool settings_set_lr_dcdc(bool value) { (void)value; return true; }
