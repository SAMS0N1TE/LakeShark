/* C6 PROOF's look at a C6's flash, over the files we ship for it. */
#include "ls_test.h"
#include "../../c6_setup/main/c6_inspect.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FLASH (4u * 1024u * 1024u)
static uint8_t *F;
static char said[8000];
static uint32_t fail_from = UINT32_MAX;

static bool rd(void *c, uint32_t at, void *out, uint32_t n)
{
    (void)c;
    if (at + n > FLASH || at + n > fail_from) return false;
    memcpy(out, F + at, n);
    return true;
}
/* Stands in for the hash: length and a sum are enough to see which bytes. */
static bool sha(void *c, uint32_t at, uint32_t n, char hex[65])
{
    (void)c;
    if (at + n > FLASH || at + n > fail_from) return false;
    uint32_t s = 0;
    for (uint32_t i = 0; i < n; i++) s = s * 31 + F[at + i];
    snprintf(hex, 65, "%08x", (unsigned)s);
    return true;
}
static void line(void *c, const char *t) { (void)c; strcat(said, t); strcat(said, "\n"); }
static const c6_inspect_t IO = {.read = rd, .sha256 = sha, .line = line};

static uint32_t put(const char *file, uint32_t at)
{
    char p[512];
    snprintf(p, sizeof(p), "%s/%s", LS_C6_FIRMWARE_DIR, file);
    FILE *f = fopen(p, "rb");
    if (!f) { ls_fail(__FILE__, __LINE__, "no %s", p); return 0; }
    const uint32_t n = (uint32_t)fread(F + at, 1, FLASH - at, f);
    fclose(f);
    return n;
}
static void erase(void)
{
    if (!F) F = malloc(FLASH);
    memset(F, 0xff, FLASH);
    said[0] = 0;
    fail_from = UINT32_MAX;
}

LS_CASE(our_own_layout_reads_with_exact_lengths)
{
    erase();
    const uint32_t boot = put("bootloader.bin", 0);
    put("partition-table.bin", 0x8000);
    put("ota_data_initial.bin", 0xd000);
    const uint32_t app = put("network_adapter.bin", 0x10000);
    LS_CHECK(boot > 20000 && app > 1000000);
    LS_EQ_INT(c6_image_len(&IO, 0, 0x8000), boot);
    LS_EQ_INT(c6_image_len(&IO, 0x10000, 0x1e0000), app);
    LS_CHECK(c6_inspect(&IO, FLASH));
    LS_CHECK(strstr(said, "partition table"));
    LS_CHECK(strstr(said, "ota_0            0x010000"));
    LS_CHECK(strstr(said, "network_adapter "));
    LS_CHECK(strstr(said, "ota_1") && strstr(said, "no image"));
    LS_CHECK(strstr(said, "otadata"));
    ls_note("\n%s", said);
    F[0x8000+4*32+6]--; /* overlapping slots */
    LS_CHECK(!c6_inspect(&IO, FLASH));
}

LS_CASE(an_empty_or_strange_flash_is_told_not_guessed)
{
    erase();
    LS_CHECK(!c6_inspect(&IO, FLASH));
    LS_CHECK(strstr(said, "no partition table"));
    /* entries that point outside, a segment longer than its room */
    erase();
    const uint8_t e[32] = {0xaa, 0x50, 0, 0x10, 0, 0, 0x3f, 0, 0, 0, 0x20, 0, 'b', 'a', 'd'};
    memcpy(F + 0x8000, e, 32);
    LS_CHECK(!c6_inspect(&IO, FLASH));
    LS_CHECK(strstr(said, "outside the flash"));
    memset(F, 0, 40);
    F[0] = 0xE9; F[1] = 1; F[28] = 0xf0; F[29] = F[30] = F[31] = 0xff;
    LS_EQ_INT(c6_image_len(&IO, 0, 0x8000), 0);
    F[1] = 200;
    LS_EQ_INT(c6_image_len(&IO, 0, 0x8000), 0);
}

LS_CASE(a_read_that_fails_is_not_a_yes)
{
    erase();
    put("bootloader.bin", 0);
    put("partition-table.bin", 0x8000);
    put("network_adapter.bin", 0x10000);
    fail_from = 0x90000;
    LS_CHECK(!c6_inspect(&IO, FLASH));
    LS_CHECK(strstr(said, "READ FAILED"));
}

#include "../../c6_setup/main/c6_recovery.h"
LS_CASE(repair_can_only_target_the_other_app)
{
    const uint32_t n=1212672;
    LS_EQ_INT(c6_recovery_target(true,true,true,false,n),0x1f0000);
    LS_EQ_INT(c6_recovery_target(true,true,false,true,n),0x10000);
    LS_EQ_INT(c6_recovery_target(true,true,true,true,n),0);
    LS_CHECK(c6_recovery_target(true,true,false,false,n)==UINT32_MAX);
    LS_CHECK(c6_recovery_target(true,false,true,false,n)==UINT32_MAX);
    LS_CHECK(c6_recovery_target(false,true,false,true,n)==UINT32_MAX);
    LS_CHECK(c6_recovery_target(true,true,false,true,0x1e0001)==UINT32_MAX);
}
