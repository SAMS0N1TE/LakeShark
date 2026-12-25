/* See test_idf_sdmmc_recover.py. Slot 0 is the card, slot 1 the C6. The model does what the P4 did on
 * 2026-12-24: with a transfer open it takes no command and answers "hardware locked" to each. */
#include "sdmmc_model.h"
#include <stdarg.h>
/* the IDF's header of the driver's inner calls wants the types above */
#include "sdmmc_internal.h"

static int bad;
#define CHECK(x) do { if (!(x)) { bad++; printf("FAILED line %d: %s\n", __LINE__, #x); } } while (0)

sdmmc_dev_t SDMMC;
static struct { struct { sdmmc_dev_t *dev; } hal; QueueHandle_t event_queue; int8_t active_slot_num; size_t size_remaining; } s_host_ctx =
    { .hal.dev = &SDMMC, .event_queue = &SDMMC, .active_slot_num = -1 };

/* ---- time, events, the lock --------------------------------------------- */
static int64_t us;
static int held, logs;
static char last[200];
void said(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last, sizeof(last), f, a); va_end(a); logs++; }
int64_t esp_timer_get_time(void) { return us += 50; }
void vTaskDelay(TickType_t t) { us += (int64_t)t * 1000; }
int usleep(unsigned n) { us += n; return 0; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &held; }
void vSemaphoreDelete(SemaphoreHandle_t s) { (void)s; }
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) { CHECK(!held); held = 1; return 1; }
int xSemaphoreGive(SemaphoreHandle_t s) { CHECK(held); held = 0; return 1; }

static struct { int64_t at; sdmmc_event_t e; } ev[32];
static int ev_n;
static bool irq = true;
static void event(int64_t in_us, uint32_t status, uint32_t dma) { CHECK(ev_n < 32); ev[ev_n].at = us + in_us; ev[ev_n].e = (sdmmc_event_t){ status, dma }; ev_n++; }
int xQueueReceive(QueueHandle_t q, void *to, TickType_t t)
{
    const int64_t end = us + (int64_t)t * 1000;
    int k = -1;
    for (int i = 0; i < ev_n; i++) if (ev[i].at <= end && (k < 0 || ev[i].at < ev[k].at)) k = i;
    if (k < 0) { us = end; return pdFALSE; }
    if (ev[k].at > us) us = ev[k].at;
    memcpy(to, &ev[k].e, sizeof(ev[k].e));
    memmove(&ev[k], &ev[k + 1], (size_t)(--ev_n - k) * sizeof(ev[0]));
    return pdTRUE;
}
void xQueueReset(QueueHandle_t q) { ev_n = 0; }

/* ---- the controller and what hangs on it -------------------------------- */
static bool open_, taken = true, clocked[2] = { true, true }, dma_ready = true;
static int64_t reset_until;
static int now_slot;
static uint32_t arg_;
static struct { int64_t busy_until; bool receiving, dead; } card;
static int64_t stall_us;            /* the next transfer of slot stall_slot ends that much later, < 0 never */
static bool dry;                     /* the controller runs out of data: an error at once, and no end */
static int stall_slot = -1, resets, stops, c6_done, card_done;

