/* App storage: which block SPIFFS cleans, in place of the SDK's
   spiffs_gc_check (cmake/ls_spiffs_tune.cmake gives its callers this name).

   Cleaning a block moves what is still in use and erases the rest. The SDK
   weighs a block's age at ten times a deleted page, so a storage full of old
   app versions cleaned blocks that gave little back: 76 passes for one app on
   a bench board. Without the age an empty block scored above one with a page
   or two to win: it was erased and counted as free again, and again, and a
   storage with 200 KB left took 4000 erases to refuse an app that fits.

   Here a block is worth the pages it gives back: the deleted ones, less one
   for every file index the move writes anew. Nothing to win is the end, not
   another pass. Of equals the one erased least goes first, which spreads the
   wear.

   A reset or a flat battery in the middle of a write or a delete leaves the
   file's pages behind under no name. Nothing ever freed them (SPIFFS_check
   does, and broke 62 good files in 60 cuts here), and some fifty cuts filled
   a storage for good. They go before the first cleaning of each boot. */
#include <stdbool.h>
#include <stdlib.h>
#include "spiffs.h"
#include "spiffs_nucleus.h"

#define ENTRIES(fs) ((int)(SPIFFS_PAGES_PER_BLOCK(fs) - SPIFFS_OBJ_LOOKUP_PAGES(fs)))

static s32_t free_pages(spiffs *fs)
{
    return ENTRIES(fs) * (s32_t)(fs->block_count - 2) - (s32_t)fs->stats_p_allocated - (s32_t)fs->stats_p_deleted;
}

/* The index pages a move of block bix writes: one for each file, and part of
   a file, with data in it. ids is the block's lookup, still in fs->lu_work. */
static s32_t indexes(spiffs *fs, spiffs_block_ix bix, const spiffs_obj_id *ids, int *count)
{
    spiffs_obj_id id[16];
    spiffs_span_ix part[16];
    int n = 0;
    for (int e = 0; e < ENTRIES(fs) && n < 16 && ids[e] != SPIFFS_OBJ_ID_FREE; e++) {
        if (ids[e] == SPIFFS_OBJ_ID_DELETED || (ids[e] & SPIFFS_OBJ_ID_IX_FLAG)) continue;
        spiffs_page_header h;
        const s32_t res = _spiffs_rd(fs, SPIFFS_OP_T_OBJ_LU2 | SPIFFS_OP_C_READ, 0,
                                     SPIFFS_PAGE_TO_PADDR(fs, SPIFFS_OBJ_LOOKUP_ENTRY_TO_PIX(fs, bix, e)),
                                     sizeof(h), (u8_t *)&h);
        SPIFFS_CHECK_RES(res);
        const spiffs_span_ix p = SPIFFS_OBJ_IX_ENTRY_SPAN_IX(fs, h.span_ix);
        int i = 0;
        while (i < n && (id[i] != ids[e] || part[i] != p)) i++;
        if (i == n) { id[n] = ids[e]; part[n++] = p; }
    }
    *count = n;
    return SPIFFS_OK;
}

/* The block that gives back most. *gain 0: none gives anything. */
static s32_t best_block(spiffs *fs, spiffs_block_ix *best, int *gain)
{
    const spiffs_obj_id *ids = (const spiffs_obj_id *)fs->lu_work;
    int top = 0;
    spiffs_obj_id top_age = 0;
    *gain = 0;
    for (spiffs_block_ix b = 0; b < fs->block_count; b++) {
        /* The lookup fits its one page here: 4 KB blocks of 256-byte pages. */
        s32_t res = _spiffs_rd(fs, SPIFFS_OP_T_OBJ_LU | SPIFFS_OP_C_READ, 0, SPIFFS_BLOCK_TO_PADDR(fs, b),
                               SPIFFS_CFG_LOG_PAGE_SZ(fs), fs->lu_work);
        SPIFFS_CHECK_RES(res);
        int gone = 0, used = 0, data = 0;
        for (int e = 0; e < ENTRIES(fs) && ids[e] != SPIFFS_OBJ_ID_FREE; e++) {
            if (ids[e] == SPIFFS_OBJ_ID_DELETED) gone++;
            else { used++; data += !(ids[e] & SPIFFS_OBJ_ID_IX_FLAG); }
        }
        int win = gone - (data > 0);
        if (win <= 0 || win * 16 - used < top) continue;    /* at best */
        if (data > 1) {
            int n;
            res = indexes(fs, b, ids, &n);
            SPIFFS_CHECK_RES(res);
            win = gone - n;
        }
        const int score = win * 16 - used;
        if (win <= 0 || score < top) continue;
        spiffs_obj_id erased;
        res = _spiffs_rd(fs, SPIFFS_OP_T_OBJ_LU2 | SPIFFS_OP_C_READ, 0, SPIFFS_ERASE_COUNT_PADDR(fs, b),
                         sizeof(erased), (u8_t *)&erased);
        SPIFFS_CHECK_RES(res);
        const spiffs_obj_id age = fs->max_erase_count - erased;     /* wraps with the count */
        if (*gain && score == top && age <= top_age) continue;
        *best = b;
        *gain = win;
        top = score;
        top_age = age;
    }
    return SPIFFS_OK;
}

