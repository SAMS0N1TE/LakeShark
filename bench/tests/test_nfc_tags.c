/* Every technology on the NFC page against a made-up ST25R3916 (its SPI bytes)
   and made-up tags: what is found, named, read, written and saved, and what
   happens with a wrong check sum, two tags, half an answer and a tag that is
   taken away. Not a proof with a real card. */
#include "ls_test.h"
#include "nfc_chip_fake.h"
#include "nfc_tags.h"
#include "nfc_link.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <sys/stat.h>
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif
static uint32_t esp_random(void) { return 7; }
#include "../../components/lakeshark/nfc/ls_nfc_suite.c"        /* what reads and writes an NTAG213 */

static ls_mixrf_status_t radio = {.nfc = true};
static ls_mixrf_look_t look;
void ls_mixrf_snapshot(ls_mixrf_status_t *o) { *o = radio; }
void ls_mixrf_nfc_look(ls_mixrf_look_t f) { look = f; }
bool ls_mixrf_nfc_job(ls_mixrf_job_t job) { job(&FAKE_IO); return true; }

static fake_tag_t T[4];
static void lay(const char *a, const char *b)
{
    fake_reset();
    LS_CHECK(fake_make(&T[0], a));
    fake_put(&T[0]);
    if (b) { LS_CHECK(fake_make(&T[1], b)); T[1].uid[0] ^= 0x35; fake_put(&T[1]); }
}
static const nfct_card_t *rd(void) { LS_CHECK(nfct_read()); LS_CHECK(nfct_card() != NULL); return nfct_card(); }
static bool holds(const nfct_card_t *c, const char *url)
{
    const size_t n = strlen(url);
    return c->tag.len == n + 5 && !memcmp(c->tag.ndef + 5, url, n);
}
static void off(void) { LS_CHECK(!(fake.reg[0][2] & 8)); LS_EQ_INT((int)fake.ons, (int)fake.offs); }

