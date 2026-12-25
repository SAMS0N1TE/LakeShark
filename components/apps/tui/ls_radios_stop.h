/* Who holds a radio, and the way to have it back (ls_radios_stop.c). */
#ifndef LS_RADIOS_STOP_H
#define LS_RADIOS_STOP_H

#include <stdbool.h>
#include <stddef.h>

/* The app behind an endpoint's owner name; false when it is not one that can
   be switched off. */
bool ls_radios_who(const char *owner, const char **app);
/* Switches that app off, which frees the radio. */
bool ls_radios_stop(const char *owner, const char **app);
bool ls_radios_holder(const char *endpoint_id, char *app, size_t n);
void ls_radios_open(void);

#endif /* LS_RADIOS_STOP_H */
