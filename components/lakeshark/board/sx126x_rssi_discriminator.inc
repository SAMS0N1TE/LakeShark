/* SX1262 instantaneous RSSI on the offset channel filter. */
#include "ls_sx_slope_math.h"
#include "esp_attr.h"
#include "esp_cpu.h"

/* This T-Display image uses SYSTIMER for the RTOS tick. The LRB build can
   allocate both timer groups through GPTimer, so it uses native SPI here. */
#if CONFIG_FREERTOS_SYSTICK_USES_SYSTIMER && CONFIG_GPIO_CTRL_FUNC_IN_IRAM && !CONFIG_LS_LRB
#include "esp_intr_alloc.h"
#include "esp_private/periph_ctrl.h"
#include "hal/timer_ll.h"
#include "soc/interrupts.h"
#include "soc/soc_caps.h"
#include "soc/gpio_reg.h"
#define SX_SLOPE_ISR 1
#else
#define SX_SLOPE_ISR 0
#endif

typedef struct {
    ls_lora_cfg_t saved;
    sx_slope_math_t math;
    uint32_t hz;
    int bw, offset;
    int64_t settle_until, next_sample;
    bool saved_valid, saved_rx, gap;
} sx_slope_session_t;

static sx_slope_session_t s_slope;
enum { SX_VOICE_BW = 14600, SX_VOICE_OFFSET = 7850 };
static int s_slope_bw, s_slope_offset;
static portMUX_TYPE s_slope_filter_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_slope_active, s_slope_running, s_slope_closing, s_slope_filter_changed;

enum { SX_SLOPE_NATIVE_PAIRS = 64, SX_SLOPE_MAX_RUN_US = 125000 };
enum { SX_SLOPE_WATCH_MS = 20, SX_SLOPE_STALL_WATCHES = 3, SX_SLOPE_SHARED_US = 250000 };
enum { SX_SLOPE_STALL_US = 150000, SX_SLOPE_REPORT_US = 5000000, SX_SLOPE_RESTART_MAX = 3 };
enum { SX_SLOPE_FAST_RETRY_MAX = 3 };
typedef struct {
    unsigned sampled, gaps, lock, busy, spi, status, full, restarts;
    unsigned fast_faults, fast_retry_run, normal_samples, missed, corrected, max_late, early;
    unsigned launch_faults, collect_faults, deferred, latch_faults, watch_faults;
    int64_t started_us;
    uint8_t last_status;
    bool reported;
} sx_slope_stats_t;
static sx_slope_slot_t s_slope_ring[SX_SLOPE_RING_PAIRS];
static unsigned s_slope_read, s_slope_write;
static void sx_slope_worker(void *unused);
static void sx_slope_report(const sx_slope_stats_t *live, const char *event);

static esp_err_t sx_slope_program(int bw, int offset)
{
    const int64_t tune = (int64_t)s_slope.hz + offset;
    if (tune < 150000000 || tune > 960000000) return ESP_ERR_INVALID_ARG;
    const uint8_t standby = STANDBY_RC, gfsk = 0;
    const uint8_t modulation[] = { OP_SET_MOD_PARAMS, 0x03, 0x41, 0x55, 0,
                                   fsk_bw_code((uint32_t)(bw<0?-bw:bw)), 0, 0x09, 0xD5 };
    const uint8_t packet[] = { OP_SET_PKT_PARAMS, 0, 32, 0, 32, 0, 0, 16, 1, 0 };
    const uint8_t rx[] = { 0xff, 0xff, 0xff };
    esp_err_t err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    if (err == ESP_OK) err = cmd(OP_SET_PKT_TYPE, &gfsk, 1, NULL, 0);
    if (err == ESP_OK) err = scan_tune((uint32_t)tune);
    if (err == ESP_OK) err = xfer(modulation, NULL, sizeof(modulation));
    if (err == ESP_OK) err = xfer(packet, NULL, sizeof(packet));
    if (err == ESP_OK) err = clear_irq(0xffff);
    if (err == ESP_OK) err = cmd(OP_SET_RX, rx, sizeof(rx), NULL, 0);
    if (err == ESP_OK) {
        s_slope.bw = bw;
        s_slope.offset = offset;
        s_slope.math = (sx_slope_math_t){0};
        s_slope.settle_until = esp_timer_get_time() + 6000;
        s_slope.next_sample = 0;
        s_slope.gap = true;
    }
    return err;
}

static void sx_slope_close_locked(void)
{
    if (!ls_sx_voice_active()) return;
    __atomic_store_n(&s_slope_active, false, __ATOMIC_RELEASE);
    const uint8_t standby = STANDBY_RC;
    if (cmd(OP_SET_STANDBY, &standby, 1, NULL, 0) != ESP_OK)
        (void)ls_lora_hw_reset();
    s_probe_active = false;
    if (s_slope.saved_valid && configure_lora(&s_slope.saved) == ESP_OK && s_slope.saved_rx)
        (void)sx_receive();
}