LS_CASE(check_sums_of_the_standards)
{
    LS_EQ_INT(nfl_crc_b((const uint8_t *)"\x00\x00\x00", 3), 0xc6cc);           /* ISO 14443-3 annex B */
    LS_EQ_INT(nfl_crc_b((const uint8_t *)"\x0f\xaa\xff", 3), 0xd1fc);
    LS_EQ_INT(nfl_crc_f((const uint8_t *)"\x06\x00\xff\xff\x01\x00", 6), fake_crc_f((const uint8_t *)"\x06\x00\xff\xff\x01\x00", 6));
}
LS_CASE(iso15693_bits_on_the_air)
{
    uint8_t out[16];
    LS_EQ_INT((int)nfl_v_encode((const uint8_t *)"\xe1", 1, out), 6);           /* ISO 15693-2, figure 7 */
    LS_CHECK(!memcmp(out, "\x21\x08\x02\x20\x80\x04", 6));
    uint8_t h[600], back[32];
    unsigned bits;
    const uint8_t data[] = {0x00, 0xff, 0x55, 0xaa, 0x01, 0x80};
    const unsigned k = fake_halves(data, 6, h);
    LS_EQ_INT(nfl_v_decode(h, k * 8, back, sizeof(back), &bits), NFL_OK);
    LS_EQ_INT((int)bits, 48);
    LS_CHECK(!memcmp(back, data, 6));
    for (unsigned cut = 0; cut + 1 < k; cut++) LS_CHECK(nfl_v_decode(h, cut * 8, back, sizeof(back), &bits) != NFL_OK);
    LS_EQ_INT(nfl_v_decode(h, k * 8, back, 3, &bits), NFL_BAD);                 /* longer than there is room for */
    /* two that part at any bit: never taken for the end */
    for (unsigned at = 0; at < 48; at++) {
        uint8_t other[6], g[600];
        memcpy(other, data, 6);
        other[at / 8] ^= (uint8_t)(1u << at % 8);
        fake_halves(other, 6, g);
        for (unsigned i = 0; i < k; i++) g[i] |= h[i];
        LS_EQ_INT(nfl_v_decode(g, k * 8, back, sizeof(back), &bits), NFL_CLASH);
        LS_EQ_INT((int)bits, (int)at);
    }
}
LS_CASE(the_search_goes_round_all_four)
{
    static const struct { const char *tag; uint16_t id; } W[] = {{"ntag213", 0x0044}, {"typeb", 0xb000}, {"felica", 0xf000}, {"felica424", 0xf000}, {"iso15693", 0xe000}};
    uint16_t id;
    bool sent, error;
    uint8_t level;
    nfct_search(true);
    LS_CHECK(look != NULL);
    fake_reset();
    LS_CHECK(look(&FAKE_IO, &id, &sent, &error, &level));
    LS_CHECK(!id && sent && !error);
    for (int i = 0; i < 5; i++) LS_EQ_INT((int)fake.by_tech[i], 1);
    LS_EQ_INT(fake.reg[0][2], 0x81);            /* field off, the detector for readers on */
    off();
    for (unsigned i = 0; i < 5; i++) {
        lay(W[i].tag, NULL);
        for (int k = 0; k < 2; k++) { LS_CHECK(look(&FAKE_IO, &id, &sent, &error, &level)); LS_EQ_INT(id, W[i].id); LS_CHECK(!error && level); }
        off();
    }
    lay("ntag213", "classic1");                 /* two that differ in their first answer */
    LS_CHECK(look(&FAKE_IO, &id, &sent, &error, &level));
    LS_EQ_INT(id, 0xa000);
    lay("iso15693", NULL);
    fake.crc = 1;                               /* a wrong check sum is noise, not a tag */
    LS_CHECK(look(&FAKE_IO, &id, &sent, &error, &level));
    LS_CHECK(!id && error);
    fake.foreign = true;
    LS_CHECK(!look(&FAKE_IO, &id, &sent, &error, &level));
    fake.dead = true;
    LS_CHECK(!look(&FAKE_IO, &id, &sent, &error, &level));
    nfct_search(false);
    LS_CHECK(!look);
}
LS_CASE(kinds_in_words)
{
    static const struct { const char *tag, *kind; int tech, family; } W[] = {
        {"ntag213", "NTAG213", NFCT_A, NFCT_TYPE2}, {"ntag215", "NTAG215", NFCT_A, NFCT_TYPE2}, {"ntag216", "NTAG216", NFCT_A, NFCT_TYPE2},
        {"ultralight", "looks like Ultralight", NFCT_A, NFCT_TYPE2}, {"ulev1", "Ultralight EV1", NFCT_A, NFCT_TYPE2},
        {"classic1", "looks like Classic 1K", NFCT_A, NFCT_CLASSIC}, {"classic4", "looks like Classic 4K", NFCT_A, NFCT_CLASSIC},
        {"desfire1", "DESFire EV1", NFCT_A, NFCT_ISODEP}, {"desfire2", "DESFire EV2", NFCT_A, NFCT_ISODEP}, {"desfire3", "DESFire EV3", NFCT_A, NFCT_ISODEP},
        {"type4", "Type 4 tag", NFCT_A, NFCT_ISODEP}, {"ntag424", "NTAG 4xx DNA", NFCT_A, NFCT_ISODEP},
        {"payment", "Payment card", NFCT_A, NFCT_PRIVATE}, {"travel", "Travel document", NFCT_A, NFCT_PRIVATE}, {"travelb", "Travel document", NFCT_B, NFCT_PRIVATE},
        {"typeb", "ISO 14443-4 card", NFCT_B, NFCT_ISODEP}, {"plainb", "NFC-B card", NFCT_B, NFCT_PLAIN},
        {"felica", "looks like a fare card", NFCT_F, NFCT_FELICA}, {"type3", "FeliCa Lite-S", NFCT_F, NFCT_FELICA},
        {"iso15693", "ISO 15693, NXP", NFCT_V, NFCT_ISO15693}, {"type5", "ISO 15693, NXP", NFCT_V, NFCT_ISO15693}};
    for (unsigned i = 0; i < sizeof(W) / sizeof(W[0]); i++) {
        lay(W[i].tag, NULL);
        const nfct_card_t *c = rd();
        LS_EQ_STR(c->tag.type, W[i].kind);
        LS_EQ_INT(c->tech, W[i].tech);
        LS_EQ_INT(c->family, W[i].family);
        off();
    }
    fake_reset();
    const nfct_card_t *c = rd();
    LS_CHECK(!c->tech && !c->tag.uid_len);
    LS_EQ_STR(c->tag.status, "No card answered");
}
LS_CASE(what_each_technology_says_of_itself)
{
    lay("desfire3", NULL);
    LS_EQ_INT(rd()->ats_len, 6);
    lay("typeb", NULL);
    LS_CHECK(!memcmp(rd()->proto, "\x00\x81\x71", 3));
    lay("felica", NULL);
    const nfct_card_t *c = rd();
    LS_EQ_INT(c->kbit, 212); LS_EQ_INT(c->system, 0x0003); LS_CHECK(!memcmp(c->pmm, T[0].pmm, 8) && !memcmp(c->tag.uid, T[0].uid, 8));
    lay("felica424", NULL);
    LS_EQ_INT(rd()->kbit, 424);
    lay("iso15693", NULL);
    c = rd();
    LS_EQ_INT(c->units, 28); LS_EQ_INT(c->unit, 4); LS_EQ_INT(c->icref, 1); LS_EQ_INT(c->have, 112);
}
LS_CASE(messages_of_all_types)
{
    static const struct { const char *tag, *url; bool writable; } W[] = {
        {"ntag213", "example.com/trail/north-lake", true}, {"ntag215", "example.com/trail/north-lake", false}, {"ntag216", "example.com/trail/north-lake", false},
        {"ultralight", "example.com/dock", false}, {"type4", "example.com/boat-ramp/hours", true}, {"type5", "example.com/buoy/17", true},
        {"type3", "example.com/lighthouse/tour-and-times-of-the-boats-in-summer-and-winter-on-the-north-pier", false}};
    for (unsigned i = 0; i < sizeof(W) / sizeof(W[0]); i++) {
        lay(W[i].tag, NULL);
        const nfct_card_t *c = rd();
        LS_CHECK(holds(c, W[i].url));
        LS_EQ_INT(c->tag.writable, W[i].writable);
        LS_EQ_STR(c->tag.status, "Message read");
    }
    lay("type4", NULL); T[0].v1 = true; LS_CHECK(holds(rd(), "example.com/boat-ramp/hours"));         /* mapping version 1 */
    lay("type4", NULL); T[0].mle = 15; fake.wtx = 2; LS_CHECK(holds(rd(), "example.com/boat-ramp/hours"));
    lay("type4", NULL); T[0].ats[1] = 0x70; LS_CHECK(holds(rd(), "example.com/boat-ramp/hours"));    /* 16 bytes a frame: commands in parts */
    lay("type5", NULL); T[0].single = T[0].nosys = true; LS_CHECK(holds(rd(), "example.com/buoy/17"));
    lay("type5", NULL); T[0].mem[1] = 0x43; LS_CHECK(!rd()->tag.writable);
    lay("type5", NULL); T[0].lock[3] = 1; LS_CHECK(!rd()->tag.writable);
    lay("type4", NULL); T[0].t4_write = 0xff; LS_CHECK(!rd()->tag.writable);
}
LS_CASE(nothing_more_from_payment_and_travel)
{
    static const char *const W[] = {"payment", "travel", "travelb"};
    for (int i = 0; i < 3; i++) {
        lay(W[i], NULL);
        T[0].type4 = true;
        const nfct_card_t *c = rd();
        const unsigned calls = fake.calls;
        static const uint8_t NO[20];
        LS_CHECK(!memcmp(c->tag.uid, NO, 10) && !memcmp(c->ats, NO, 20) && !c->tag.len && !c->have && !c->tag.writable);
        /* A: REQA, two of selection, RATS, one or two names. B: REQA, WUPB, ATTRIB, two names. */
        LS_EQ_INT((int)calls, i == 0 ? 5 : i == 1 ? 6 : 7 - 2);
        LS_EQ_INT(T[0].file, 9);
        char w[64];
        LS_CHECK(!nfct_save(w, sizeof(w)));
        LS_CHECK(!nfct_write((const uint8_t *)"\xd0\x00\x00", 3));
    }
}
LS_CASE(writes_and_reads_back)
{
    static const char *const W[] = {"ntag213", "type4", "type5"};
    uint8_t m[200];
    for (int i = 0; i < 3; i++) {
        lay(W[i], NULL);
        const nfct_card_t *c = rd();
        const char *url = i == 2 ? "example.com/buoy/18/deep-water-in-the-channel" : "example.com/a-new-page/with-a-longer-address-than-the-one-before";
        const unsigned n = fake_ndef(m, url);
        LS_CHECK(nfct_write(m, n));
        c = nfct_card();
        LS_EQ_STR(c->tag.status, "Written and read back");
        LS_CHECK(holds(c, url));
        LS_CHECK(holds(rd(), url));                                     /* and once more from the start */
        LS_CHECK(!nfct_write(m, sizeof(m) + 60));                       /* no room */
        T[0].uid[1] ^= 1;                                               /* another tag than the one that was read */
        uint8_t before[256];
        memcpy(before, T[0].mem, 256);
        LS_CHECK(nfct_write(m, n));
        LS_CHECK(strcmp(nfct_card()->tag.status, "Written and read back") != 0);
        LS_CHECK(!memcmp(before, T[0].mem, 256));
        LS_CHECK(!nfct_card()->tag.writable);
    }
    lay("ntag215", NULL);
    rd();
    LS_CHECK(!nfct_write(m, 20));
}
LS_CASE(a_write_cut_short_leaves_no_half_message)
{
    static const char *const W[] = {"type4", "type5"};
    uint8_t m[200];
    const unsigned n = fake_ndef(m, "example.com/a-second-and-longer-page");
    for (int i = 0; i < 2; i++)
        for (unsigned at = 1; at < 60; at++) {
            lay(W[i], NULL);
            LS_CHECK(rd()->tag.writable);
            fake.leaves = fake.calls + at;
            LS_CHECK(nfct_write(m, n));
            const bool done = !strcmp(nfct_card()->tag.status, "Written and read back");
            fake.leaves = 0;
            for (int k = 0; k < 8; k++) fake.tag[k] = NULL;
            T[0].state = 0;
            fake_put(&T[0]);
            const nfct_card_t *c = rd();
            const char *old = i ? "example.com/buoy/17" : "example.com/boat-ramp/hours";
            LS_CHECK(holds(c, "example.com/a-second-and-longer-page") || (!done && (c->tag.len == 0 || holds(c, old))));
        }
}
LS_CASE(several_tags_at_once)
{
    lay("iso15693", "type5");
    const nfct_card_t *c = rd();
    LS_EQ_INT(c->tech, NFCT_V); LS_EQ_INT(c->others, 1);
    /* four, of which two share their first 40 bits */
    lay("iso15693", "iso15693");
    for (int i = 2; i < 4; i++) { fake_make(&T[i], "iso15693"); T[i].uid[i + 3] ^= 0x10; fake_put(&T[i]); }
    c = rd();
    LS_EQ_INT(c->others, 3);
    LS_EQ_STR(c->tag.status, "4 tags here, this is one of them");
    LS_EQ_INT(c->have, 112);
    lay("ntag213", "ntag215");                  /* the same first answer, two numbers */
    c = rd();
    LS_CHECK(!c->tech);
    LS_EQ_STR(c->tag.status, "More than one card, hold one alone");
    lay("typeb", "travelb");
    T[1].uid[2] ^= 0xff;
    c = rd();
    LS_CHECK(!c->tech);
    LS_EQ_STR(c->tag.status, "Something answers, hold it closer or alone");
    off();
}
/* Whatever single answer is bad, the result is right, or it says that it failed. */
LS_CASE(one_bad_answer_anywhere)
{
    static const char *const W[] = {"ntag213", "ntag216", "type4", "desfire3", "typeb", "type3", "type5", "iso15693"};
    for (unsigned i = 0; i < 8; i++) {
        lay(W[i], NULL);
        static nfct_card_t good;
        good = *rd();
        const unsigned all = fake.answers;
        int whole = 0;
        for (int how = 0; how < 3; how++)
            for (unsigned at = 1; at <= all; at++) {
                lay(W[i], NULL);
                if (how == 0) fake.crc = at; else if (how == 1) fake.torn = at; else fake.lose = at;
                const nfct_card_t *c = rd();
                off();
                if (c->tag.len) LS_CHECK(c->tag.len == good.tag.len && !memcmp(c->tag.ndef, good.tag.ndef, good.tag.len));
                if (c->tag.uid_len) LS_CHECK(!memcmp(c->tag.uid, good.tag.uid, 8));
                if (!strcmp(c->tag.type, good.tag.type) && c->tag.len == good.tag.len) whole++;
            }
        /* nearly always the whole of it, all the same */
        LS_CHECK(whole * 10 >= (int)all * 3 * 7);
        printf("  %s: %d of %u reads whole with one bad answer\n", W[i], whole, all * 3);
    }
}
LS_CASE(taken_away_in_the_middle)
{
    static const char *const W[] = {"ntag213", "ntag216", "classic1", "type4", "desfire3", "payment", "typeb", "type3", "type5", "iso15693"};
    for (unsigned i = 0; i < 10; i++) {
        lay(W[i], NULL);
        rd();
        const unsigned all = fake.calls;
        for (unsigned at = 1; at < all; at++) {
            lay(W[i], NULL);
            fake.leaves = at;
            const nfct_card_t *c = rd();
            off();
            LS_CHECK(!c->tag.writable || c->tag.len);
            LS_CHECK(c->tag.status[0] && fake.calls < all + 120);
        }
    }
    lay("ntag216", NULL);
    fake.leaves = 20;
    LS_EQ_STR(rd()->tag.status, "The tag left before the end");
}
LS_CASE(the_chip_or_a_reader_in_the_way)
{
    lay("ntag213", NULL);
    fake.foreign = true;
    LS_EQ_STR(rd()->tag.status, "Another reader's field is here, move away");
    fake.foreign = false;
    fake.dead = true;
    LS_EQ_STR(rd()->tag.status, "The reader chip did not switch on");
}