void sdmmc_ll_reset_controller(sdmmc_dev_t *hw) { CHECK(held); open_ = false; taken = true; clocked[0] = clocked[1] = false; resets++; reset_until = us + 100; }
void sdmmc_ll_reset_dma(sdmmc_dev_t *hw) { dma_ready = false; }
void sdmmc_ll_reset_fifo(sdmmc_dev_t *hw) { hw->ctrl.fifo_reset = 0; }
bool sdmmc_ll_is_controller_reset_done(sdmmc_dev_t *hw) { return us >= reset_until; }
bool sdmmc_ll_is_dma_reset_done(sdmmc_dev_t *hw) { return true; }
bool sdmmc_ll_is_fifo_reset_done(sdmmc_dev_t *hw) { return true; }
void sdmmc_ll_stop_dma(sdmmc_dev_t *hw) { }
void sdmmc_ll_init_dma(sdmmc_dev_t *hw) { dma_ready = true; }
void sdmmc_ll_clear_interrupt(sdmmc_dev_t *hw, uint32_t mask) { }
void sdmmc_ll_clear_idsts_interrupt(sdmmc_dev_t *hw, uint32_t mask) { }
void sdmmc_ll_enable_global_interrupt(sdmmc_dev_t *hw, bool on) { irq = on; }
bool sdmmc_ll_is_card_detected(sdmmc_dev_t *hw, int slot) { return true; }
bool sdmmc_ll_is_card_write_protected(sdmmc_dev_t *hw, int slot) { return false; }
bool sdmmc_ll_is_command_taken(sdmmc_dev_t *hw) { return taken; }
void sdmmc_ll_set_command_arg(sdmmc_dev_t *hw, uint32_t arg) { arg_ = arg; }
static void answer(uint32_t r) { SDMMC.resp[0] = r; event(20, SDMMC_INTMASK_CMD_DONE, 0); }
static void silence(void) { event(100, SDMMC_INTMASK_RTO | SDMMC_INTMASK_CMD_DONE, 0); }
void sdmmc_ll_set_command(sdmmc_dev_t *hw, sdmmc_hw_cmd_t c)
{
    if (open_) { taken = false; event(0, SDMMC_INTMASK_HLE, 0); return; }
    const int slot = now_slot = (int)c.card_num;
    if (c.update_clk_reg) {
        if (c.wait_complete && !slot && us < card.busy_until) { taken = false; return; }     /* waits for the card's data line */
        clocked[slot] = true; return;
    }
    if (!clocked[slot] || (!slot && card.dead)) { silence(); return; }
    if (!slot && c.cmd_index == MMC_STOP_TRANSMISSION) { CHECK(c.stop_abort_cmd); stops++; card.receiving = false; answer(0); return; }
    if (!slot && card.receiving) { silence(); return; }                 /* it waits for data: every other command is illegal */
    if (!slot && c.cmd_index == MMC_SEND_STATUS) { answer(us < card.busy_until ? 7u << 9 : 4u << 9 | 1u << 8); return; }
    CHECK(c.data_expected);
    CHECK(dma_ready);
    answer(0);
    if (stall_slot == slot) {
        stall_slot = -1;
        if (!slot) { card.receiving = true; card.busy_until = stall_us < 0 ? INT64_MAX : us + stall_us; }
        if (dry) { dry = false; card.busy_until = 0; open_ = true; event(100000, SDMMC_INTMASK_HTO, 0); return; }
        if (stall_us < 0 || stall_us > 4900000) { open_ = true; if (stall_us > 0) event(stall_us, SDMMC_INTMASK_DATA_OVER, SDMMC_IDMAC_INTMASK_TI); return; }
        card.receiving = false;
        event(stall_us, SDMMC_INTMASK_DATA_OVER, SDMMC_IDMAC_INTMASK_TI);
    } else event(500, SDMMC_INTMASK_DATA_OVER, SDMMC_IDMAC_INTMASK_TI);
    if (slot) c6_done++; else card_done++;
}

/* ---- what the taken functions call -------------------------------------- */
static int sync_err;
esp_err_t esp_cache_msync(void *p, size_t n, int f) { return f == ESP_CACHE_MSYNC_FLAG_DIR_M2C ? sync_err : ESP_OK; }
esp_err_t sdmmc_host_check_buffer_alignment(int slot, const void *p, size_t n) { return 1; }
bool sdmmc_host_card_busy(void) { return !now_slot && us < card.busy_until; }
void sdmmc_host_dma_stop(void) { }
void sdmmc_host_dma_prepare(void *p, size_t n, size_t b) { CHECK(irq); }
void sdmmc_host_dma_resume(void) { }
void sdmmc_host_enable_clk_cmd11(int slot, bool on) { }
void sdmmc_host_set_cclk_always_on(int slot, bool on) { }
static bool sdmmc_host_slot_initialized(int slot) { return true; }
static void sdmmc_host_change_to_slot(int slot) { }
#include "host_part.h"
#include "sdmmc_transaction.c"
#include "../../components/lakeshark/board/ls_sd_again.h"

