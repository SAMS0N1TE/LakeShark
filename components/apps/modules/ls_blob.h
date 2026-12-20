/* A prebuilt library carried by a module as an image linked at address 0
   (blob_link.py): the places that hold an absolute address, and slots for
   the firmware functions it calls. Included by the generated <id>.c only.

   ls_blob_load() copies the image into a 4 KB-aligned PSRAM block, adds the
   block's address at those places (a LUI's %hi() field takes base >> 12;
   with the base 4 KB-aligned its %lo() partner is unchanged), fills the
   slots, writes the block back from the data cache and drops any stale
   instruction lines. The block is kept for the rest of the run, like the
   module that holds it. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"

typedef struct {
    const uint8_t *image;
    uint32_t image_size;          /* bytes to copy: code, constants, data */
    uint32_t total_size;          /* with the zeroed .bss after them */
    const uint32_t *hi20;         /* offsets of LUIs whose %hi() names the image */
    uint32_t n_hi20;
    const uint32_t *abs32;        /* offsets of words holding an image address */
    uint32_t n_abs32;
    const uint32_t *slots;        /* offsets of the import slots */
    const void *const *imports;   /* the firmware address for each slot */
    uint32_t n_imports;
    const char *const *names;     /* entry points, by name */
    const uint32_t *entries;
    uint32_t n_entries;
} ls_blob_t;

static inline void ls_blob_add(uint8_t *at, uint32_t v)
{
    uint32_t w;
    memcpy(&w, at, 4);    /* code words are only 2-byte aligned (RVC) */
    w += v;
    memcpy(at, &w, 4);
}

static inline void *ls_blob_load(const ls_blob_t *b)
{
    const size_t n = (b->total_size + 4095u) & ~(size_t)4095u;
    uint8_t *base = heap_caps_aligned_alloc(4096, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!base)
        return NULL;
    memcpy(base, b->image, b->image_size);
    memset(base + b->image_size, 0, n - b->image_size);
    const uint32_t a = (uint32_t)(uintptr_t)base;
    for (uint32_t i = 0; i < b->n_hi20; i++)
        ls_blob_add(base + b->hi20[i], a);
    for (uint32_t i = 0; i < b->n_abs32; i++)
        ls_blob_add(base + b->abs32[i], a);
    for (uint32_t i = 0; i < b->n_imports; i++) {
        const uint32_t f = (uint32_t)(uintptr_t)b->imports[i];
        memcpy(base + b->slots[i], &f, 4);
    }
    if (esp_cache_msync(base, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M) != ESP_OK ||
        esp_cache_msync(base, n, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST) != ESP_OK) {
        heap_caps_free(base);
        return NULL;
    }
    return base;
}

static inline void *ls_blob_entry(const ls_blob_t *b, void *base, const char *name)
{
    for (uint32_t i = 0; i < b->n_entries; i++)
        if (!strcmp(b->names[i], name))
            return (uint8_t *)base + b->entries[i];
    return NULL;
}
