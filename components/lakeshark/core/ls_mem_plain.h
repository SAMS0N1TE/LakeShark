/* "There are no pointers in this block."

   Before a closed app leaves memory, everything that can hold a pointer is
   read (apps/tui/ls_mod_refs.h). Samples, pictures and packed files are full of
   words that look like one: a megabyte of them holds some thirty for an app of
   500 KB, and one is enough to keep it. Whoever allocates such a block says so
   once, right after the allocation:

       buf = ls_mem_plain(heap_caps_malloc(n, MALLOC_CAP_SPIRAM));

   For blocks that hold no address: bytes, samples, pixels, numbers. An arena may
   be named too when the addresses in it only lead to places inside itself. Never a
   block with a function's address, an address of an app's data, or the only way to
   another block. If in doubt leave it: an app then stays in memory, nothing breaks.
   The other way round it crashes.

   Nothing has to be said when the block is freed. The heap calls back on every
   allocation, before the new owner has the address, and that takes the word
   away again (a block that realloc gave has to be named again). It calls on every
   free too, which only makes room: there is place for LS_MEM_PLAIN_ROOM, four to a row.

   A variable, or a part of one, is named behind its definition. That costs 8 bytes of flash:

       static EXT_RAM_BSS_ATTR char s_text[4096];
       LS_PLAIN_STATIC(s_text);
       LS_PLAIN_STATIC(s_state.name);       the rest of s_state is read

   The same rule holds for it. A task's stack is bytes too and never gets one.

   bench/tools/plain_check.py looks at a linked firmware: it finds a buffer or a variable that
   ought to be named and is not, and one that is and may hold an address. */
#ifndef LS_MEM_PLAIN_H
#define LS_MEM_PLAIN_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#define LS_MEM_PLAIN_ROOM 512u
#ifdef __cplusplus
extern "C" {
#endif
#if defined(ESP_PLATFORM) || defined(LS_MEM_PLAIN_TEST)
void *ls_mem_plain(void *block);        /* gives block back; NULL is fine */
bool ls_mem_is_plain(const void *block);
void ls_mem_plain_new(const void *block);   /* the heap gave this address out */
void ls_mem_plain_gone(const void *block);  /* and got it back */
unsigned ls_mem_plain_missed(void);     /* not taken down for want of room: they are read as before */

/* From now on (until the next call) every address the heap gives out is noted. */
void ls_mem_watch(bool on);
bool ls_mem_watched(const void *block);     /* it may have been given out since; false: it was not */
#else
#define ls_mem_plain(block) (block)
#endif

typedef struct { const volatile void *at; size_t n; } ls_plain_static_t;
/* Not in an app module: the loader reads its variables as a whole. components/apps/linker.lf
   puts the entries in one row. */
#if defined(ESP_PLATFORM) && CONFIG_LS_APP_MODULES && !defined(LS_MODULE_BUILD)
#define LS_PLAIN_JOIN(a, b) a##b
#define LS_PLAIN_ENTRY(what, n) \
    static const ls_plain_static_t __attribute__((used, section(".ls_plain_statics"))) \
        LS_PLAIN_JOIN(ls_plain_static_, n) = {&(what), sizeof(what)}
#define LS_PLAIN_STATIC(what) LS_PLAIN_ENTRY(what, __COUNTER__)
#elif defined(__cplusplus)
#define LS_PLAIN_STATIC(what) static_assert(sizeof(what) > 0, "a variable")
#else
#define LS_PLAIN_STATIC(what) _Static_assert(sizeof(what) > 0, "a variable")
#endif
#ifdef __cplusplus
}
#endif
#endif