esp_err_t ls_sx_voice_open(uint32_t hz)
{
    if (hz < 150000000u || hz > 960000000u) return ESP_ERR_INVALID_ARG;
    if (!ls_lora_hw_try_lock()) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (!ls_lora_present()) err = ls_lora_start();
    if (err == ESP_OK && ls_lora_chip() != LS_LORA_CHIP_SX126X)
        err = ESP_ERR_NOT_SUPPORTED;
    if (err == ESP_OK && (s_fsk_active || s_scanning || s_tx_busy || s_probe_active || s_cw_active ||
                          __atomic_load_n(&s_slope_running, __ATOMIC_ACQUIRE)))
        err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        s_slope = (sx_slope_session_t){
            .hz = hz, .saved = s_cfg, .saved_valid = s_cfg_valid, .saved_rx = s_rx_mode || s_rearm,
        };
        ls_lora_cfg_t setup;
        ls_lora_cfg_default(&setup);
        setup.freq_hz = hz;
        const uint16_t mhz = (uint16_t)(hz / 4000000u * 4u);
        setup.cal_min_mhz = mhz - 4;
        setup.cal_max_mhz = mhz + 8;
        err = configure_lora(&setup);
        s_cfg_valid = s_rx_mode = s_rearm = false;
        s_probe_active = true;
        __atomic_store_n(&s_slope_active, true, __ATOMIC_RELEASE);
        (void)ls_sx_request_filter(0, 0);
        if (err == ESP_OK) err = sx_slope_program(SX_VOICE_BW, SX_VOICE_OFFSET);
        if (err == ESP_OK) {
            __atomic_store_n(&s_slope_read, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&s_slope_write, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&s_slope_closing, false, __ATOMIC_RELAXED);
            __atomic_store_n(&s_slope_running, true, __ATOMIC_RELEASE);
            const BaseType_t core = SX_SLOPE_ISR ? 1 : 1 - xPortGetCoreID();
            const UBaseType_t priority = tskIDLE_PRIORITY + (SX_SLOPE_ISR ? 9 : 1);
            if (xTaskCreatePinnedToCore(sx_slope_worker, "sx_rssi", 3072, NULL,
                                        priority, NULL, core) != pdPASS) {
                __atomic_store_n(&s_slope_running, false, __ATOMIC_RELEASE);
                err = ESP_ERR_NO_MEM;
            }
        }
        if (err != ESP_OK) sx_slope_close_locked();
    }
    ls_lora_hw_unlock();
    return err;
}

void ls_sx_voice_close(void)
{
    if (!ls_sx_voice_active()) return;
    __atomic_store_n(&s_slope_closing, true, __ATOMIC_RELEASE);
    if (!ls_lora_hw_lock_wait()) return;
    sx_slope_close_locked();
    ls_lora_hw_unlock();
    for (unsigned wait = 0; wait < 10 && __atomic_load_n(&s_slope_running, __ATOMIC_ACQUIRE); wait++)
        vTaskDelay(1);
}

bool ls_sx_voice_active(void)
{
    return __atomic_load_n(&s_slope_active, __ATOMIC_ACQUIRE);
}

bool ls_sx_request_filter(int bw, int offset)
{
    if (bw == 0 && offset == 0) {
        bw = SX_VOICE_BW;
        offset = SX_VOICE_OFFSET;
    }
    /* The experimental card explicitly requests packed sign I/Q.
       Never switch the pin mux on a different socket or legacy request. */
    bool iq=false;
#if SX_SLOPE_ISR && CONFIG_LS_TDP4_UNIVERSAL
    iq = bw == -29300 && !ls_lora_port_is_header() && offset >= -11000 && offset <= -3000;
#endif
    if (!iq && (bw <= 0 || !fsk_bw_code((uint32_t)bw) || !offset || offset < -bw || offset > bw))
        return false;
    portENTER_CRITICAL(&s_slope_filter_lock);
    if (s_slope_bw != bw || s_slope_offset != offset) {
        s_slope_bw = bw;
        s_slope_offset = offset;
        __atomic_store_n(&s_slope_filter_changed, true, __ATOMIC_RELAXED);
    }
    portEXIT_CRITICAL(&s_slope_filter_lock);
    return true;
}

/* Both capture paths use this producer. The ISR owns the fast burst on the
   same core as its task, and is disabled before the task touches the bus. */
static bool IRAM_ATTR sx_slope_room(sx_slope_stats_t *stats, unsigned write)
{
    if (write - __atomic_load_n(&s_slope_read, __ATOMIC_ACQUIRE) != SX_SLOPE_RING_PAIRS)
        return true;
    stats->full++;
    return false;
}

