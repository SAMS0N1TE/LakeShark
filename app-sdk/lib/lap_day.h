/* A day the way the board's owner writes it: "Oct 23" and weeks from Sunday on a
   board that uses miles, "23 Oct" and weeks from Monday on a metric one.

       char b[LAP_DAY_TEXT];
       lap_put_str(x, y, lap_day_text(b, sizeof(b), lap_day_today()), LAP_UI_DIM);

   A day is one number, 20261023, so days compare with < and one is four bytes on
   the card. 0 is no day: a board whose clock was never set. */
#ifndef LAP_DAY_H
#define LAP_DAY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_DAY_TEXT 8
bool lap_day_metric(void);              /* the board's units, asked once a second at most */
uint32_t lap_day_today(void);           /* 0: the clock is not set */
const char *lap_day_text(char *out, size_t cap, uint32_t day);      /* "" for no day */
const char *lap_day_write(char *out, size_t cap, uint32_t day, bool metric);   /* the same, told which way */

#ifdef __cplusplus
}
#endif
#endif
