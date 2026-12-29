/* What is on a C6's flash, by reading only. No driver in here: the PC test
   runs it over the files in c6_firmware/ (bench/tests/test_c6_inspect.c). */
#ifndef C6_INSPECT_H
#define C6_INSPECT_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    void *ctx;
    bool (*read)(void *, uint32_t at, void *out, uint32_t n);
    bool (*sha256)(void *, uint32_t at, uint32_t n, char hex[65]);
    void (*line)(void *, const char *text);
} c6_inspect_t;

/* Length of the application or bootloader image at `at`, with its checksum
   and hash; 0: there is none that fits into room. */
uint32_t c6_image_len(const c6_inspect_t *io, uint32_t at, uint32_t room);
/* One line for each area. false on a read error, a different layout or no bootable candidate. */
bool c6_inspect(const c6_inspect_t *io, uint32_t flash_bytes);
#endif
