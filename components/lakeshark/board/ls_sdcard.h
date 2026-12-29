/* The SD card, mounted from this board's own pins. */

#ifndef LS_SDCARD_H
#define LS_SDCARD_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LS_SDCARD_MOUNT "/sdcard"

esp_err_t ls_sdcard_mount(void);
/* First mount only. Progress means a completed data transfer. */
esp_err_t ls_sdcard_mount_boot(void (*progress)(void));
void      ls_sdcard_unmount(void);

bool ls_sdcard_mounted(void);
/* Restart once without mounting the card (release checks of the no-card
   paths); a reset or power cycle mounts it again. */
void ls_sdcard_nocard_restart(void);
bool ls_sdcard_nocard(void);

/* Capacity and free space in bytes, both zero when nothing is mounted.
   Cheap enough to call from a diagnostics screen, not from a frame. */
bool ls_sdcard_size(uint64_t *total, uint64_t *free_bytes);
/* Bounded read-only media and space check; run outside the UI task. */
esp_err_t ls_sdcard_check(uint64_t *total, uint64_t *free_bytes);

const char *ls_sdcard_name(void);

/* FATFS's own path ("N:/x") for a path under LS_SDCARD_MOUNT, so a walk can
   use f_readdir, which carries each file's size, instead of a stat (a
   directory search) per file. False when nothing is mounted. */
bool ls_sdcard_ff_path(const char *path, char *out, size_t n);

void ls_sdcard_diagnostics(void);

#ifdef __cplusplus
}
#endif

#endif /* LS_SDCARD_H */
