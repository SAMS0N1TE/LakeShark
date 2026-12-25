/* The receiver's memories: a frequency with the mode and filter it was heard
   in, and a name of eight letters. They live in the board's own settings, so
   they are there with no card in it; FREQS is the library, this is the row of
   buttons. */
#ifndef FM_MEMORY_H
#define FM_MEMORY_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define FM_MEMORIES    12
#define FM_MEMORY_NAME 8

typedef struct {
    uint32_t hz;                       /* 0: empty */
    uint8_t  rx;                       /* fm_rx_mode_t */
    uint8_t  filter;                   /* index, fm_rx_filter_at */
    uint8_t  cw_lower;
    char     name[FM_MEMORY_NAME + 1];
} fm_memory_t;

/* One memory as the two words the settings hold. Unpack answers false, and
   an empty memory, for words this firmware did not write. */
void fm_memory_pack(const fm_memory_t *m, uint64_t w[2]);
bool fm_memory_unpack(const uint64_t w[2], fm_memory_t *m);

/* 0..FM_MEMORIES-1; NULL past the end. Never NULL for an empty one. */
const fm_memory_t *fm_memory_at(int i);
/* Keep `m` in slot i, or with NULL empty it. */
void fm_memory_set(int i, const fm_memory_t *m);
/* The memory on this frequency, or the first empty one (hz 0); -1 for none. */
int  fm_memory_find(uint32_t hz);
int  fm_memory_count(void);

#ifdef __cplusplus
}
#endif
#endif