static bool IRAM_ATTR sx_slope_valid(sx_slope_stats_t *stats, esp_err_t err, uint8_t status)
{
    if (err != ESP_OK) {
        stats->spi++;
        return false;
    }
    stats->last_status = status;
    const unsigned command = (status >> 1) & 7;
    if (((status >> 4) & 7) == 5 && command != 7 && (command < 3 || command > 5))
        return true;
    stats->status++;
    return false;
}

static bool IRAM_ATTR sx_slope_p25(void)
{
    return s_slope.bw == SX_SLOPE_P25_BW && s_slope.offset == SX_SLOPE_P25_OFFSET;
}

static void IRAM_ATTR sx_slope_store(sx_slope_stats_t *stats, unsigned write, uint8_t raw)
{
    if (s_slope.gap) s_slope.math = (sx_slope_math_t){0};
    int16_t *slot = s_slope_ring[write % SX_SLOPE_RING_PAIRS].pair;
    sx_slope_pair(&s_slope.math, raw, s_slope.offset, sx_slope_p25(), slot);
    if (s_slope.gap) {
        slot[1] += SX_SLOPE_GAP_TAG;
        stats->gaps++;
    }
    s_slope.gap = false;
    __atomic_store_n(&s_slope_write, write + 1, __ATOMIC_RELEASE);
    stats->sampled++;
}

#if SX_SLOPE_ISR
static void IRAM_ATTR sx_slope_insert_midpoint(unsigned write, uint8_t a, uint8_t b)
{
    const unsigned sum = (unsigned)a + b;
    const uint8_t raw = (uint8_t)((sum + 1) / 2);
    int16_t *slot = s_slope_ring[write % SX_SLOPE_RING_PAIRS].pair;
    const bool p25 = sx_slope_p25();
    sx_slope_pair(&s_slope.math, raw, s_slope.offset, p25, slot);
    if (p25) slot[0] = (int16_t)(sum * 50u);
}

static struct {
    intr_handle_t timer;
    sx_slope_stats_t *stats;
    TaskHandle_t waiter;
    uint64_t compare, last_slot, last_launch, pending_slot;
    uint32_t pending_started;
    uint8_t last_raw;
    uint8_t saved_mux, iq_bits, iq_count, iq_last, slow_run;
    bool iq;
    bool started, enabled, complete, fault, missed, pending, rechecked, yield_bus;
} s_slope_irq;

enum { SX_TIMER_GROUP = 1, SX_TIMER_INDEX = 1, SX_TIMER_LATCH_US = 32 };
_Static_assert(SX_TIMER_GROUP < SOC_TIMER_GROUPS && SX_TIMER_INDEX < SOC_TIMER_GROUP_TIMERS_PER_GROUP,
               "T-Display slope timer is unavailable");
#define SX_TIMER_HW TIMER_LL_GET_HW(SX_TIMER_GROUP)
#define SX_TIMER_EVENT TIMER_LL_EVENT_ALARM(SX_TIMER_INDEX)

static void IRAM_ATTR sx_slope_irq_done(bool complete, bool fault)
{
    s_slope_irq.complete = complete;
    s_slope_irq.fault = fault;
    __atomic_store_n(&s_slope_irq.enabled, false, __ATOMIC_RELEASE);
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(s_slope_irq.waiter, &wake);
    if (wake) portYIELD_FROM_ISR();
}

static void IRAM_ATTR sx_slope_collect(sx_slope_stats_t *stats, uint8_t raw)
{
    stats->fast_retry_run = 0;
    unsigned write = __atomic_load_n(&s_slope_write, __ATOMIC_RELAXED);
    const unsigned missing = sx_slope_missing_slots(s_slope_irq.last_slot, s_slope_irq.pending_slot);
    stats->missed += missing;
    if (s_slope_irq.missed) {
        s_slope.gap = true;
        s_slope_irq.missed = false;
    }
    const unsigned read = __atomic_load_n(&s_slope_read, __ATOMIC_ACQUIRE);
    if (sx_slope_correctable(missing, s_slope.gap, SX_SLOPE_RING_PAIRS - (write - read))) {
        sx_slope_insert_midpoint(write++, s_slope_irq.last_raw, raw);
        stats->corrected++;
    } else if (missing) {
        s_slope.gap = true;
    }
    sx_slope_store(stats, write, raw);
    s_slope_irq.last_slot = s_slope_irq.pending_slot;
    s_slope_irq.last_raw = raw;
}

/* SX1262 FSK sign I/Q, as reported by jeffersonpimenta/sx1262-re.
 * MISO is I on the high half of BUSY and Q on the low half. Vote on
 * short simultaneous GPIO snapshots, never spin waiting for an edge. */
