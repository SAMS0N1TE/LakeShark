/* Every page heard since the start, further back than the receiver's own ring
   of sixteen: when, for whom, how it was sent and the whole text. Whatever
   receives pages (the SDR, the LoRa chip) is read from the UI task. */
#ifndef LS_PAGER_LOG_H
#define LS_PAGER_LOG_H

#include "apps/fm/fm_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_PAGER_MAX 200

typedef struct {
    fm_page_t p;
    uint16_t serial;            /* one per page, 1.. ; what a list holds on to */
} ls_pager_page_t;

/* Copy what is new out of a ring of `n` pages, 0 the newest. */
void ls_pager_take(int n, const fm_page_t *(*at)(int));
int ls_pager_count(void);
const ls_pager_page_t *ls_pager_at(int back);     /* 0 the newest; NULL past the end */
uint32_t ls_pager_total(void);                    /* heard since the start           */
void ls_pager_clear(void);

#ifdef __cplusplus
}
#endif
#endif