/* ---- the steps ---------------------------------------------------------- */
static uint8_t buf[4096];
static int data(int slot, uint32_t op, uint32_t ms)
{
    sdmmc_command_t c = { .opcode = op, .data = buf, .datalen = 4096, .buflen = 4096, .blklen = 512, .timeout_ms = ms,
                          .flags = SCF_RSP_PRESENT | SCF_RSP_CRC | (op == MMC_READ_BLOCK_MULTIPLE ? SCF_CMD_READ : 0) };
    const int e = sdmmc_host_do_transaction(slot, &c);
    CHECK(!held);
    return e ? e : c.error;
}
static int status(uint32_t *r)
{
    sdmmc_command_t c = { .opcode = MMC_SEND_STATUS, .timeout_ms = 1000, .flags = SCF_RSP_PRESENT | SCF_RSP_CRC };
    const int e = sdmmc_host_do_transaction(0, &c);
    *r = c.response[0];
    return e ? e : c.error;
}
static void fresh(void)
{
    ev_n = 0; open_ = false; taken = true; clocked[0] = clocked[1] = dma_ready = irq = true; stall_slot = -1; sync_err = 0; dry = false; memset(&s_sd_errors, 0, sizeof(s_sd_errors));
    memset(&card, 0, sizeof(card)); s_host_ctx.active_slot_num = -1; resets = stops = c6_done = card_done = 0;
}
#define CARD(op) data(0, op, 5000)
#define C6() data(1, SD_IO_RW_EXTENDED, 1000)