/* ---- files ---- */
static char text[24000];
static void file_of(const char *tag)
{
    char w[64], path[96];
    if (tag) { lay(tag, NULL); rd(); LS_CHECK(nfct_save(w, sizeof(w))); }
    else LS_CHECK(nfct_save_classic(w, sizeof(w)));
    LS_CHECK(!strncmp(w, "Saved as tag-", 13));
    snprintf(path, sizeof(path), "nfc_test_out/%s", w + 9);
    FILE *f = fopen(path, "rb");
    LS_CHECK(f != NULL);
    if (!f) { text[0] = 0; return; }
    text[fread(text, 1, sizeof(text) - 1, f)] = 0;
    fclose(f);
    remove(path);
    for (char *p; (p = strchr(text, '\r'));) memmove(p, p + 1, strlen(p));
}
#define HAS(s) LS_CHECK(strstr(text, s) != NULL)
LS_CASE(flipper_files)
{
#ifdef _WIN32
    _mkdir("nfc_test_out");
#endif
    file_of("ntag213");
    static const char HEAD[] = "Filetype: Flipper NFC device\nVersion: 4\nDevice type: NTAG/Ultralight\nUID: 04 A1 5C 32 7B 1E 80\nATQA: 00 44\nSAK: 00\n";
    LS_CHECK(!strncmp(text, HEAD, sizeof(HEAD) - 1));
    HAS("NTAG/Ultralight type: NTAG213\nSignature: 5A 5A"); HAS("Mifare version: 00 04 04 02 01 00 0F 03\nCounter 0: 0\nTearing 0: 00\n");
    HAS("Pages total: 45\nPages read: 45\nPage 0: 04 A1 5C"); HAS("\nPage 44: 00 00 00 00\nFailed authentication attempts: 0\n");
    file_of("ulev1"); HAS("type: Mifare Ultralight 11\n");
    file_of("desfire3"); HAS("Device type: ISO14443-4A\n"); HAS("ATQA: 03 44\nSAK: 20\nT0: 75\nTA(1): 77\nTB(1): 81\nTC(1): 02\nT1...Tk: 80\n");
    file_of("classic1"); HAS("Device type: ISO14443-3A\nUID: 9A 31 4C D2\nATQA: 00 04\nSAK: 08\n");
    file_of("typeb"); HAS("Device type: ISO14443-4B\nUID: 51 7E 02 C4\nApplication data: 00 00 00 00\nProtocol info: 00 81 71\n");
    file_of("plainb"); HAS("Device type: ISO14443-3B\n");
    file_of("type3"); HAS("Device type: FeliCa\n"); HAS("Manufacture id: 01 2E 4C E8 91 5F 03 7A\nManufacture parameter: 00 F1");
    file_of("type5"); HAS("Device type: ISO15693-3\nUID: E0 04 01 50 04 91 2F 6B\nDSFID: 00\nAFI: 00\nIC Reference: 01\n");
    HAS("Block Count: 28\nBlock Size: 04\nData Content: E1 40 0D 01 03"); HAS("Security Status: 00 00");
    fake_reset(); rd();
    char w[64];
    LS_CHECK(!nfct_save(w, sizeof(w)));
}
