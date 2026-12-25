/* May a firmware module be taken out of memory? (ls_mod.c)

   A module's code and statics lie in one block of memory. Anything that still
   holds an address inside it (a task's stack, a timer, a callback, a menu, a
   text pointer) would run or read freed memory, so before a module goes, all
   memory that can hold a pointer is read once and looked at word by word.
   This does not have to know who may hold one, and it names the one that does.

   The same pass finds what the module itself allocated and nobody else can
   reach (a drive's table, a mutex): it would be lost with the module, so it is
   freed with it. A block anybody else can reach stays.

   The memory is read while the board runs. That is good enough because the
   module was closed to everybody a moment earlier: a pointer into it can only
   be copied from one that is there already. */
#ifndef LS_MOD_REFS_H
#define LS_MOD_REFS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uintptr_t at; size_t n; } ls_mem_t;

typedef struct {
    const ls_mem_t *area;       /* the program's own statics */
    size_t areas;
    const ls_mem_t *block;      /* every used heap block, by rising address */
    size_t blocks;
    const ls_mem_t *skip;       /* never read, by rising address: the unused part of each
                                   stack (full of old return addresses), the loader's tables */
    size_t skips;
    const uint8_t *plain;       /* one byte a block, not 0: there is no pointer in it
                                   (ls_mem_plain.h), it is not read. NULL: read them all */
    const ls_mem_t *code;       /* each image's code (NULL: not known). Nobody has an odd
                                   address in it: not as a function, not to return to */
    uint8_t *mark;              /* room to work in: one byte and one index a block */
    uint32_t *todo;
    uintptr_t *by;              /* may be NULL; the word that led to each block */
    /* With one, a pointer into the image does not end the search: it is told each
       word found and the block it is in (SIZE_MAX: a static); false ends it. */
    bool (*hit)(void *ctx, uintptr_t holder, uintptr_t value, size_t block);
    bool (*go_on)(void *ctx);   /* every LS_REFS_SLICE bytes read; false gives up */
    void *ctx;
} ls_world_t;

/* Under a millisecond of a P4 reading its PSRAM. */
#define LS_REFS_SLICE 32768u
typedef enum { LS_REFS_FREE, LS_REFS_HELD, LS_REFS_STOPPED } ls_refs_t;
typedef struct {
    uintptr_t holder, value;    /* LS_REFS_HELD: the word found, and what it holds */
    ls_mem_t in;                /* the block it is in, n 0: a static */
    uintptr_t by;               /* the word that leads to that block, 0: none was seen */
    size_t read;                /* bytes */
} ls_refs_result_t;

/* Who holds a pointer into the module's memory, `images` areas by rising
   address (one on the board, one a section in the simulator)? A block nobody reaches counts as in
   use. Nothing but the image may be freed after this: a block only the module points at can
   be the memory of another module, which the loader's list alone names. */
ls_refs_t ls_mod_refs(const ls_world_t *w, const ls_mem_t *image, size_t images, ls_refs_result_t *out);

/* The one question alone: is there a pointer into the image in this piece of memory? */
ls_refs_t ls_mod_refs_in(const ls_world_t *w, const ls_mem_t *image, size_t images, ls_mem_t where,
                         ls_refs_result_t *out);

/* The board's world (ls_mod_world.c). skip/skips: more areas not to read.
   take allocates the tables, give frees them. */
bool ls_mod_world_take(ls_world_t *w, const ls_mem_t *skip, size_t skips);
void ls_mod_world_give(ls_world_t *w);
/* Clears `n` bytes that hold addresses of modules: a list on a stack, or one in the
   heap before it is freed. Its memory goes to somebody who may not clear it, and
   from there it held every module after a search. */
void ls_mod_world_forget(void *list, size_t n);
/* What was allocated since the world was taken, looked through as well: somebody may
   have moved what held a pointer. LS_REFS_FREE, or who holds one now. */
ls_refs_t ls_mod_world_since(const ls_world_t *w, const ls_mem_t *image, size_t images, ls_refs_result_t *out);

#ifdef __cplusplus
}
#endif
#endif