static unsigned IRAM_ATTR sx_iq_read(void)
{
    int i=0,q=0;
    const uint32_t began=esp_cpu_get_cycle_count();
    for (unsigned n=0;n<12;n++) {
        if(esp_cpu_get_cycle_count()-began>3u*CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ) break;
        unsigned pins=*(volatile uint32_t *)GPIO_IN_REG;
        int sign=(pins & (1u<<LS_BOARD_SPI_MISO_GPIO)) ? 1 : -1;
        if (pins & (1u<<LS_BOARD_LORA_BUSY_GPIO)) i+=sign;
        else q+=sign;
    }
    return (i>0) | ((q>0)<<1);
}

static void IRAM_ATTR sx_iq_pack(sx_slope_stats_t *stats, unsigned sample)
{
    s_slope_irq.iq_bits=(s_slope_irq.iq_bits>>2) | (sample<<6);
    if (++s_slope_irq.iq_count<4) return;
    s_slope_irq.iq_count=0;
    unsigned w=__atomic_load_n(&s_slope_write,__ATOMIC_RELAXED);
    if (!sx_slope_room(stats,w)) {s_slope.gap=true;return;}
    int16_t *pair=s_slope_ring[w%SX_SLOPE_RING_PAIRS].pair;
    pair[0]=s_slope_irq.iq_bits;
    pair[1]=-2; /* unique tag, no power reading in sign mode */
    if (s_slope.gap) {pair[1]+=SX_SLOPE_GAP_TAG;stats->gaps++;s_slope.gap=false;}
    __atomic_store_n(&s_slope_write,w+1,__ATOMIC_RELEASE);
    stats->sampled++;
}

static void IRAM_ATTR sx_slope_tick(void *unused)
{
    (void)unused;
    timer_ll_clear_intr_status(SX_TIMER_HW, SX_TIMER_EVENT);
    SX_TIMER_HW->hw_timer[SX_TIMER_INDEX].update.tx_update = 1;
    const uint32_t start = esp_cpu_get_cycle_count();
    while (SX_TIMER_HW->hw_timer[SX_TIMER_INDEX].update.tx_update) {
        const uint32_t waited = esp_cpu_get_cycle_count() - start;
        /* A higher-level IRQ can delay the cycle check after the peripheral
           has already completed. Check the latch again at the deadline. */
        if (waited >= SX_TIMER_LATCH_US * CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ &&
            SX_TIMER_HW->hw_timer[SX_TIMER_INDEX].update.tx_update) {
            if (__atomic_load_n(&s_slope_irq.enabled, __ATOMIC_ACQUIRE)) {
                s_slope_irq.stats->latch_faults++;
                sx_slope_irq_done(false, true);
            }
            return;
        }
    }
    const uint64_t timer_us = timer_ll_get_counter_value(SX_TIMER_HW, SX_TIMER_INDEX);
    const uint32_t timer_cycles = esp_cpu_get_cycle_count();
    const uint64_t scheduled = s_slope_irq.compare;
    s_slope_irq.compare = s_slope_irq.iq ? ((timer_us+21u)&~(uint64_t)15) :
                         sx_slope_next_compare(timer_us);
    timer_ll_set_alarm_value(SX_TIMER_HW, SX_TIMER_INDEX, s_slope_irq.compare);
    timer_ll_enable_alarm(SX_TIMER_HW, SX_TIMER_INDEX, true);
    if (!__atomic_load_n(&s_slope_irq.enabled, __ATOMIC_ACQUIRE)) {
        s_slope_irq.missed = true;
        return;
    }
    sx_slope_stats_t *stats = s_slope_irq.stats;
    if (s_slope_irq.iq) {
        if (__atomic_load_n(&s_slope_closing,__ATOMIC_RELAXED) ||
            __atomic_load_n(&s_slope_filter_changed,__ATOMIC_RELAXED) ||
            __atomic_load_n(&s_slope_irq.yield_bus,__ATOMIC_RELAXED)) {
            sx_slope_irq_done(true,false);
            return;
        }
        const unsigned sample=sx_iq_read();
        uint64_t slot=(timer_us+8)>>4;
        if(slot<=s_slope_irq.last_slot) return;
        unsigned lost=sx_slope_missing_slots(s_slope_irq.last_slot,slot);
        stats->missed+=lost;
        /* A short stall can damage a symbol but should not shift the
         * remainder of the call. Bound the work to eight output words. */
        if(lost>32) {s_slope.gap=true;s_slope_irq.iq_count=0;}
        else for(unsigned k=0;k<lost;k++) sx_iq_pack(stats,s_slope_irq.iq_last);
        s_slope_irq.iq_last=sample;
        s_slope_irq.last_slot=slot;
        sx_iq_pack(stats,sample);
        /* Never reenter continuously if peripheral reads stall or the
         * timer takes too long. Let the scheduler service the watchdog. */
        if(esp_cpu_get_cycle_count()-start>=10u*CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ) {
            stats->early++;
            if(++s_slope_irq.slow_run>=4) {
                timer_ll_enable_alarm(SX_TIMER_HW,SX_TIMER_INDEX,false);
                sx_slope_irq_done(false,true);
            }
        } else s_slope_irq.slow_run=0;
        if(s_slope_irq.slow_run==0) stats->fast_retry_run=0;
        return;
    }
    if (s_slope_irq.pending) {
        const uint32_t age = esp_cpu_get_cycle_count() - s_slope_irq.pending_started;
        if (sx_slope_collect_early(age, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ)) {
            stats->early++;
            return;
        }
        uint8_t status = 0, raw = 0;
        if (!ls_lora_hw_slope_result(&status, &raw)) {
            if (sx_slope_collect_retry(age, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, s_slope_irq.rechecked)) {
                s_slope_irq.rechecked = true;
                stats->deferred++;
                return;
            }
            stats->spi++;
            stats->collect_faults++;
            sx_slope_irq_done(false, true);
            return;
        }
        s_slope_irq.pending = false;
        if (!sx_slope_valid(stats, ESP_OK, status)) {
            sx_slope_irq_done(false, true);
            return;
        }
        sx_slope_collect(stats, raw);
    }
    if (__atomic_load_n(&s_slope_closing, __ATOMIC_RELAXED) ||
        __atomic_load_n(&s_slope_filter_changed, __ATOMIC_RELAXED) ||
        __atomic_load_n(&s_slope_irq.yield_bus, __ATOMIC_RELAXED)) {
        sx_slope_irq_done(true, false);
        return;
    }
    const unsigned write = __atomic_load_n(&s_slope_write, __ATOMIC_RELAXED);
    if (!sx_slope_room(stats, write)) {
        sx_slope_irq_done(false, false);
        return;
    }
    if (timer_us > scheduled && timer_us - scheduled > stats->max_late)
        stats->max_late = (unsigned)(timer_us - scheduled);
    const uint64_t slot = sx_slope_sample_slot(timer_us);
    if (slot <= s_slope_irq.last_slot ||
        !sx_slope_tick_usable((int64_t)timer_us, (int64_t)s_slope_irq.last_launch)) {
        stats->early++;
        return;
    }
    if (ls_lora_hw_busy_level()) {
        stats->busy++;
        /* A single BUSY sample is recoverable at the next timer tick.
         * Never start SPI while BUSY. For a longer stall yield the bus
         * and mark a discontinuity as before. */
        if (sx_slope_busy_retry(s_slope_irq.last_slot, slot, s_slope.gap)) return;
        sx_slope_irq_done(false, false);
        return;
    }
    uint32_t launched_at;
    if (!ls_lora_hw_slope_launch(&launched_at)) {
        stats->spi++;
        stats->launch_faults++;
        sx_slope_irq_done(false, true);
        return;
    }
    const uint64_t launch_us = timer_us + (launched_at - timer_cycles) / CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    s_slope_irq.pending_slot = sx_slope_sample_slot(launch_us);
    s_slope_irq.pending_started = launched_at;
    s_slope_irq.last_launch = launch_us;
    s_slope_irq.rechecked = false;
    s_slope_irq.pending = true;
}