/* Frees the pages of every file whose first index page is gone or marked as
   deleted: without it no name leads to them. */
static s32_t free_strays(spiffs *fs)
{
    const spiffs_obj_id *ids = (const spiffs_obj_id *)fs->lu_work;
    u8_t *named = calloc(1, 0x8000 / 8);
    s32_t res = named ? SPIFFS_OK : 1;
    for (int pass = 0; pass < 2 && res == SPIFFS_OK; pass++)
        for (spiffs_block_ix b = 0; b < fs->block_count && res == SPIFFS_OK; b++) {
            res = _spiffs_rd(fs, SPIFFS_OP_T_OBJ_LU | SPIFFS_OP_C_READ, 0, SPIFFS_BLOCK_TO_PADDR(fs, b),
                             SPIFFS_CFG_LOG_PAGE_SZ(fs), fs->lu_work);
            for (int e = 0; e < ENTRIES(fs) && res == SPIFFS_OK && ids[e] != SPIFFS_OBJ_ID_FREE; e++) {
                const spiffs_page_ix pix = SPIFFS_OBJ_LOOKUP_ENTRY_TO_PIX(fs, b, e);
                const spiffs_obj_id id = ids[e] & ~SPIFFS_OBJ_ID_IX_FLAG;
                if (ids[e] == SPIFFS_OBJ_ID_DELETED) continue;
                if (pass) {
                    if (!(named[id >> 3] & 1 << (id & 7))) res = spiffs_page_delete(fs, pix);
                } else if (ids[e] & SPIFFS_OBJ_ID_IX_FLAG) {
                    spiffs_page_header h;
                    res = _spiffs_rd(fs, SPIFFS_OP_T_OBJ_LU2 | SPIFFS_OP_C_READ, 0, SPIFFS_PAGE_TO_PADDR(fs, pix),
                                     sizeof(h), (u8_t *)&h);
                    const u8_t live = SPIFFS_PH_FLAG_DELET | SPIFFS_PH_FLAG_IXDELE;
                    if (!h.span_ix && (h.flags & (live | SPIFFS_PH_FLAG_FINAL)) == live) named[id >> 3] |= 1 << (id & 7);
                }
            }
        }
    free(named);
    return res < 0 ? res : SPIFFS_OK;
}

/* Blocks cleaned since boot: a caller that asks again and again stops once
   this stands still (ls_mod.c). */
static unsigned s_cleaned;
static bool s_swept;
unsigned ls_spiffs_cleaned(void);
unsigned ls_spiffs_cleaned(void) { return s_cleaned; }

s32_t ls_spiffs_gc_check(spiffs *fs, u32_t len);
s32_t ls_spiffs_gc_check(spiffs *fs, u32_t len)
{
    const s32_t need = (s32_t)((len + SPIFFS_DATA_PAGE_SIZE(fs) - 1) / SPIFFS_DATA_PAGE_SIZE(fs));
    s32_t res = SPIFFS_OK;
    if (!s_swept && (fs->free_blocks <= 3 || need > free_pages(fs))) {
        s_swept = true;
        res = free_strays(fs);
        SPIFFS_CHECK_RES(res);
    }
    if (need > free_pages(fs) + (s32_t)fs->stats_p_deleted) return SPIFFS_ERR_FULL;
    for (int i = 0; i < SPIFFS_GC_MAX_RUNS && (fs->free_blocks <= 3 || need > free_pages(fs)); i++) {
        spiffs_block_ix b = 0;
        int gain;
        res = best_block(fs, &b, &gain);
        SPIFFS_CHECK_RES(res);
        if (!gain) break;
        fs->cleaning = 1;
        res = spiffs_gc_clean(fs, b);
        fs->cleaning = 0;
        SPIFFS_CHECK_RES(res);
        res = spiffs_gc_erase_page_stats(fs, b);
        SPIFFS_CHECK_RES(res);
        res = spiffs_erase_block(fs, b);
        SPIFFS_CHECK_RES(res);
        s_cleaned++;
        for (u32_t p = 0; p < SPIFFS_PAGES_PER_BLOCK(fs); p++)
            spiffs_cache_drop_page(fs, SPIFFS_PAGE_FOR_BLOCK(fs, b) + p);
    }
    return need > free_pages(fs) ? SPIFFS_ERR_FULL : SPIFFS_OK;
}
