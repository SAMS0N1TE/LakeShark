#include "ls_mem_plain.h"
#include <string.h>
#if defined(ESP_PLATFORM) || defined(LS_MEM_PLAIN_TEST)
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "sdkconfig.h"
#if !CONFIG_HEAP_USE_HOOKS
#error "CONFIG_HEAP_USE_HOOKS is off: this build folder has an old sdkconfig, remove it. Without the hook a module could be unloaded that is still needed."
#endif
#else
#define IRAM_ATTR
#define EXT_RAM_BSS_ATTR
#define CONFIG_HEAP_USE_HOOKS 1
#endif

/* Internal RAM, and no lock: every allocation on the board looks in here. */
#define ROWS 128u       /* a power of two, see row_of() */
#define WAYS 4u
static uintptr_t s_plain[ROWS][WAYS];
_Static_assert(ROWS == 1u << (32 - 25) && ROWS * WAYS == LS_MEM_PLAIN_ROOM, "one size");
static unsigned s_missed;

/* One bit for each address, shared with others now and then: those are read once more for nothing. */
#define WATCH_BITS 32768u
static EXT_RAM_BSS_ATTR uint32_t s_given[WATCH_BITS / 32];
static bool s_watch;
static inline __attribute__((always_inline)) uint32_t bit_of(const void *block)
{
    return ((uint32_t)((uintptr_t)block >> 3) * 2654435761u) >> 17;
}
void ls_mem_watch(bool on)
{
    __atomic_store_n(&s_watch, false, __ATOMIC_SEQ_CST);
    if (!on) return;
    memset(s_given, 0, sizeof(s_given));
    __atomic_store_n(&s_watch, true, __ATOMIC_SEQ_CST);
}
bool ls_mem_watched(const void *block)
{
    const uint32_t b = bit_of(block);
    return __atomic_load_n(&s_given[b / 32], __ATOMIC_SEQ_CST) >> (b % 32) & 1u;
}

static inline __attribute__((always_inline)) uintptr_t *row_of(const void *block)
{
    return s_plain[((uint32_t)((uintptr_t)block >> 4) * 2654435761u) >> 25];
}

void *ls_mem_plain(void *block)
{
#if CONFIG_HEAP_USE_HOOKS
    if (!block || ls_mem_is_plain(block)) return block;
    uintptr_t *r = row_of(block);
    for (unsigned i = 0; i < WAYS; i++) {
        uintptr_t none = 0;
        if (__atomic_compare_exchange_n(&r[i], &none, (uintptr_t)block, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            return block;
    }
    __atomic_fetch_add(&s_missed, 1, __ATOMIC_RELAXED);
#endif
    return block;
}
bool ls_mem_is_plain(const void *block)
{
    const uintptr_t *r = row_of(block);
    for (unsigned i = 0; i < WAYS; i++)
        if (block && __atomic_load_n(&r[i], __ATOMIC_SEQ_CST) == (uintptr_t)block) return true;
    return false;
}
void IRAM_ATTR ls_mem_plain_gone(const void *block)
{
    uintptr_t *r = row_of(block);
    for (unsigned i = 0; i < WAYS; i++) {
        uintptr_t it = (uintptr_t)block;
        if (__atomic_load_n(&r[i], __ATOMIC_RELAXED) == it)
            __atomic_compare_exchange_n(&r[i], &it, 0, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
}
void IRAM_ATTR ls_mem_plain_new(const void *block)
{
    if (__atomic_load_n(&s_watch, __ATOMIC_SEQ_CST)) {
        const uint32_t b = bit_of(block);
        __atomic_fetch_or(&s_given[b / 32], 1u << (b % 32), __ATOMIC_SEQ_CST);
    }
    ls_mem_plain_gone(block);
}
unsigned ls_mem_plain_missed(void) { return __atomic_load_n(&s_missed, __ATOMIC_RELAXED); }

#if defined(ESP_PLATFORM) && CONFIG_HEAP_USE_HOOKS
/* Declared here and not by esp_heap_caps.h, where it is weak. */
void esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps);
void IRAM_ATTR esp_heap_trace_alloc_hook(void *ptr, size_t size, uint32_t caps)
{
    (void)size; (void)caps;
    ls_mem_plain_new(ptr);
}
/* Called once the block is free. If somebody has it again by then and said it is plain,
   that is forgotten: it is read, which is only slower. */
void esp_heap_trace_free_hook(void *ptr);
void IRAM_ATTR esp_heap_trace_free_hook(void *ptr) { if (ptr) ls_mem_plain_gone(ptr); }
#endif
#endif
