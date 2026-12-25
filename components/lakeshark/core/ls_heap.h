/* The blocks of the heap, looked at without holding the board up.

   IDF's heap_caps_get_info(), heap_caps_get_largest_free_block() and
   heap_caps_walk() hold the heap's lock, and with it interrupts off, over every
   block there is. PSRAM has thousands: that is milliseconds, and a serial port or
   a radio's FIFO loses bytes after one. ls_heap.c is the one place that lists
   blocks, LS_HEAP_SLICE of them at a time. The link sends every call of the first
   two there (components/lakeshark/CMakeLists.txt); heap_caps_walk() and
   heap_caps_check_integrity() are not used at all (bench/tests/test_heap_slices.py). */
#ifndef LS_HEAP_H
#define LS_HEAP_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define LS_HEAP_SLICE 64

typedef struct { uintptr_t at; size_t n; } ls_heap_block_t;
/* Every used block of the heaps with these caps (0: all of them), as many as have
   room; *n is how many there are. False when a heap never held still. */
bool ls_heap_used(uint32_t caps, ls_heap_block_t *row, size_t room, size_t *n);
/* A heap of its own lies in these n bytes, whether anything was given out of it or not. */
bool ls_heap_begins_in(uintptr_t at, size_t n);
#ifdef __cplusplus
}
#endif
#endif
