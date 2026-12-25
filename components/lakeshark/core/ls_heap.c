#include "ls_heap.h"
#include "esp_heap_caps.h"
#ifndef LS_HEAP_TEST
#define MULTI_HEAP_FREERTOS 1       /* as the heap component compiles them */
#endif
#include "heap_private.h"           /* IDF's own: the list of heaps and their locks */
#include "multi_heap_internal.h"
#include "tlsf.h"
#include "tlsf_block_functions.h"
#include <string.h>

#define TRIES 12

/* How IDF's multi_heap.c begins each heap (heap_t there). */
typedef struct {
    void *lock;
    size_t free_bytes, minimum_free_bytes, pool_size;
    void *heap_data;
} head_t;

/* In between two slices blocks come and go. The next one goes on from the last used
   block that was seen, and only when that one's header still says the same: freeing
   a block marks its header before anything else can happen to it. Otherwise the heap
   is taken from its start again; note(ctx, NULL, 0, false) says so. */
typedef void (*note_t)(void *ctx, void *block, size_t size, bool used);
static bool slices(multi_heap_handle_t heap, note_t note, void *ctx)
{
    const size_t kept = ~(size_t)block_header_prev_free_bit;
    for (int tries = 0; tries < TRIES; tries++) {
        block_header_t *stay = NULL;
        size_t said = 0;
        bool same = true, end = false;
        note(ctx, NULL, 0, false);
        while (same && !end) {
            multi_heap_internal_lock(heap);
            same = !stay || (stay->size & kept) == said;
            if (same) {
                block_header_t *b = stay ? block_next(stay) : (block_header_t *)multi_heap_get_first_block(heap);
                for (int n = 0; !(end = block_is_last(b)); b = block_next(b)) {
                    const bool used = !block_is_free(b);
                    note(ctx, block_to_ptr(b), block_size(b), used);
                    if (++n >= LS_HEAP_SLICE && used) {
                        stay = b;
                        said = b->size & kept;
                        break;
                    }
                }
            }
            multi_heap_internal_unlock(heap);
        }
        if (same) return true;
    }
    return false;
}

typedef struct { ls_heap_block_t *row; size_t n, room, from; } used_t;
static void note_used(void *ctx, void *block, size_t size, bool used)
{
    used_t *l = ctx;
    if (!block) l->n = l->from;
    else if (used) {
        if (l->n < l->room) l->row[l->n] = (ls_heap_block_t){(uintptr_t)block, size};
        l->n++;
    }
}
bool ls_heap_used(uint32_t caps, ls_heap_block_t *row, size_t room, size_t *n)
{
    used_t l = {.row = row, .room = room};
    heap_t *h;
    bool all = true;
    SLIST_FOREACH(h, &registered_heaps, next) {
        if (!heap_caps_match(h, caps)) continue;
        l.from = l.n;
        all = slices(h->heap, note_used, &l) && all;
    }
    *n = l.n;
    return all;
}

bool ls_heap_begins_in(uintptr_t at, size_t n)
{
    heap_t *h;
    SLIST_FOREACH(h, &registered_heaps, next)
        if (h->heap && (uintptr_t)h->heap - at < n) return true;
    return false;
}

typedef struct { size_t used, free, largest; } count_t;
static void note_count(void *ctx, void *block, size_t size, bool used)
{
    count_t *c = ctx;
    if (!block) *c = (count_t){0};
    else if (used) c->used++;
    else {
        c->free++;
        if (size > c->largest) c->largest = size;
    }
}
void __wrap_heap_caps_get_info(multi_heap_info_t *info, uint32_t caps);
void __wrap_heap_caps_get_info(multi_heap_info_t *info, uint32_t caps)
{
    heap_t *h;
    memset(info, 0, sizeof(*info));
    SLIST_FOREACH(h, &registered_heaps, next) {
        if (!heap_caps_match(h, caps)) continue;
        const head_t *at = (const head_t *)h->heap;
        count_t c = {0};
        /* One that never held still says what the last try saw: this is a figure. */
        (void)slices(h->heap, note_count, &c);
        const size_t fits = tlsf_fit_size(at->heap_data, c.largest), free_now = at->free_bytes;
        info->total_free_bytes += free_now;
        info->total_allocated_bytes += at->pool_size - tlsf_size(at->heap_data) - free_now - c.used * tlsf_alloc_overhead();
        if (fits > info->largest_free_block) info->largest_free_block = fits;
        info->minimum_free_bytes += at->minimum_free_bytes;
        info->allocated_blocks += c.used;
        info->free_blocks += c.free;
        info->total_blocks += c.used + c.free;
    }
}
size_t __wrap_heap_caps_get_largest_free_block(uint32_t caps);
size_t __wrap_heap_caps_get_largest_free_block(uint32_t caps)
{
    multi_heap_info_t info;
    __wrap_heap_caps_get_info(&info, caps);
    return info.largest_free_block;
}
