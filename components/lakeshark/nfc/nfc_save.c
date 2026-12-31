/* What was read, as a Flipper .nfc file (format 4, as the Flipper Zero
   firmware's documentation/file_formats/NfcFileFormats.md describes it). */
#include "nfc_tags.h"
#include "ls_nfc_suite.h"
#include "esp_random.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32) && !defined(ESP_PLATFORM)
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif

#ifndef NFC_DIR
#define NFC_DIR "/sdcard/nfc"
#endif

static void hex(FILE *f, const char *key, const uint8_t *p, unsigned n)
{
    fprintf(f, "%s:", key);
    for (unsigned i = 0; i < n; i++) fprintf(f, " %02X", p[i]);
    fputc('\n', f);
}
static const char *type2_name(const nfct_card_t *c)
{
    static const struct { const char *ours, *file; } K[] = {
        {"NTAG213", "NTAG213"}, {"NTAG215", "NTAG215"}, {"NTAG216", "NTAG216"},
        {"Ultralight EV1", "Mifare Ultralight 11"}, {"Ultralight EV1 128", "Mifare Ultralight 21"}, {"looks like Ultralight", "Mifare Ultralight"}};
    for (unsigned i = 0; i < sizeof(K) / sizeof(K[0]); i++) if (!strcmp(c->tag.type, K[i].ours)) return K[i].file;
    return NULL;                        /* the format has no name for it: its number only */
}
static bool lite(const nfct_card_t *c) { return c->pmm[1] >= 0xf0 && c->pmm[1] <= 0xf2; }

