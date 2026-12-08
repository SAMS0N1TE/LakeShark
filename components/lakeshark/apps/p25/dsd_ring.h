#pragma once
/* The decoder's sample ring: one producer (the radio task), one reader (the
   decoder task), on different cores. Each index has one writer: the producer
   moves write_idx, the reader moves read_idx. A flush from the producer's
   side is therefore a request the reader carries out; writing the reader's
   index from the producer could turn an almost empty ring into a full one
   of stale samples when the reader was in the middle of a read. The indices
   are atomics: a sample is stored before its index is published, and read
   after the index is loaded, which plain volatile ints do not promise. */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define DSD_SAMPLE_RING_SIZE 16384

typedef struct {
    int16_t buf[DSD_SAMPLE_RING_SIZE];
    atomic_int write_idx;
    atomic_int read_idx;
    /* Beside each sample, for a source that synthesizes its symbols: how much
       it doubts the symbol's two bits (P25_OS4_DOUBTS: the low bit's in bits
       0-1, the high bit's in 2-3), read by getSymbol when
       dsd_opts.soft_symbols is set. last_aux is the one beside the sample
       dsd_ring_read_one returned last. */
    uint8_t aux[DSD_SAMPLE_RING_SIZE];
    uint8_t last_aux;
    atomic_int flush_to;         /* where the last flush request cut the ring */
    atomic_uint flush_gen;       /* flush requests so far */
    unsigned flush_seen;         /* the reader's: requests it has carried out */
} dsd_sample_ring_t;

static inline int dsd_ring_span(int from, int to)
{
    return to >= from ? to - from : DSD_SAMPLE_RING_SIZE - from + to;
}

/* Not the reader's task: drop everything written so far. Samples written
   after this call are kept. */
static inline void dsd_ring_flush(dsd_sample_ring_t *r)
{
    atomic_store_explicit(&r->flush_to, atomic_load_explicit(&r->write_idx, memory_order_relaxed),
                          memory_order_relaxed);
    atomic_fetch_add_explicit(&r->flush_gen, 1, memory_order_release);
}

/* The producer's task: one sample, false when the ring is full. */
static inline bool dsd_ring_push(dsd_sample_ring_t *r, int16_t value)
{
    const int w = atomic_load_explicit(&r->write_idx, memory_order_relaxed);
    const int next = (w + 1) % DSD_SAMPLE_RING_SIZE;
    if (next == atomic_load_explicit(&r->read_idx, memory_order_acquire)) return false;
    r->buf[w] = value;
    atomic_store_explicit(&r->write_idx, next, memory_order_release);
    return true;
}

/* The reader's task, before it reads: carry out a pending flush. A cut the
   reader has already read past is left alone. */
static inline void dsd_ring_take_flush(dsd_sample_ring_t *r)
{
    unsigned gen = atomic_load_explicit(&r->flush_gen, memory_order_acquire);
    if (gen == r->flush_seen) return;
    int to;
    for (;;) {
        to = atomic_load_explicit(&r->flush_to, memory_order_relaxed);
        const unsigned again = atomic_load_explicit(&r->flush_gen, memory_order_acquire);
        if (again == gen) break;
        gen = again;
    }
    r->flush_seen = gen;
    const int rd = atomic_load_explicit(&r->read_idx, memory_order_relaxed);
    if (dsd_ring_span(rd, to) <= dsd_ring_span(rd, atomic_load_explicit(&r->write_idx, memory_order_acquire)))
        atomic_store_explicit(&r->read_idx, to, memory_order_release);
}

/* The reader's task: the next sample, false when there is none. */
static inline bool dsd_ring_pop(dsd_sample_ring_t *r, int16_t *value)
{
    dsd_ring_take_flush(r);
    const int rd = atomic_load_explicit(&r->read_idx, memory_order_relaxed);
    if (rd == atomic_load_explicit(&r->write_idx, memory_order_acquire)) return false;
    *value = r->buf[rd];
    r->last_aux = r->aux[rd];
    atomic_store_explicit(&r->read_idx, (rd + 1) % DSD_SAMPLE_RING_SIZE, memory_order_release);
    return true;
}
