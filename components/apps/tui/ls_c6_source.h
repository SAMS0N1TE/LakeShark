/* The C6 behind the shared waterfall: ls_wf_source calls this through its ops
   table, so header, mark, zoom, colours, hold and split are the ones every
   other radio has. Wi-Fi and Bluetooth stop while it listens; asking first is
   the screen's part. */
#ifndef LS_C6_SOURCE_H
#define LS_C6_SOURCE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Whether this board's C6 can do it at all. */
bool ls_c6_source_fitted(void);
void ls_c6_source_register(bool on);

/* The gain table step asked for, -1 for AUTO, and the one the last look had. */
int  ls_c6_source_gain(void);
int  ls_c6_source_applied(void);
void ls_c6_source_set_gain(int step);

/* "3 looks of 205 us, a row every 21 ms". Empty before the first row. */
void ls_c6_source_says(char *out, int n);

#ifdef __cplusplus
}
#endif
#endif
