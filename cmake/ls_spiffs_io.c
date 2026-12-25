/* App storage: how SPIFFS reaches the flash (cmake/ls_spiffs_tune.cmake puts
   these in place of the SDK's spiffs_api_read and spiffs_api_write).

   SPIFFS looks things up by reading one 256-byte page in every 4 KB block:
   1024 reads to pick a block to clean, as many to find a file by name. Each
   esp_partition_read stops the cache and the other core, about 150 us, so a
   cleaned block cost 235 ms of which the erase was 45. Read through the
   mapped flash they cost a copy. The SDK drops the mapped pages from the
   cache after every write and erase, before the next read can run.

   A write from PSRAM goes out 32 bytes at a time, each with the cache
   stopped. Copied here first, a page is one write. */
#include <string.h>
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_partition.h"
#include "spiffs_api.h"

static const esp_partition_t *s_part;   /* the first one mounted; any other reads as before */
static const uint8_t *s_map;            /* NULL: it could not be mapped */

s32_t ls_spiffs_read(spiffs *fs, uint32_t addr, uint32_t size, uint8_t *dst)
{
    const esp_partition_t *p = ((esp_spiffs_t *)fs->user_data)->partition;
    if (!s_part) {
        esp_partition_mmap_handle_t h;
        const void *at = NULL;
        s_part = p;
        if (esp_partition_mmap(p, 0, p->size, ESP_PARTITION_MMAP_DATA, &at, &h) == ESP_OK) s_map = at;
        else ESP_LOGW("spiffs", "%s is not mapped: slower", p->label);
    }
    if (p == s_part && s_map && addr <= p->size && size <= p->size - addr) {
        memcpy(dst, s_map + addr, size);
        return 0;
    }
    return spiffs_api_read(fs, addr, size, dst);
}

/* Its own frame, on the way of a data page only: the deep calls of a
   clean-up never pass here with it. */
static s32_t __attribute__((noinline)) from_psram(spiffs *fs, uint32_t addr, uint32_t size, const uint8_t *src)
{
    uint8_t page[256];
    while (size) {
        const uint32_t n = size < sizeof(page) ? size : sizeof(page);
        memcpy(page, src, n);
        const s32_t e = spiffs_api_write(fs, addr, n, page);
        if (e) return e;
        addr += n; src += n; size -= n;
    }
    return 0;
}

s32_t ls_spiffs_write(spiffs *fs, uint32_t addr, uint32_t size, uint8_t *src)
{
    return esp_ptr_in_dram(src) ? spiffs_api_write(fs, addr, size, src) : from_psram(fs, addr, size, src);
}
