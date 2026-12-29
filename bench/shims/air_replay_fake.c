/* A test of the screens has no card and no decoder: no log is recorded or played. */
#include "adsb_app.h"
#include "air_tape.h"
#include <string.h>

void air_tape_want(bool on) { (void)on; }
void air_tape_status(air_tape_status_t *out) { memset(out, 0, sizeof(*out)); }
void air_replay_status(air_replay_status_t *out) { memset(out, 0, sizeof(*out)); }
void air_replay_skip(uint32_t ms) { (void)ms; }
bool adsb_replay_start(const char *path) { (void)path; return false; }
void adsb_replay_stop(void) { }
bool adsb_replay_wanted(void) { return false; }