static void sx_slope_drop_timer(void)
{
    PERIPH_RCC_RELEASE_ATOMIC(PERIPH_TIMG1_MODULE, refs) {
        if (refs == 0) {
            timer_ll_enable_bus_clock(SX_TIMER_GROUP, false);
        }
    }
    (void)esp_intr_free(s_slope_irq.timer);
    s_slope_irq.timer = NULL;
}

static bool sx_slope_reserve_timer(void)
{
    /* Claim the non-shared source before touching its registers. Do not
       reset the group: its other registers include the interrupt watchdog. */
    if (esp_intr_alloc(ETS_TG1_T1_INTR_SOURCE,
                       ESP_INTR_FLAG_LEVEL3 | ESP_INTR_FLAG_IRAM | ESP_INTR_FLAG_INTRDISABLED,
                       sx_slope_tick, NULL, &s_slope_irq.timer) != ESP_OK)
        return false;
    PERIPH_RCC_ACQUIRE_ATOMIC(PERIPH_TIMG1_MODULE, refs) {
        if (refs == 0) {
            timer_ll_enable_bus_clock(SX_TIMER_GROUP, true);
        }
    }
    if (SX_TIMER_HW->hw_timer[SX_TIMER_INDEX].config.tx_en ||
        (SX_TIMER_HW->int_ena_timers.val & SX_TIMER_EVENT)) {
        sx_slope_drop_timer();
        return false;
    }
    PERIPH_RCC_ATOMIC() {
        timer_ll_set_clock_source(SX_TIMER_GROUP, SX_TIMER_INDEX, GPTIMER_CLK_SRC_XTAL);
        timer_ll_enable_clock(SX_TIMER_GROUP, SX_TIMER_INDEX, true);
    }
    timer_ll_set_clock_prescale(SX_TIMER_HW, SX_TIMER_INDEX, CONFIG_XTAL_FREQ);
    timer_ll_set_count_direction(SX_TIMER_HW, SX_TIMER_INDEX, GPTIMER_COUNT_UP);
    timer_ll_enable_auto_reload(SX_TIMER_HW, SX_TIMER_INDEX, false);
    return true;
}

