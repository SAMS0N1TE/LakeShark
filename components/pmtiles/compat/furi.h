/* Enough of the Flipper's furi API for ZeroMesh's PMTiles reader.

   The reader is vendored byte-identical from ZeroMesh so it can be re-synced
   with a file copy, which means the environment moves rather than the code.
   Its whole dependency on the Flipper is a logger and a way to get at
   storage; both are one line here.

   This is the same arrangement components/meshcore/compat/ uses for the
   Arduino API, and for the same reason: a shim is reviewable and a fork is
   not. */
#ifndef LS_PMTILES_COMPAT_FURI_H
#define LS_PMTILES_COMPAT_FURI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#define FURI_LOG_E(tag, ...) ESP_LOGE(tag, __VA_ARGS__)
#define FURI_LOG_W(tag, ...) ESP_LOGW(tag, __VA_ARGS__)
#define FURI_LOG_I(tag, ...) ESP_LOGI(tag, __VA_ARGS__)
#define FURI_LOG_D(tag, ...) ESP_LOGD(tag, __VA_ARGS__)
#else
#define FURI_LOG_E(tag, ...) ((void)0)
#define FURI_LOG_W(tag, ...) ((void)0)
#define FURI_LOG_I(tag, ...) ((void)0)
#define FURI_LOG_D(tag, ...) ((void)0)
#endif

#ifdef PMTILES_NODE
#include "esp_heap_caps.h"
/* Keep directory allocations out of the radio's internal heap. malloc is
   only used here by the vendored reader. libc free handles both heaps. */
#define malloc(size) heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#endif

/* On the Flipper a Storage is a service you take a handle to. Here the
   filesystem is already mounted and stdio reaches it, so the record is a
   token: opening it yields a non-NULL pointer the reader only ever passes
   back to storage_file_alloc. */
#define RECORD_STORAGE "storage"

typedef struct Storage Storage;

static inline Storage *furi_record_open(const char *name)
{
    (void)name;
    /* A fixed non-NULL token. The reader checks it for NULL and otherwise
       treats it as opaque, so there is nothing to allocate. */
    static int token;
    return (Storage *)&token;
}

static inline void furi_record_close(const char *name) { (void)name; }

#endif
