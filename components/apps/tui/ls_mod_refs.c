#include "ls_mod_refs.h"

#include <string.h>

enum { UNSEEN, REACHED, IMAGE };
#define CHUNK LS_REFS_SLICE
#define NONE SIZE_MAX

typedef struct {
    const ls_world_t *w;
    const ls_mem_t *image;
    size_t images;
    ls_mem_t span;              /* from the first byte of the first to the last of the last */
    ls_refs_result_t *out;
    uintptr_t lo, hi;           /* the heap's lowest and highest address */
    size_t todo;
    size_t cur;                 /* the block being read, NONE: a static or the image */
    size_t since;               /* bytes read since go_on was asked */
} walk_t;

/* The last entry that starts at or below a. */
static size_t below(const ls_mem_t *m, size_t n, uintptr_t a)
{
    size_t lo = 0, hi = n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (m[mid].at <= a) lo = mid + 1;
        else hi = mid;
    }
    return lo ? lo - 1 : NONE;
}
/* The block an address belongs to; one past its end counts, as an end pointer. */
static size_t block_of(const walk_t *k, uintptr_t a)
{
    if (a < k->lo || a > k->hi) return NONE;
    const size_t i = below(k->w->block, k->w->blocks, a);
    return i != NONE && a - k->w->block[i].at <= k->w->block[i].n ? i : NONE;
}

static bool inside(const walk_t *k, uintptr_t v)
{
    const size_t i = below(k->image, k->images, v);
    if (i == NONE || v - k->image[i].at >= k->image[i].n) return false;
    const ls_mem_t *c = k->w->code ? &k->w->code[i] : NULL;
    return !(c && (v & 1u) && v - c->at < c->n);
}

static void seen(walk_t *k, uintptr_t v, uintptr_t at)
{
    const size_t i = block_of(k, v);
    if (i == NONE) return;
    uint8_t *m = &k->w->mark[i];
    if (*m == UNSEEN) {
        *m = REACHED;
        if (k->w->by) k->w->by[i] = at;
        k->w->todo[k->todo++] = (uint32_t)i;
    }
}

static ls_refs_t words(walk_t *k, uintptr_t a, uintptr_t end)
{
    a = (a + sizeof(uintptr_t) - 1) & ~(uintptr_t)(sizeof(uintptr_t) - 1);
    while (end - a >= sizeof(uintptr_t) && a < end) {
        const size_t room = CHUNK - k->since;
        const uintptr_t stop = end - a > room ? a + room : a + ((end - a) & ~(uintptr_t)(sizeof(uintptr_t) - 1));
        k->out->read += stop - a;
        k->since += stop - a;
        for (; a < stop; a += sizeof(uintptr_t)) {
            const uintptr_t v = *(const volatile uintptr_t *)a;
            if (v - k->span.at < k->span.n) {
                if (!inside(k, v)) {
                    if (k->images == 1) continue;
                } else {
                    if (k->w->hit && k->w->hit(k->w->ctx, a, v, k->cur)) continue;
                    k->out->holder = a;
                    k->out->value = v;
                    if (k->cur != NONE) {
                        k->out->in = k->w->block[k->cur];
                        k->out->by = k->w->by ? k->w->by[k->cur] : 0;
                    }
                    return LS_REFS_HELD;
                }
            }
            if (v >= k->lo && v <= k->hi) seen(k, v, a);
        }
        if (k->since >= CHUNK) {
            k->since = 0;
            if (k->w->go_on && !k->w->go_on(k->w->ctx)) return LS_REFS_STOPPED;
        }
    }
    return LS_REFS_FREE;
}
/* All of m but the parts that are never read. In the last word of a block the heap leaves
   where the block's own header is, from the time it was free. */
