/* The scheduler shim runs the drain to completion before the detector. This
 * makes the exact queue-full boundary repeatable without timing sleeps. */
#include "ls_lap_burst_hw.h"
#include "ls_lora_lr20xx.h"
#include "lr2021_iq_queue.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <assert.h>
#include "ls_test.h"
#include <string.h>

bool ls_lap_burst_a_s1;
static burst_hw_t hw;
static struct ls_lap_burst { int unused; } detector;
static unsigned runs, pushes, gaps, reads;
static bool in_stream;
enum scenario { NORMAL, FULL, SETTLE, ADJUST, RETRY, BUSY };
static enum scenario scenario;

lr20xx_rx_path_t lr20xx_path_for_hz(uint32_t hz)
{
    return LR20XX_PATH_LF;
}

esp_err_t lr20xx_read_reg32(uint32_t addr, uint32_t *value)
{
    assert(in_stream && addr == 0xF30154u);
    ++reads;
    *value = 7u << 20;
    return ESP_OK;
}

static uint8_t sample_byte(unsigned block, size_t offset)
{
    return (uint8_t)(40 * runs + block + 17 * offset);
}

static unsigned block_count(void)
{
    return scenario == FULL && runs == 1 ? LR2021_IQ_QUEUE_SLOTS + 1 : 3;
}

esp_err_t lr20xx_stream_live(const lr20xx_iq_config_t *c, lr20xx_iq_block_sink_t sink,
                             void *arg, lr20xx_stream_result_t *result)
{
    ++runs;
    memset(result, 0, sizeof(*result));
    if (scenario == RETRY) return ESP_FAIL;
    if (scenario == BUSY) return ESP_ERR_INVALID_STATE;
    assert(c->frequency_hz == hw.hz && c->gain == hw.gain);
    if (runs == 2) assert(scenario == FULL && gaps == 1 && pushes == LR2021_IQ_QUEUE_SLOTS);
    assert(runs <= 2);
    in_stream = true;
    ls_shim_time_set(1000000 * runs);
    uint8_t data[1024];
    uint64_t first = 0;
    for (unsigned i = 0; i < block_count(); ++i) {
        size_t n = i == 2 ? 6 : sizeof(data);
        for (size_t j = 0; j < n; ++j) data[j] = sample_byte(i, j);
        if (scenario == SETTLE && i > 0) first = hw.rate / 50 + i - 2;
        bool accepted = sink(arg, data, n, first, hw.rate, LR20XX_IQ8);
        if (scenario == SETTLE) assert(reads == (unsigned)(first >= hw.rate / 50));
        if (!accepted) {
            assert(scenario == FULL && runs == 1 && i == LR2021_IQ_QUEUE_SLOTS);
            result->stopped_by_sink = true;
            break;
        }
        first += n / 2;
    }
    in_stream = false;
    return ESP_OK;
}

bool ls_lap_burst_push(ls_lap_burst_t *b, const int8_t *iq, size_t pairs, uint64_t us)
{
    assert(!in_stream && b == hw.burst);
    unsigned i = pushes - (runs == 2 ? LR2021_IQ_QUEUE_SLOTS : 0);
    size_t expected_pairs = i == 2 ? 3 : 512;
    uint64_t first = i * 512 - (i > 2 ? 509 : 0);
    uint64_t epoch = 1000000 * runs - UINT64_C(512000000) / hw.rate;
    assert(pairs == expected_pairs && us == epoch + first * 1000000 / hw.rate);
    for (size_t j = 0; j < 2 * pairs; ++j)
        assert((uint8_t)iq[j] == sample_byte(i, j));
    ++pushes;
    return scenario != ADJUST;
}

void ls_lap_burst_gap(ls_lap_burst_t *b)
{
    assert(!in_stream && b == hw.burst);
    if (scenario == FULL) assert(pushes == LR2021_IQ_QUEUE_SLOTS && runs == 1);
    ++gaps;
}

static void session(enum scenario mode, uint32_t rate, int error)
{
    scenario = mode;
    runs = pushes = gaps = reads = 0;
    hw = (burst_hw_t){ .burst = &detector, .rate = rate, .gain = mode == SETTLE ? 0 : 7, .hz = 915000000,
                       .blocks = 254 };
    ls_shim_task_reset();
    ls_shim_task_execute_on_create(pdTRUE);
    ls_shim_heap_reset();
    assert(ls_lap_burst_a_run(&hw) == error);
    assert(ls_shim_task_last_core_id() == 0);
    assert(ls_shim_task_last_priority() == configMAX_PRIORITIES - 1);
    assert(ls_shim_heap_call_caps(1) == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    assert(ls_shim_heap_call_size(1) == sizeof(lr2021_iq_queue));
    assert(ls_shim_heap_outstanding() == 0);
}

LS_CASE(normal_flow_preserves_blocks_and_timestamps)
{
    session(NORMAL, 576000, 0);
    assert(runs == 1 && pushes == 3 && !gaps && reads == 1 && hw.agc == 7);
}

LS_CASE(full_queue_drains_then_marks_one_gap_and_restarts)
{
    session(FULL, 250000, 0);
    assert(runs == 2 && pushes == LR2021_IQ_QUEUE_SLOTS + 3 && gaps == 1);
}

LS_CASE(gain_settle_and_adjust)
{
    session(SETTLE, 250000, 0);
    assert(runs == 1 && !pushes && !gaps && reads == 1 && hw.settled == 7);
    session(ADJUST, 250000, 0);
    assert(runs == 1 && pushes == 1 && !gaps && hw.stop);
}

LS_CASE(retry_limit_and_busy)
{
    session(RETRY, 250000, LAP_RX_EIO);
    assert(runs == 6 && gaps == 5);
    session(BUSY, 250000, LAP_RX_EBUSY);
    assert(runs == 1 && !gaps);
}