static void write_card(FILE *f, const nfct_card_t *c)
{
    const ls_mixrf_tag_t *t = &c->tag;
    const char *t2 = c->family == NFCT_TYPE2 ? type2_name(c) : NULL;
    const char *what = t2 ? "NTAG/Ultralight" : c->tech == NFCT_A ? c->ats_len ? "ISO14443-4A" : "ISO14443-3A" :
        c->tech == NFCT_B ? c->proto[1] & 1 ? "ISO14443-4B" : "ISO14443-3B" : c->tech == NFCT_F ? "FeliCa" : "ISO15693-3";
    fprintf(f, "Filetype: Flipper NFC device\nVersion: 4\nDevice type: %s\n", what);
    uint8_t uid[10];
    /* an ISO 15693 number is written from its E0 on, the other way round than it is sent */
    for (unsigned i = 0; i < t->uid_len; i++) uid[i] = t->uid[c->tech == NFCT_V ? t->uid_len - 1 - i : i];
    hex(f, "UID", uid, t->uid_len);
    if (c->tech == NFCT_A) {
        fprintf(f, "ATQA: %02X %02X\nSAK: %02X\n", t->atqa >> 8, t->atqa & 255, t->sak);
        if (c->ats_len) {
            static const char *const K[] = {"TA(1)", "TB(1)", "TC(1)"};
            unsigned at = 2;
            if (c->ats_len > 1) hex(f, "T0", c->ats + 1, 1);
            for (int i = 0; i < 3; i++) if (c->ats_len > at && c->ats[1] & 0x10 << i) hex(f, K[i], c->ats + at++, 1);
            if (c->ats_len > at) hex(f, "T1...Tk", c->ats + at, c->ats_len - at);
        }
    } else if (c->tech == NFCT_B) {
        hex(f, "Application data", c->app, 4);
        hex(f, "Protocol info", c->proto, 3);
    } else if (c->tech == NFCT_F) {
        fputs("Data format version: 4\n", f);
        hex(f, "Manufacture id", t->uid, 8);
        hex(f, "Manufacture parameter", c->pmm, 8);
        fputs(lite(c) ? "Blocks total: 0\nBlocks read: 0\n" : "System found: 0\n", f);
    } else {
        fprintf(f, "DSFID: %02X\nAFI: %02X\nIC Reference: %02X\nLock DSFID: false\nLock AFI: false\n", c->dsfid, c->afi, c->icref);
        const unsigned n = c->unit ? c->have / c->unit : 0;
        if (n) {
            fprintf(f, "Block Count: %u\nBlock Size: %02X\n", n, c->unit);
            hex(f, "Data Content", c->mem, n * c->unit);
            fputs("Security Status:", f);
            for (unsigned i = 0; i < n; i++) fprintf(f, " %02X", c->locks[i & 255] & 1);
            fputc('\n', f);
        }
    }
    if (t2) {
        fprintf(f, "Data format version: 2\nNTAG/Ultralight type: %s\n", t2);
        hex(f, "Signature", c->signature, 32);
        hex(f, "Mifare version", c->version, 8);
        for (int i = 0; i < 3; i++) fprintf(f, "Counter %d: 0\nTearing %d: 00\n", i, i);
        fprintf(f, "Pages total: %u\nPages read: %u\n", c->units, c->pages_read);
        for (unsigned i = 0; i < c->units; i++) {
            char k[12];
            snprintf(k, sizeof(k), "Page %u", i);
            hex(f, k, c->mem + i * 4, 4);
        }
        fputs("Failed authentication attempts: 0\n", f);
    }
}
static FILE *fresh(char *path, size_t cap)
{
    mkdir(NFC_DIR, 0775);
    for (int i = 0; i < 4; i++) {
        uint32_t r;
        esp_fill_random(&r, sizeof(r));
        snprintf(path, cap, NFC_DIR "/tag-%08lx.nfc", (unsigned long)r);
        FILE *f = fopen(path, "wx");
        if (f || errno != EEXIST) return f;
    }
    return NULL;
}
static bool finish(FILE *f, const char *path, char *words, size_t cap)
{
    bool ok = !ferror(f);
    if (fclose(f)) ok = false;
    if (!ok) remove(path);
    if (ok) snprintf(words, cap, "Saved as %s", strrchr(path, '/') + 1);
    else snprintf(words, cap, "The card is full or gone, not saved");
    return ok;
}
bool nfct_save(char *words, size_t cap)
{
    const nfct_card_t *c = nfct_card();
    if (!c || !c->tech) { snprintf(words, cap, "Read a card first"); return false; }
    if (c->family == NFCT_PRIVATE) { snprintf(words, cap, "This kind of card is not saved"); return false; }
    char path[64];
    FILE *f = fresh(path, sizeof(path));
    if (!f) { snprintf(words, cap, "No SD card to save on"); return false; }
    write_card(f, c);
    return finish(f, path, words, cap);
}
/* The card workbench: a MIFARE Classic with what its keys opened, ?? for the rest. */
bool nfct_save_classic(char *words, size_t cap)
{
    static ls_nfc_suite_status_t s;
    ls_nfc_suite_snapshot(&s);
    const char *type = s.blocks == 64 ? "1K" : s.blocks == 256 ? "4K" : s.blocks == 20 ? "MINI" : NULL;
    if (s.busy || !type || !s.uid_len) { snprintf(words, cap, "Read a card first"); return false; }
    char path[64];
    FILE *f = fresh(path, sizeof(path));
    if (!f) { snprintf(words, cap, "No SD card to save on"); return false; }
    fputs("Filetype: Flipper NFC device\nVersion: 4\nDevice type: Mifare Classic\n", f);
    hex(f, "UID", s.uid, s.uid_len);
    fprintf(f, "ATQA: %02X %02X\nSAK: %02X\nMifare Classic type: %s\nData format version: 2\n", s.atqa >> 8, s.atqa & 255, s.sak, type);
    for (unsigned b = 0; b < s.blocks; b++) {
        uint8_t d[16];
        uint16_t known = 0;
        ls_nfc_suite_block(b, d, &known);
        fprintf(f, "Block %u:", b);
        for (int i = 0; i < 16; i++) known & 1u << i ? fprintf(f, " %02X", d[i]) : fputs(" ??", f);
        fputc('\n', f);
    }
    return finish(f, path, words, cap);
}