static ls_refs_t range(walk_t *k, ls_mem_t m)
{
    const ls_world_t *w = k->w;
    const size_t word = sizeof(uintptr_t);
    if (m.n >= word && !((m.at | m.n) & (word - 1)) && *(const volatile uintptr_t *)(m.at + m.n - word) == m.at - 2 * word) m.n -= word;
    uintptr_t a = m.at;
    const uintptr_t end = m.at + m.n;
    size_t s = w->skips ? below(w->skip, w->skips, a) : NONE;
    if (s == NONE) s = 0;
    for (; a < end && s < w->skips; s++) {
        const uintptr_t from = w->skip[s].at, to = from + w->skip[s].n;
        if (to <= a) continue;
        if (from >= end) break;
        if (from > a) {
            const ls_refs_t r = words(k, a, from);
            if (r != LS_REFS_FREE) return r;
        }
        a = to;
    }
    return a < end ? words(k, a, end) : LS_REFS_FREE;
}
static ls_refs_t follow(walk_t *k)
{
    while (k->todo) {
        k->cur = k->w->todo[--k->todo];
        if (k->w->plain && k->w->plain[k->cur]) continue;
        const ls_refs_t r = range(k, k->w->block[k->cur]);
        if (r != LS_REFS_FREE) return r;
    }
    k->cur = NONE;
    return LS_REFS_FREE;
}

ls_refs_t ls_mod_refs_in(const ls_world_t *w, const ls_mem_t *image, size_t images, ls_mem_t where,
                         ls_refs_result_t *out)
{
    memset(out, 0, sizeof(*out));
    walk_t k = {.w = w, .image = image, .images = images, .out = out, .cur = NONE, .lo = 1};
    k.span = (ls_mem_t){image[0].at, image[images - 1].at + image[images - 1].n - image[0].at};
    return range(&k, where);
}
ls_refs_t ls_mod_refs(const ls_world_t *w, const ls_mem_t *image, size_t images, ls_refs_result_t *out)
{
    memset(out, 0, sizeof(*out));
    walk_t k = {.w = w, .image = image, .images = images, .out = out, .cur = NONE};
    k.span = (ls_mem_t){image[0].at, image[images - 1].at + image[images - 1].n - image[0].at};
    k.lo = w->blocks ? w->block[0].at : 1;
    k.hi = w->blocks ? w->block[w->blocks - 1].at + w->block[w->blocks - 1].n : 0;
    memset(w->mark, UNSEEN, w->blocks);
    if (w->by) memset(w->by, 0, w->blocks * sizeof(*w->by));
    for (size_t j = 0; j < images; j++)
        for (size_t i = 0; i < w->blocks; i++)
            if (w->block[i].at < image[j].at + image[j].n && image[j].at < w->block[i].at + w->block[i].n)
                w->mark[i] = IMAGE;

    /* 1. What the program reaches from its statics (tasks and their stacks
          among it, over the scheduler's lists). */
    ls_refs_t r = LS_REFS_FREE;
    for (size_t i = 0; i < w->areas && r == LS_REFS_FREE; i++) {
        r = range(&k, w->area[i]);
        if (r == LS_REFS_FREE) r = follow(&k);
    }
    if (r != LS_REFS_FREE) return r;

    /* 2. Blocks nobody was seen to reach: lost ones, or held where this does not look.
          They count as in use. That goes for what only the module points at as well: it
          has freed its own, in release(). Until 2026-12-24 such blocks were freed with
          the module. In 29 unloads that found two, both the memory of another module
          that was loaded and that only the loader's own list named. */
    for (size_t i = 0; i < w->blocks; i++) {
        if (w->mark[i] != UNSEEN) continue;
        w->mark[i] = REACHED;
        if (w->plain && w->plain[i]) continue;
        k.cur = i;
        r = range(&k, w->block[i]);
        if (r == LS_REFS_FREE) r = follow(&k);
        if (r != LS_REFS_FREE) return r;
    }
    return LS_REFS_FREE;
}

void ls_mod_world_forget(void *list, size_t n)
{
    memset(list, 0, n);
    __asm__ volatile("" : : "r"(list) : "memory");      /* it is freed next: not to be left out */
}
