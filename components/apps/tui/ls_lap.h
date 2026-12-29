/* Native SD app host. One shared screen, bounded resident ELFs, no layout policy.
 * Callbacks run ONLY on the existing 6144-byte TUI task stack (never an ISR).
 * ls_lap_stack_unused() reports the minimum sampled FreeRTOS headroom in bytes.
 * Budget apps to <=1024 bytes of callback-local stack until measured on board;
 * firmware/router/libc share the remainder. No TUI stack increase is made.
 * Load, relocation, signature checking and data flush use the lap_io worker.
 */
#ifndef LS_LAP_H
#define LS_LAP_H
#include "ls_lap_manifest.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Store and card apps a board carries at once. 3.4.0: 96 (was 48; a board
   with most of the store installed was at 28 and climbing). */
#define LS_LAP_MAX_APPS 96
typedef enum { LS_LAP_IDLE, LS_LAP_LOADING, LS_LAP_RUNNING, LS_LAP_FAILED } ls_lap_state_t;
typedef struct {
    ls_lap_state_t state;
    const char *id;
    const char *reason;
    bool needs_confirmation, is_signed, signature_checked;
} ls_lap_status_t;
typedef struct {
    lap_app_t manifest;
    char path[192];
    size_t size;
    bool is_signed, needs_confirmation, installed;
    bool signature_present,
        signature_checked; /* pending until open/probe; never label pending as trusted */
    uint8_t sha256[32];
    bool has_icon_px;                       /* LAP_ICON_PX: colour dots, 0xFF clear */
    uint8_t group;                          /* LAP_GROUP: the HOME tab, 0 undeclared */
    bool saver;                             /* LAP_SCREENSAVER: offered as the screensaver */
    uint8_t icon_px[LAP_PX_H][LAP_PX_W];
} ls_lap_info_t;
int ls_lap_scan_file(const char *path); /* boot scan, no execution */
/* Internal app storage: apps here need no card. Scanned before the card;
   when both hold the same id, the newer version is the one tile. */
#define LS_LAP_INTERNAL_DIR "/spiffs/apps"
int ls_lap_scan_internal(void);
/* Links a firmware module (ls_mod.c) with its own symbol resolver, sharing
   the app loader's link stack. `elf` is an esp_elf_t. 0 on success; on a
   failure `why` says what went wrong (loader error, link memory, timeout).
   After LS_LAP_LINK_LOST the link task is still at work somewhere: elf is
   empty, and data must never be freed. */
#define LS_LAP_LINK_LOST (-1000)
int ls_lap_link_module(void *elf, const uint8_t *data, uintptr_t (*resolver)(const char *), char *why,
                       size_t cap);
/* The memory links run on, kept between them: full of the last link's
   addresses, which mean nothing (ls_mod_refs.h). */
void ls_lap_link_stack(const void **at, size_t *size);
/* Bytes of the link stack the last link never touched. */
unsigned ls_lap_link_spare(void);
/* Worker/console only: stream SHA256 + verify signature without executing code. */
bool ls_lap_inspect_file(const char *path, ls_lap_info_t *out, char *why, size_t cap);
const char *ls_lap_last_error(void);
const ls_lap_info_t *ls_lap_at(int index);
const ls_lap_info_t *ls_lap_by_id(const char *id);
const char (*ls_lap_icon_art(const char *id))[LAP_ICON_W + 1];
const ls_lap_status_t *ls_lap_status(void);
/* An app that may receive is on the screen, or a background one searches for
   cells: whatever keeps a receiver busy by itself steps aside. Any task. */
bool ls_lap_wants_receiver(void);
const char *ls_lap_last_crash(void);
/* Explicit UI confirmation; the UI supplies its own tap/ask screen. */
bool ls_lap_confirm(const char *id);
/* Screen task. True when the app opens now without a question (see ls_lap.c). */
bool ls_lap_unattended_ok(const char *id);
bool ls_lap_is_open(const char *id);
unsigned ls_lap_stack_unused(void); /* zero means not measured yet */
void ls_lap_presented(void);        /* UI task, after drawing the successor */
void ls_lap_poll(void);             /* TUI task, before router draw, also after leaving */
void ls_lap_console_register(void);
bool ls_lap_start_worker(void); /* backend worker, PSRAM stack; no app code */
void ls_lap_reserve_link_memory(bool early); /* boot: early from LP RAM, then after the console: the 2 KB app-link stack */
/* Console worker transaction fence. Acquiring fails while the target native app is open. NULL
 * targets all apps. publish is applied by poll on the TUI task; disk changes survive a stopped UI.
 */
bool ls_lap_catalog_busy(void);
bool ls_lap_maintenance_begin(const char *id);
void ls_lap_maintenance_end(void);
bool ls_lap_publish(const ls_lap_info_t *info);
void ls_lap_console_expire(void); /* lap_io worker only */
/* Any task but the UI's: the file at src (size bytes, expected SHA-256) is
 * checked as `app put` checks an upload and renamed to dest; need_signed
 * refuses a file no store key signed. HOME picks it up on the next poll. */
bool ls_lap_install_file(const char *src, const char *dest, size_t size, const uint8_t sha256[32],
                         bool need_signed, char *why, size_t cap);
/* `app rm`: true when the file is gone (why may still say a detail). */
bool ls_lap_remove(const char *id, bool data, char *why, size_t cap);
#ifdef __cplusplus
}
#endif
#endif
