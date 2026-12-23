/* Bounded, allocation-free ELF32/LAP metadata and loader preflight. No ESP dependencies. */
#ifndef LS_LAP_MANIFEST_H
#define LS_LAP_MANIFEST_H
#include "../../../app-sdk/include/lakeshark_app.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define LS_LAP_MAX_BYTES (512u * 1024u)
#define LS_LAP_MANIFEST_BYTES 198u
/* The whole lap_app_t on the RV32 target: manifest, five callbacks, radio. */
#define LS_LAP_DESCRIPTOR_BYTES 228u
#define LS_LAP_MAX_MEMORY (4u * 1024u * 1024u)
/* What this firmware runs: every 1.x app up to 1.3, and 2.x up to 2.18. */
#define LS_LAP_API1_MINOR 3u
#define LS_LAP_API2_MINOR 18u
#define LS_LAP_CAPS_API2 (LAP_CAP_NETWORK | LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX)
#define LS_LAP_CAPS_API26 (LS_LAP_CAPS_API24 | LAP_CAP_HID_DEVICE)
#define LS_LAP_CAPS_API24 (LS_LAP_CAPS_API21 | LAP_CAP_MIC)
#define LS_LAP_CAPS_API21 (LS_LAP_CAPS_API2 | LAP_CAP_SERVICE)   /* a 2.0 manifest cannot claim SERVICE */
/* Return exactly n bytes or false. The parser never requests outside [0,size). */
typedef bool (*ls_lap_read_fn)(void *ctx, size_t offset, void *out, size_t n);
typedef struct {
    ls_lap_read_fn read;
    void *ctx;
    size_t size;
} ls_lap_reader_t;
/* out is unchanged on failure; callbacks are always zero, including on a 64-bit host. */
bool ls_lap_manifest_read(const ls_lap_reader_t *r, lap_app_t *out, char *why, size_t cap);
bool ls_lap_manifest(const void *bytes, size_t size, lap_app_t *out, char *why, size_t cap);
/* Full loader preflight: symbol/string indices, mapped entry and relocation writes.
 * Metadata scans need only manifest_read; call preflight before esp_elf_relocate. */
bool ls_lap_preflight(const void *bytes, size_t size, char *why, size_t cap);
typedef uintptr_t (*ls_lap_resolve_fn)(const char *name);
bool ls_lap_preflight_resolved(const void *bytes, size_t size, ls_lap_resolve_fn resolve, char *why,
                               size_t cap);
/* The same checks for a firmware module (ls_mod.c: no manifest, up to 1 MB);
 * a bad relocation is named by type, offset and section in `why`. */
#define LS_MOD_MAX_ELF_BYTES (1024u * 1024u)
bool ls_lap_preflight_module(const void *bytes, size_t size, ls_lap_resolve_fn resolve, char *why, size_t cap);
/* Shared SD name policy: ASCII, no leading dot or '..', 1..max characters (max<=48). */
bool ls_lap_plain_name(const char *name, size_t max);
bool ls_lap_name_equal(const char *a, const char *b); /* FAT ASCII case folding */
bool ls_lap_fields_valid(const lap_app_t *app, char *why, size_t cap);
/* The optional .lap_icon section (LAP_ICON_PX) as colours 0-15, 0xFF clear.
   False when the app has none or it is malformed; out is then all clear.
   Call after ls_lap_manifest_read accepted the same reader. */
bool ls_lap_icon_read(const ls_lap_reader_t *r, uint8_t out[LAP_PX_H][LAP_PX_W]);
/* The optional .lap_group section (LAP_GROUP): LAP_GROUP_*, or 0 when the
   app has none or it is malformed. */
uint8_t ls_lap_group_read(const ls_lap_reader_t *r);
/* The optional .lap_saver section (LAP_SCREENSAVER): true when the app
   says it is a screensaver. */
bool ls_lap_saver_read(const ls_lap_reader_t *r);
/* The optional .lap_pins section (LAP_PINS): the pin-map roles the app
   needs, space separated, into out (61 bytes); false without one. */
bool ls_lap_pins_read(const ls_lap_reader_t *r, char out[sizeof(((lap_pins_t *)0)->roles) + 1]);
#endif
