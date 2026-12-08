#ifndef LR2021_IQ_QUEUE_H
#define LR2021_IQ_QUEUE_H
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* 256 ms at 125k. 64 ms (32) ran out on the LR T-Display whenever the screen
   drew: P25's reader sits under it on core 1, and each overflow reset the
   decoder, 2 to 6 times a second (2026-12-07). Every queue is in PSRAM:
   164 KB each. */
#define LR2021_IQ_QUEUE_SLOTS 128u
#define LR2021_IQ_BLOCK_BYTES 1280u
typedef struct {
    uint64_t first_pair;
    uint32_t generation;
    size_t bytes;
    uint8_t data[LR2021_IQ_BLOCK_BYTES];
} lr2021_iq_block;
typedef struct {
    atomic_uint write_index, read_index;
    lr2021_iq_block slots[LR2021_IQ_QUEUE_SLOTS];
} lr2021_iq_queue;
/* One producer, one consumer. Caller owns storage; no allocation or waits.
 * Init/reset only while both owners are stopped. Returns false if indices are
 * not lock-free on this platform; such a queue is unsuitable for the FIFO sink.
 * A full queue rejects new data; it never overwrites queued samples. Stop the
 * capture and mark a new generation on restart. Consumer resets DSP/acquisition
 * on a changed generation or nonconsecutive first_pair; never bridges gaps. */
bool lr2021_iq_queue_init(lr2021_iq_queue *q);
bool lr2021_iq_queue_push(lr2021_iq_queue *q,const uint8_t *data,size_t bytes,
                         uint64_t first_pair,uint32_t generation);
/* IQ8 has two bytes per pair, including the final partial block. */
bool lr2021_iq_queue_push8(lr2021_iq_queue *q, const uint8_t *data, size_t bytes,
                          uint64_t first_pair, uint32_t generation);
/* peek pointer remains valid until this consumer calls release. */
const lr2021_iq_block *lr2021_iq_queue_peek(lr2021_iq_queue *q);
void lr2021_iq_queue_release(lr2021_iq_queue *q);
#endif
