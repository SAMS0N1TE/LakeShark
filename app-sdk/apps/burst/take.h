/* The last second of I/Q, so that a transmission is still there when it has
 * been recognised, and a recording of it on the card in the board's own format
 * (LSR2, docs/RADIO_IO.md): DISSECT > IMPORT opens it. */
#ifndef TAKE_H
#define TAKE_H
#include <stdbool.h>
#include <stdint.h>

void take_start(uint32_t rate, uint32_t hz);            /* a new stream; what was grabbed stays */
void take_end(void);                                    /* gives the memory back */
/* Where the next samples go: read up to *pairs there (it may be made less), then
   say with take_put how many came and the first one's number. NULL without memory. */
int16_t *take_room(int *pairs);
void take_put(int pairs, uint64_t first);
/* Keep pairs from sample `first` on. False when that is not in memory any more. */
bool take_grab(int64_t first, uint32_t pairs, int id);
int  take_id(void);                                     /* whose it is, 0 for none */
bool take_save(const char *name);                       /* apps_data/burst/<name>; false when nothing is held or one is being written */
/* Every frame: 0 idle, 1 writing, 2 once when it is on the card, <0 once when that failed. */
int  take_work(void);
#endif
