/* The P25 decoder's sample ring (dsd_ring.h): the radio task writes and asks
   for flushes, the decoder task reads, on different cores. A flush is a cut
   the reader carries out; the reader never gets a sample written before a
   flush it has already taken, whatever the two tasks were in the middle of. */
#include "ls_test.h"
#include "dsd_ring.h"
#include <pthread.h>
#include <sched.h>
#include <string.h>
#include <time.h>

static dsd_sample_ring_t ring;

static void fresh(int at) { memset(&ring, 0, sizeof(ring)); ring.write_idx = ring.read_idx = at; }
static bool put(int16_t v) { return dsd_ring_push(&ring, v); }
static int waiting(void) { dsd_ring_take_flush(&ring); return dsd_ring_span(ring.read_idx, ring.write_idx); }

LS_CASE(a_flush_drops_what_was_written_and_keeps_what_comes_after)
{
    fresh(0);
    for (int i = 0; i < 100; i++) put(1);
    dsd_ring_flush(&ring);
    for (int i = 0; i < 7; i++) put((int16_t)(50 + i));
    int16_t v = 0;
    for (int i = 0; i < 7; i++) { LS_CHECK(dsd_ring_pop(&ring, &v)); LS_EQ_INT(v, 50 + i); }
    LS_CHECK(!dsd_ring_pop(&ring, &v));
}

/* The case that left 16,383 stale samples: one sample waiting, the reader
   has checked for it and is about to move its index when the producer
   flushes. Before, the producer set write_idx = read_idx there and the
   reader then stepped past it. */
LS_CASE(a_flush_in_the_middle_of_a_read_leaves_the_ring_empty)
{
    fresh(40);
    put(9);
    const int rd = ring.read_idx;                       /* reader: sample seen */
    dsd_ring_flush(&ring);                              /* producer: retune */
    ring.read_idx = (rd + 1) % DSD_SAMPLE_RING_SIZE;    /* reader: finishes the read */
    LS_EQ_INT(waiting(), 0);
    put(3);
    LS_EQ_INT(waiting(), 1);
}

LS_CASE(a_cut_the_reader_already_passed_is_left_alone)
{
    fresh(0);
    for (int i = 0; i < 10; i++) put(1);
    dsd_ring_flush(&ring);
    for (int i = 0; i < 5; i++) put(2);
    ring.read_idx = ring.write_idx;         /* the decoder's own flush on its task */
    put(7); put(8);
    int16_t v = 0;
    LS_CHECK(dsd_ring_pop(&ring, &v)); LS_EQ_INT(v, 7);
    LS_EQ_INT(waiting(), 1);
}

LS_CASE(two_flushes_before_the_reader_looks_cut_at_the_second)
{
    fresh(DSD_SAMPLE_RING_SIZE - 6);        /* across the end of the buffer */
    for (int i = 0; i < 4; i++) put(1);
    dsd_ring_flush(&ring);
    for (int i = 0; i < 4; i++) put(2);
    dsd_ring_flush(&ring);
    put(3);
    int16_t v = 0;
    LS_CHECK(dsd_ring_pop(&ring, &v)); LS_EQ_INT(v, 3);
    LS_CHECK(!dsd_ring_pop(&ring, &v));
    LS_EQ_INT(ring.read_idx, 3);
}

LS_CASE(a_full_ring_is_emptied_by_a_flush)
{
    fresh(100);
    int n = 0;
    while (put(1)) n++;
    LS_EQ_INT(n, DSD_SAMPLE_RING_SIZE - 1);
    dsd_ring_flush(&ring);
    LS_EQ_INT(waiting(), 0);
    LS_CHECK(put(5));
}

/* Two real threads. Every sample carries the number of flushes asked for
   before it was written; the reader must never pop one older than the
   flushes it has carried out. */
enum { ENOUGH = 50000 };      /* samples popped, or three seconds */
static atomic_bool done, reading;
static atomic_uint stale, popped, rounds;

static void *producer(void *arg)
{
    (void)arg;
    while (!atomic_load(&reading)) sched_yield();
    const clock_t until = clock() + 3 * CLOCKS_PER_SEC;
    unsigned round = 0;
    for (; atomic_load(&popped) < ENOUGH && ((round & 0xFFF) || clock() < until); round++) {
        /* Labels start at 1: an empty slot reads 0 and must never be popped. */
        for (int i = 0; i < 1 + (int)(round % 8); i++) put((int16_t)(1 + (round & 0x3FFF)));
        dsd_ring_flush(&ring);
    }
    atomic_store(&rounds, round);
    atomic_store(&done, true);
    return NULL;
}

static void *reader(void *arg)
{
    (void)arg;
    int16_t v;
    atomic_store(&reading, true);
    while (!atomic_load(&done)) {
        if (!dsd_ring_pop(&ring, &v)) continue;
        atomic_fetch_add(&popped, 1);
        /* Flush number g is asked for after round g - 1 was written. */
        const unsigned age = (ring.flush_seen - (unsigned)(v - 1)) & 0x3FFF;
        if (v <= 0 || (age != 0 && age < 0x2000)) atomic_fetch_add(&stale, 1);
    }
    return NULL;
}

LS_CASE(two_threads_never_read_across_a_flush)
{
    fresh(0);
    atomic_store(&done, false); atomic_store(&reading, false); atomic_store(&stale, 0); atomic_store(&popped, 0);
    pthread_t a, b;
    pthread_create(&b, NULL, reader, NULL);
    pthread_create(&a, NULL, producer, NULL);
    pthread_join(a, NULL); pthread_join(b, NULL);
    LS_CHECK_MSG(atomic_load(&stale) == 0, "%u stale samples of %u popped", atomic_load(&stale), atomic_load(&popped));
    LS_CHECK_MSG(atomic_load(&popped) >= 100, "the reader only popped %u", atomic_load(&popped));
    LS_EQ_UINT(atomic_load(&ring.flush_gen), atomic_load(&rounds));
    LS_CHECK(waiting() <= 8);
}
