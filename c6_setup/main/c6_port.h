/* The way from the P4 to the C6's ROM, for C6 SETUP and the read-only proof:
   power and reset, the BOOT line where the board has one, SDIO. */
#ifndef C6_PORT_H
#define C6_PORT_H
#include <stdbool.h>
#include "esp_loader.h"

/* Rails, expander. false: this is not the board the image is for. */
bool c6_port_begin(void);
extern const bool c6_port_boot_wired;    /* false: a person holds the C6's BOOT button */
extern const char c6_port_board[];

/* Restarts the C6 in download mode and loads the helper into its RAM. The
   helper's answer, and only that, shows the ROM was listening: the chip id
   comes from the SDIO block, which answers under normal firmware as well.
   Writes no flash. */
bool c6_port_connect(void);
esp_loader_t *c6_port_loader(void);
esp_loader_error_t c6_port_error(void);
const char *c6_port_got_to(void);        /* how far the last connect came */
void c6_port_close(void);
/* A normal start of the C6: BOOT let go, off, on, every line released. */
void c6_port_run(void);
/* After c6_port_run: does the C6 answer on SDIO, without another reset? */
bool c6_port_answers(void);
#endif
