/* TUNE a marked frequency: stay HERE, or open it in the app that can do most
   with it. One list for FALLS, SWEEP and any other picture with a mark.

   Which app a mode belongs to and how it is told the frequency is FREQS'
   business (ls_freq_route, ls_freqs_tune); this adds what is worth offering
   for a bare number, the order, and the choice kept for each band. */
#ifndef LS_TUNE_TO_H
#define LS_TUNE_TO_H

#include <stdbool.h>
#include <stdint.h>
#include "ls_radio_select.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_TUNE_TO_MAX 16
#define LS_TUNE_TO_DISSECT "dissect"     /* LAP_DISSECT_ID, without the SDK header */
typedef struct {
    char    label[12], detail[16];      /* what a tray key has room for */
    char    id[12];                      /* "fm:NFM": kept as this band's last choice */
    char    app[12];
    uint8_t kind, mode;
    bool    busy;                        /* its radio is held by something else: `why` says what */
    char    why[40];
} ls_tune_to_t;

/* What can really take `hz` on this board now, likely ones for the band first
   and `last` (an id, or "") before them. `heard` is the radio with the mark. */
int  ls_tune_to_list(uint32_t hz, ls_rsel_radio_t heard, const char *last, ls_tune_to_t *out, int max);
/* Open it there. False with a sentence in `msg`. BACK from the app returns to
   the screen this was called on. */
bool ls_tune_to_run(const ls_tune_to_t *t, uint32_t hz, ls_rsel_radio_t heard, char *msg, int n);

/* The list itself, in the tray under the picture. `here` gets the frequency
   for the first line; `said` a sentence when an app refused. */
void ls_tune_to_open(uint32_t hz, ls_rsel_radio_t heard, const char *here_name,
                     void (*here)(uint32_t hz), void (*said)(const char *text));

#ifdef __cplusplus
}
#endif
#endif