int main(void)
{
    uint32_t r;
    CHECK(sdmmc_host_transaction_handler_init() == ESP_OK);
    fresh();
    CHECK(!CARD(MMC_WRITE_BLOCK_MULTIPLE) && !C6() && !status(&r) && (r & 1u << 8) && !resets);

    /* the card tidies up for three seconds: slow, and nothing else */
    fresh(); stall_slot = 0; stall_us = 3000000;
    CHECK(!CARD(MMC_WRITE_BLOCK_MULTIPLE) && !C6() && !resets);

#if !PATCHED
    /* as the IDF has it: the write that never ended counts as done, and the C6 is gone with the card */
    fresh(); stall_slot = 0; stall_us = 8000000;
    CHECK(CARD(MMC_WRITE_BLOCK_MULTIPLE) == ESP_OK);
    CHECK(C6() == ESP_ERR_TIMEOUT && C6() == ESP_ERR_TIMEOUT && status(&r) == ESP_ERR_TIMEOUT);
    printf("without the patch: the lost write says OK, then neither slot answers\n");
#else
    /* longer than the driver waits: that write fails, the C6 goes on at once, the card when it is ready */
    for (int read = 0; read < 2; read++) {
        fresh(); stall_slot = 0; stall_us = 8000000;
        const int64_t t = us;
        CHECK(CARD(read ? MMC_READ_BLOCK_MULTIPLE : MMC_WRITE_BLOCK_MULTIPLE) == ESP_ERR_TIMEOUT);
        CHECK(us - t < 5300000 && resets == 1 && stops == 1);
        CHECK(!C6() && c6_done == 1);
        CHECK(!status(&r) && !(r & 1u << 8));
        vTaskDelay(3000);
        CHECK(!status(&r) && (r & 1u << 8) && !CARD(MMC_WRITE_BLOCK_MULTIPLE) && card_done == 1 && !C6() && resets == 1);
    }
    CHECK(strstr(last, "slot 0 command 18 (4096 bytes) did not end: controller reset, card busy"));

    /* and through our card layer it is only slow: asked until it is ready, then the same sectors again */
    fresh(); stall_slot = 0; stall_us = 8000000;
    sdmmc_command_t w = { .opcode = MMC_WRITE_BLOCK_MULTIPLE, .data = buf, .datalen = 4096, .buflen = 4096, .blklen = 512, .timeout_ms = 5000,
                          .flags = SCF_RSP_PRESENT | SCF_RSP_CRC };
    CHECK(!ls_sd_again(0, &w, 1, sdmmc_host_do_transaction) && !w.error && card_done == 1 && resets == 1 && !C6());
    CHECK(strstr(last, "sent again"));
    /* gone: asked once. Never ready: given up in time. Not mounted: not asked */
    fresh(); stall_slot = 0; stall_us = -1;
    const int64_t t0 = us;
    CHECK(ls_sd_again(0, &w, 1, sdmmc_host_do_transaction) == ESP_ERR_TIMEOUT && us - t0 < 14500000 && !C6());
    CHECK(strstr(last, "not ready after 8 s"));
    fresh(); stall_slot = 0; stall_us = 8000000;
    CHECK(ls_sd_again(0, &w, 0, sdmmc_host_do_transaction) == ESP_ERR_TIMEOUT && !card_done);

    /* what the board did: a write runs dry in the middle. Under half a second, then the same again */
    fresh(); stall_slot = 0; dry = true;
    const int64_t t1 = us;
    CHECK(!ls_sd_again(0, &w, 1, sdmmc_host_do_transaction) && !w.error && us - t1 < 700000 && card_done == 1 && resets == 1 && !C6());
    CHECK(s_sd_errors.failed == 1 && s_sd_errors.healed == 1 && s_sd_errors.last_op == 25 && s_sd_errors.last_err == ESP_FAIL);
    /* a buffer the driver refuses is refused once */
    w.datalen = 4094; w.blklen = 2; CHECK(ls_sd_again(0, &w, 1, sdmmc_host_do_transaction) == ESP_ERR_INVALID_SIZE && s_sd_errors.failed == 1); w.datalen = 4096; w.blklen = 512;

    /* a card that never comes back: the C6 is not touched by it, however often somebody tries */
    fresh(); stall_slot = 0; stall_us = -1;
    CHECK(CARD(MMC_WRITE_BLOCK_MULTIPLE) == ESP_ERR_TIMEOUT);
    card.dead = true;
    for (int i = 0; i < 5; i++) CHECK(CARD(MMC_WRITE_BLOCK_MULTIPLE) == ESP_ERR_TIMEOUT && status(&r) == ESP_ERR_TIMEOUT && !C6());
    CHECK(c6_done == 5);

    /* the other way round: the C6 hangs, the card goes on, and gets no stop it did not need */
    fresh(); stall_slot = 1; stall_us = -1;
    CHECK(C6() == ESP_ERR_TIMEOUT && resets == 1 && !stops && !CARD(MMC_WRITE_BLOCK_MULTIPLE) && !C6());

    /* a controller found locked, with no transfer of ours to blame */
    fresh(); open_ = true;
    CHECK(C6() == ESP_ERR_TIMEOUT && !C6() && !CARD(MMC_READ_BLOCK_MULTIPLE));

    /* the first error stays, the cache's own is not lost */
    fresh(); stall_slot = 0; stall_us = -1; sync_err = ESP_ERR_INVALID_ARG;
    CHECK(CARD(MMC_WRITE_BLOCK_MULTIPLE) == ESP_ERR_TIMEOUT);
    fresh(); sync_err = ESP_ERR_INVALID_ARG;
    CHECK(CARD(MMC_WRITE_BLOCK_MULTIPLE) == ESP_ERR_INVALID_ARG);
    printf("with the patch: write, read, dead card, hung C6, locked controller, cache error\n");
#endif
    return bad != 0;
}