static void sx_slope_pause_irq(void)
{
    if (!s_slope_irq.started) return;
    /* The core which allocated the IRQ also owns the radio bus. */
    (void)esp_intr_disable(s_slope_irq.timer);
    timer_ll_enable_counter(SX_TIMER_HW, SX_TIMER_INDEX, false);
    timer_ll_enable_alarm(SX_TIMER_HW, SX_TIMER_INDEX, false);
    timer_ll_enable_intr(SX_TIMER_HW, SX_TIMER_EVENT, false);
    timer_ll_clear_intr_status(SX_TIMER_HW, SX_TIMER_EVENT);
    s_slope_irq.started = false;
}

static bool sx_slope_start_irq(void)
{
    if (esp_intr_enable(s_slope_irq.timer) != ESP_OK) return false;
    s_slope_irq.compare = s_slope_irq.iq ? 16 : SX_SLOPE_TICK_US;
    s_slope_irq.last_slot = 0;
    s_slope_irq.last_launch = 0;
    timer_ll_set_reload_value(SX_TIMER_HW, SX_TIMER_INDEX, 0);
    timer_ll_trigger_soft_reload(SX_TIMER_HW, SX_TIMER_INDEX);
    timer_ll_set_alarm_value(SX_TIMER_HW, SX_TIMER_INDEX, s_slope_irq.compare);
    timer_ll_clear_intr_status(SX_TIMER_HW, SX_TIMER_EVENT);
    timer_ll_enable_intr(SX_TIMER_HW, SX_TIMER_EVENT, true);
    timer_ll_enable_alarm(SX_TIMER_HW, SX_TIMER_INDEX, true);
    timer_ll_enable_counter(SX_TIMER_HW, SX_TIMER_INDEX, true);
    return true;
}

static void sx_slope_free_timer(void)
{
    if (!s_slope_irq.timer) return;
    sx_slope_pause_irq();
    PERIPH_RCC_ATOMIC() {
        timer_ll_enable_clock(SX_TIMER_GROUP, SX_TIMER_INDEX, false);
    }
    sx_slope_drop_timer();
}

/* BUSY becomes a clock and SPI reads are unavailable until the raw
 * restore write. Keep the bus exclusively leased until readback succeeds
 * or the radio has been reset. DIO2 remains the antenna switch. */
static esp_err_t sx_iq_mux(uint8_t value)
{
    spi_transaction_t t={.flags=SPI_TRANS_USE_TXDATA|SPI_TRANS_USE_RXDATA,
        .length=32,.tx_data={OP_WRITE_REGISTER,0x05,0x87,value},.override_freq_hz=2000000};
    return spi_device_polling_transmit(ls_lora_hw_dev(),&t);
}

static esp_err_t sx_iq_release(void)
{
    esp_err_t err=sx_iq_mux(s_slope_irq.saved_mux);
    esp_rom_delay_us(60);
    uint8_t data[8] __attribute__((aligned(4)))={OP_READ_REGISTER,0x05,0x87,0,0};
    spi_transaction_t check={.length=40,.tx_buffer=data,.rx_buffer=data};
    if(err!=ESP_OK || !ls_lora_hw_wait_not_busy(20) ||
       spi_device_polling_transmit(ls_lora_hw_dev(),&check)!=ESP_OK ||
       data[4]!=s_slope_irq.saved_mux) {
        (void)ls_lora_hw_reset();
        err=ESP_FAIL;
        ESP_LOGE(TAG,"SX I/Q pin restore failed");
    }
    spi_device_release_bus(ls_lora_hw_dev());
    return err;
}

static esp_err_t sx_iq_acquire(void)
{
    if(sx_read_reg(0x0587,&s_slope_irq.saved_mux,1)!=ESP_OK ||
       !ls_lora_hw_wait_not_busy(20)) return ESP_FAIL;
    if(spi_device_acquire_bus(ls_lora_hw_dev(),portMAX_DELAY)!=ESP_OK) return ESP_FAIL;
    if(sx_iq_mux(0xe4)!=ESP_OK) { (void)sx_iq_release();return ESP_FAIL; }
    esp_rom_delay_us(60);
    s_slope_irq.iq_count=s_slope_irq.slow_run=0;
    return ESP_OK;
}

