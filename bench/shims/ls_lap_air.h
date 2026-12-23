#pragma once
#include <stdbool.h>
#include <stdint.h>
bool ls_lap_air_open(const char *spec);           /* "" takes it off; false: not a recording */
void ls_lap_air_seek(double seconds);
/* n pairs as the app's receiver hears them; -1: no recording, 1: it began again.
   With n 0: whether this frame's are still to be heard, -2 when they were. */
int ls_lap_air_fill(int16_t *out, uint64_t center, uint32_t rate, uint32_t n);
void ls_lap_air_frame(void);
void ls_lap_air_say(void);
