/* What is on the loop: one search round NFC-A, B, F and V, then which kind of
   tag it is, the NDEF message on it, and its memory for a file. Public
   commands only: no keys, no card is made. A payment card and a travel
   document get their name and nothing else; their numbers are not kept. */
#ifndef NFC_TAGS_H
#define NFC_TAGS_H
#include "ls_mixrf.h"

enum { NFCT_NONE, NFCT_A, NFCT_B, NFCT_F, NFCT_V };
enum { NFCT_PLAIN, NFCT_TYPE2, NFCT_CLASSIC, NFCT_ISODEP, NFCT_FELICA, NFCT_ISO15693, NFCT_PRIVATE };
#define NFCT_MEM 2048

typedef struct {
    ls_mixrf_tag_t tag;                 /* what the NFC page has always shown; type is the kind in words */
    uint8_t tech, family;
    uint8_t others;                     /* NFC-V: more tags on the loop than this one */
    uint16_t kbit;                      /* NFC-F: 212 or 424 */
    uint8_t ats[20], ats_len;
    uint8_t app[4], proto[3];           /* NFC-B */
    uint8_t pmm[8];
    uint16_t system;                    /* NFC-F */
    uint8_t dsfid, afi, icref;          /* NFC-V */
    uint8_t version[8], signature[32];  /* Type 2 */
    uint8_t pages_read;
    uint16_t units, unit;               /* memory: this many pages or blocks, of so many bytes */
    uint8_t locks[256];                 /* NFC-V: one byte a block, as the tag reports it */
    uint16_t have;                      /* bytes read into mem */
    uint8_t mem[NFCT_MEM];
} nfct_card_t;

/* The search in place of the plain card poll, while the NFC page is open. */
void nfct_search(bool on);
bool nfct_read(void);                               /* begins; ls_mixrf_status_t.tag_busy until done */
bool nfct_write(const uint8_t *ndef, size_t len);   /* only to a tag that was read as writable */
const nfct_card_t *nfct_card(void);                 /* the last one read, NULL before and meanwhile */
const char *nfct_tech(int tech);                    /* "NFC-A" */
/* One .nfc file under /sdcard/nfc; words says where, or why not. */
bool nfct_save(char *words, size_t cap);
bool nfct_save_classic(char *words, size_t cap);    /* the card workbench's blocks */
#endif