static bool sx_slope_capture_irq(sx_slope_stats_t *stats, int64_t report_at)
{
    s_slope_irq.iq=s_slope.bw<0;
    if ((s_slope_irq.iq ? sx_iq_acquire() : ls_lora_hw_slope_spi(true)) != ESP_OK) {
        stats->fast_faults++;
        stats->fast_retry_run++;
        return false;
    }
    if (!s_slope_irq.started) {
        s_slope_irq.started = sx_slope_start_irq();
        if (!s_slope_irq.started) {
            if(s_slope_irq.iq) (void)sx_iq_release();else (void)ls_lora_hw_slope_spi(false);
            stats->fast_faults++;
            stats->fast_retry_run++;
            return false;
        }
    }
    (void)ulTaskNotifyTake(pdTRUE, 0);
    s_slope_irq.stats = stats;
    s_slope_irq.complete = s_slope_irq.fault = s_slope_irq.pending = false;
    __atomic_store_n(&s_slope_irq.yield_bus, false, __ATOMIC_RELAXED);
    ls_lora_hw_session(true);
    __atomic_store_n(&s_slope_irq.enabled, true, __ATOMIC_RELEASE);
    const int64_t share_at = esp_timer_get_time() + SX_SLOPE_SHARED_US;
    unsigned write = __atomic_load_n(&s_slope_write, __ATOMIC_ACQUIRE);
    unsigned stalled = 0;
    bool notified;
    do {
        notified = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SX_SLOPE_WATCH_MS)) != 0;
        const unsigned current = __atomic_load_n(&s_slope_write, __ATOMIC_ACQUIRE);
        stalled = current == write ? stalled + 1 : 0;
        write = current;
        const int64_t now = esp_timer_get_time();
        if (!stats->reported && now >= report_at) {
            stats->reported = true;
            sx_slope_report(stats, "running");
        }
        if (now >= share_at && ls_lora_hw_slope_shared())
            __atomic_store_n(&s_slope_irq.yield_bus, true, __ATOMIC_RELAXED);
    } while (!notified && stalled < SX_SLOPE_STALL_WATCHES);
    __atomic_store_n(&s_slope_irq.enabled, false, __ATOMIC_RELEASE);
    if(s_slope_irq.iq) sx_slope_pause_irq();
    const esp_err_t released = s_slope_irq.iq ? sx_iq_release() : ls_lora_hw_slope_spi(false);
    ls_lora_hw_session(false);
    if (!notified) stats->watch_faults++;
    if (!notified || s_slope_irq.fault || released != ESP_OK) {
        stats->fast_faults++;
        stats->fast_retry_run++;
    }
    return notified && s_slope_irq.complete && released == ESP_OK;
}
#endif

static bool sx_slope_capture(sx_slope_stats_t *stats, int64_t report_at)
{
    if (esp_timer_get_time() < s_slope.settle_until) return false;
    if (ls_lora_hw_capture_active()) {
        stats->lock++;
        return false;
    }
    unsigned write = __atomic_load_n(&s_slope_write, __ATOMIC_RELAXED);
    if (!sx_slope_room(stats, write)) return false;
#if SX_SLOPE_ISR
    return s_slope_irq.timer && sx_slope_capture_irq(stats, report_at);
#else
    (void)report_at;
    for (unsigned n = 0; n < SX_SLOPE_NATIVE_PAIRS; n++) {
        if (__atomic_load_n(&s_slope_closing, __ATOMIC_RELAXED)) break;
        if (!sx_slope_room(stats, write)) return false;
        int64_t now = esp_timer_get_time();
        if (now < s_slope.next_sample) {
            esp_rom_delay_us((uint32_t)(s_slope.next_sample - now));
            now = esp_timer_get_time();
        }
        if (ls_lora_hw_busy_level()) {
            stats->busy++;
            return false;
        }
        uint8_t sample[] = {OP_GET_RSSI_INST, 0, 0};
        const esp_err_t err = xfer(sample, sample, sizeof(sample));
        if (!sx_slope_valid(stats, err, sample[1])) return false;
        const int64_t late = now - s_slope.next_sample;
        if (s_slope.next_sample && late > 0) {
            stats->missed += (unsigned)(late / SX_SLOPE_TICK_US);
            if ((uint64_t)late > stats->max_late) stats->max_late = (unsigned)late;
        }
        s_slope.next_sample = sx_slope_pace(now, s_slope.next_sample, &s_slope.gap) + SX_SLOPE_TICK_US;
        sx_slope_store(stats, write++, sample[2]);
        stats->normal_samples++;
    }
    return true;
#endif
}

static void sx_slope_report(const sx_slope_stats_t *live, const char *event)
{
    static portMUX_TYPE snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
    /* The worker and timer IRQ share CPU1. Mask it only for the copy. */
    portENTER_CRITICAL(&snapshot_lock);
    const sx_slope_stats_t stats = *live;
    const unsigned delivered = __atomic_load_n(&s_slope_read, __ATOMIC_ACQUIRE);
    const unsigned long long elapsed = (unsigned long long)(esp_timer_get_time() - stats.started_us);
    portEXIT_CRITICAL(&snapshot_lock);

    ESP_LOGW(TAG,
        "Slope RX %s elapsed_us=%llu sampled=%u delivered=%u gaps=%u missed=%u corrected=%u "
        "lock=%u busy=%u spi=%u launch=%u collect=%u deferred=%u invalid=%u full=%u restarts=%u "
        "normal=%u fast_faults=%u latch=%u watch=%u max_late=%u early=%u status=%02x",
        event, elapsed, stats.sampled, delivered, stats.gaps, stats.missed, stats.corrected,
        stats.lock, stats.busy, stats.spi, stats.launch_faults, stats.collect_faults, stats.deferred,
        stats.status, stats.full, stats.restarts, stats.normal_samples, stats.fast_faults,
        stats.latch_faults, stats.watch_faults, stats.max_late, stats.early, (unsigned)stats.last_status);
}

static void sx_slope_worker(void *unused)
{
    (void)unused;
    sx_slope_stats_t stats = {0};
#if SX_SLOPE_ISR
    s_slope_irq.waiter = xTaskGetCurrentTaskHandle();
    if (!sx_slope_reserve_timer()) stats.fast_faults++;
#endif
    int64_t progress = esp_timer_get_time();
    stats.started_us = progress;
    const int64_t report_at = progress + SX_SLOPE_REPORT_US;
    int64_t rest_at = progress + SX_SLOPE_MAX_RUN_US;
    bool stalled = false, warned = false, failed = false;
    while (ls_sx_voice_active()) {
        const unsigned sampled = stats.sampled, full = stats.full;
        bool capture = false;
        if (!__atomic_load_n(&s_slope_closing, __ATOMIC_ACQUIRE)) {
            if (!ls_lora_hw_try_lock()) {
                stats.lock++;
            } else {
                if (ls_sx_voice_active()) {
                    portENTER_CRITICAL(&s_slope_filter_lock);
                    const int bw = s_slope_bw, offset = s_slope_offset;
                    __atomic_store_n(&s_slope_filter_changed, false, __ATOMIC_RELAXED);
                    portEXIT_CRITICAL(&s_slope_filter_lock);
#if SX_SLOPE_ISR
                    if (!s_slope_irq.timer || stats.fast_retry_run >= SX_SLOPE_FAST_RETRY_MAX) {
                        failed = true;
                        sx_slope_close_locked();
                    } else
#endif
                    if (stalled && stats.restarts == SX_SLOPE_RESTART_MAX) {
                        failed = true;
                        sx_slope_close_locked();
                    } else if (stalled || bw != s_slope.bw || offset != s_slope.offset) {
                        if (stalled) stats.restarts++;
                        if (sx_slope_program(bw, offset) != ESP_OK) {
                            failed = true;
                            sx_slope_close_locked();
                        }
                        progress = esp_timer_get_time();
                        stalled = false;
                    } else {
                        capture = sx_slope_capture(&stats, report_at);
                    }
                    if (!capture) s_slope.gap = true;
                }
                ls_lora_hw_unlock();
            }
        }

        const int64_t now = esp_timer_get_time();
        if (sampled != stats.sampled || full != stats.full) progress = now;
        if (!stalled && now - progress >= SX_SLOPE_STALL_US) {
            stalled = true;
            if (!warned) {
                sx_slope_report(&stats, "stalled");
                warned = true;
            }
        }
        if (!stats.reported && now >= report_at) {
            stats.reported = true;
            sx_slope_report(&stats, "running");
        }
#if SX_SLOPE_ISR
        if (capture && s_slope_irq.started) continue;   /* The task waited for the interrupt. */
#endif
        if (!capture || now >= rest_at) {
#if SX_SLOPE_ISR
            sx_slope_pause_irq();
#endif
            vTaskDelay(2);
            rest_at = esp_timer_get_time() + SX_SLOPE_MAX_RUN_US;
        }
    }
#if SX_SLOPE_ISR
    sx_slope_free_timer();
#endif
    if (failed) sx_slope_report(&stats, "stopped");
    __atomic_store_n(&s_slope_running, false, __ATOMIC_RELEASE);
    vTaskDelete(NULL);
}

int ls_sx_voice_read(int16_t *pairs, int cap, bool *gap)
{
    if (gap) *gap = false;
    if (!pairs || cap <= 0 || !ls_sx_voice_active()) return -1;
    const unsigned read = __atomic_load_n(&s_slope_read, __ATOMIC_RELAXED);
    const unsigned write = __atomic_load_n(&s_slope_write, __ATOMIC_ACQUIRE);
    const unsigned count = sx_slope_drain(s_slope_ring, read, write, pairs, (unsigned)cap, gap);
    __atomic_store_n(&s_slope_read, read + count, __ATOMIC_RELEASE);
    return (int)count;
}
