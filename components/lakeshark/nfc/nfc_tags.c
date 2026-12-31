#include "nfc_tags.h"
#include "nfc_link.h"
#include "ls_nfc.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

/* The card is written by the worker while tag_busy is set and read by the
   page while it is not. */
static EXT_RAM_BSS_ATTR nfct_card_t card;
static EXT_RAM_BSS_ATTR uint8_t todo[256], wrote[280];
static uint8_t expect[11];              /* whose number the write is for, length first */
static unsigned todo_len;
static bool any;

static void kind(const char *s) { snprintf(card.tag.type, sizeof(card.tag.type), "%s", s); }
static void words(const char *s) { snprintf(card.tag.status, sizeof(card.tag.status), "%s", s); }
const char *nfct_tech(int t)
{
    static const char *const N[] = {"", "NFC-A", "NFC-B", "NFC-F", "NFC-V"};
    return t >= 0 && t < 5 ? N[t] : "";
}

/* ---- the search ------------------------------------------------------------ */

/* Names for the base's poll: no ATQA of a tag has any of these high bits. */
enum { ID_CROWD = 0xa000, ID_B = 0xb000, ID_F = 0xf000, ID_V = 0xe000 };

static nfl_answer_t call_b(uint8_t *rx, unsigned *n)
{
    static const uint8_t WUPB[] = {0x05, 0x00, 0x08};
    const nfl_answer_t a = nfl_send(WUPB, 3, rx, 14, n, 10);
    return a == NFL_OK && (*n < 12 || rx[0] != 0x50) ? NFL_BAD : a;
}
static nfl_answer_t call_f(uint16_t system, uint8_t *rx, unsigned *n)
{
    const uint8_t c[] = {6, 0, (uint8_t)(system >> 8), (uint8_t)system, 1, 0};
    const nfl_answer_t a = nfl_send(c, 6, rx, 24, n, 8);
    return a == NFL_OK && (*n < 18 || rx[1] != 1 || rx[0] != *n) ? NFL_BAD : a;
}
/* Tags whose number begins with these bits; low bit first. */
static nfl_answer_t call_v(unsigned bits, const uint8_t *mask, uint8_t *rx, unsigned *n)
{
    uint8_t c[12] = {0x26, 0x01, (uint8_t)bits};
    memcpy(c + 3, mask, (bits + 7) / 8);
    const nfl_answer_t a = nfl_send(c, 3 + (bits + 7) / 8, rx, 16, n, 5);
    return a == NFL_OK && (*n != 10 || rx[0] & 1 || rx[9] != 0xe0) ? NFL_BAD : a;
}
static bool look(const ls_mixrf_nfc_io_t *io, uint16_t *atqa, bool *sent, bool *error, uint8_t *level)
{
    static uint8_t last[4];
    static uint8_t turns;
    uint8_t rx[24] = {0};
    unsigned n = 0;
    *atqa = 0; *sent = *error = false; *level = 0;
    const int64_t began = esp_timer_get_time();
    if (!nfl_begin(io)) { nfl_rest(); return false; }
    const bool on = (nfl_reg(0x02) & 8) != 0;
    bool ok = true;
    static const nfl_tech_t ORDER[] = {NFL_A, NFL_B, NFL_F212, NFL_F424, NFL_V};
    memset(last, 0, sizeof(last));
    char seen[5];
    memset(seen, '-', sizeof(seen));
    for (unsigned i = 0; i < 5 && ok && !*atqa; i++) {
        if (!nfl_mode(ORDER[i])) { ok = false; break; }
        nfl_answer_t a = i == 0 ? nfl_bare(NULL, 0, rx, 2, &n) : i == 1 ? call_b(rx, &n) :
            i < 4 ? call_f(0xffff, rx, &n) : call_v(0, rx, rx, &n);
        if (a == NFL_BUS) { ok = false; break; }
        *sent = true;
        const uint8_t v = nfl_level();
        if (v > *level) *level = v;
        seen[i] = a == NFL_QUIET ? '.' : a == NFL_OK ? 'T' : a == NFL_CLASH ? '2' : '?';
        if (a == NFL_BAD) { *error = true; continue; }
        if (i == 0 && a == NFL_OK) {
            const uint16_t q = (uint16_t)(rx[0] | rx[1] << 8);
            const unsigned one = q & 31;                    /* ISO 14443-3: exactly one of these is set */
            if (n == 2 && one && !(one & (one - 1)) && !(q & 0xf020)) *atqa = q;
            else *error = true, seen[0] = '?';
        } else if (a == NFL_OK || (a == NFL_CLASH && (i == 0 || i == 4)))
            *atqa = i == 0 ? ID_CROWD : i == 1 ? ID_B : i < 4 ? ID_F : ID_V;
    }
    ok = nfl_rest() && ok;
    if (turns++ % 10 == 0 || *atqa)
        printf("nfc search: A%c B%c F212%c F424%c V%c, field %s then %s, level %u, %u ms\n", seen[0], seen[1], seen[2], seen[3], seen[4],
               on ? "on" : "OFF", nfl_reg(0x02) & 8 ? "STILL ON" : "off", *level, (unsigned)((esp_timer_get_time() - began) / 1000));
    return ok;
}
void nfct_search(bool on) { ls_mixrf_nfc_look(on ? look : NULL); }

/* ---- ISO 14443-4: blocks and commands to a chip card ------------------------ */

static uint8_t dep_no;
static unsigned dep_max, dep_wait;      /* bytes of a block without head and check, ms */

static void dep_begin(unsigned fsci, unsigned fwi)
{
    static const uint16_t FSC[] = {16, 24, 32, 40, 48, 64, 96, 128, 256};
    dep_no = 0;
    dep_max = FSC[fsci > 8 ? 8 : fsci] - 3;
    if (dep_max > 60) dep_max = 60;
    dep_wait = (303u << (fwi > 14 ? 4 : fwi)) / 1000 + 3;   /* 256 x 16 / fc, twice every step */
    if (dep_wait > 1300) dep_wait = 1300;
}
/* One block there, one back: repeats what was lost and gives the time asked for. */
static bool dep_block(const uint8_t *b, unsigned len, uint8_t *a, unsigned cap, unsigned *n)
{
    const uint8_t nak = (uint8_t)(0xb2 | dep_no);
    nfl_answer_t r = nfl_send(b, len, a, cap, n, dep_wait);
    for (int lost = 0, waits = 0;;) {
        if (r == NFL_OK && *n == 2 && (a[0] & 0xf7) == 0xf2) {
            const unsigned times = a[1] & 0x3f, ms = dep_wait * (times ? times : 1);
            const uint8_t s[2] = {0xf2, (uint8_t)times};
            if (++waits > 20) return false;
            r = nfl_send(s, 2, a, cap, n, ms > 2000 ? 2000 : ms);
        } else if (r == NFL_OK && *n && (a[0] & 0xf6) == 0xa2 && (b[0] & 0xe2) == 2 && (a[0] & 1) != dep_no) {
            if (++lost > 2) return false;                   /* it never had our block */
            r = nfl_send(b, len, a, cap, n, dep_wait);
        } else if (r == NFL_OK && *n) return true;
        else {
            if (r == NFL_BUS || ++lost > 2) return false;
            /* a lost acknowledgement is sent again, for the rest a NAK asks */
            r = (b[0] & 0xe2) == 2 ? nfl_send(&nak, 1, a, cap, n, dep_wait) : nfl_send(b, len, a, cap, n, dep_wait);
        }
    }
}
static bool dep(const uint8_t *tx, unsigned len, uint8_t *rx, unsigned cap, unsigned *n)
{
    static EXT_RAM_BSS_ATTR uint8_t b[64], a[64];
    unsigned got = 0;
    *n = 0;
    for (unsigned at = 0;;) {
        const unsigned k = len - at < dep_max ? len - at : dep_max;
        const bool more = at + k < len;
        b[0] = (uint8_t)(0x02 | dep_no | (more ? 0x10 : 0));
        memcpy(b + 1, tx + at, k);
        if (!dep_block(b, k + 1, a, sizeof(a), &got)) return false;
        if (!more) break;
        if ((a[0] & 0xf6) != 0xa2 || (a[0] & 1) != dep_no) return false;
        dep_no ^= 1;
        at += k;
    }
    for (;;) {
        if ((a[0] & 0xee) != 0x02 || (a[0] & 1) != dep_no || *n + got - 1 > cap) return false;
        dep_no ^= 1;
        memcpy(rx + *n, a + 1, got - 1);
        *n += got - 1;
        if (!(a[0] & 0x10)) return true;
        b[0] = (uint8_t)(0xa2 | dep_no);
        if (!dep_block(b, 1, a, sizeof(a), &got)) return false;
    }
}
/* The status word, 0 when the card is gone; the answer before it in rx. */
static EXT_RAM_BSS_ATTR uint8_t said[280];
static unsigned said_len;
static unsigned apdu(const uint8_t *tx, unsigned len)
{
    said_len = 0;
    if (!dep(tx, len, said, sizeof(said), &said_len) || said_len < 2) return 0;
    said_len -= 2;
    return (unsigned)said[said_len] << 8 | said[said_len + 1];
}
static unsigned choose(const void *aid, unsigned n, uint8_t p2)
{
    uint8_t c[24] = {0x00, 0xa4, 0x04, p2, (uint8_t)n};
    memcpy(c + 5, aid, n);
    return apdu(c, 5 + n + (p2 ? 0 : 1));
}

/* ---- a message in one file: Type 4 ------------------------------------------ */

static bool file_read(unsigned at, uint8_t *out, unsigned n, unsigned most)
{
    for (unsigned k; n; n -= k, at += k, out += k) {
        k = n < most ? n : most;
        const uint8_t c[] = {0x00, 0xb0, (uint8_t)(at >> 8), (uint8_t)at, (uint8_t)k};
        if (apdu(c, 5) != 0x9000 || said_len != k) return false;
        memcpy(out, said, k);
    }
    return true;
}
static bool file_write(unsigned at, const uint8_t *p, unsigned n, unsigned most)
{
    for (unsigned k; n; n -= k, at += k, p += k) {
        k = n < most ? n : most;
        uint8_t c[5 + 54] = {0x00, 0xd6, (uint8_t)(at >> 8), (uint8_t)at, (uint8_t)k};
        memcpy(c + 5, p, k);
        if (apdu(c, 5 + k) != 0x9000) return false;
    }
    return true;
}
static void type4(bool write)
{
    uint8_t aid[] = {0xd2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01}, cc[15];
    if (choose(aid, 7, 0) != 0x9000) {
        aid[6] = 0;
        const unsigned sw = choose(aid, 7, 0);
        if (sw != 0x9000) { words(sw ? "No message area on it" : "The card left before the end"); return; }
    }
    if (!strcmp(card.tag.type, "ISO 14443-4 card")) kind("Type 4 tag");
    uint8_t c[] = {0x00, 0xa4, 0x00, aid[6] ? 0x0c : 0x00, 2, 0xe1, 0x03};
    if (apdu(c, 7) != 0x9000 || !file_read(0, cc, 15, 15)) { words("Its message area cannot be read"); return; }
    const unsigned mle = cc[3] << 8 | cc[4], mlc = cc[5] << 8 | cc[6], room = cc[11] << 8 | cc[12];
    if (cc[7] != 4 || cc[8] < 6 || mle < 15 || !mlc || room < 3) { words("Its message area cannot be read"); return; }
    if (cc[13]) { words("Its message is locked"); return; }
    c[5] = cc[9];
    c[6] = cc[10];
    uint8_t two[2];
    if (apdu(c, 7) != 0x9000 || !file_read(0, two, 2, 2)) { words("Its message cannot be read"); return; }
    const unsigned rd = mle < 48 ? mle : 48, wr = mlc < 48 ? mlc : 48, fits = room - 2 < 256 ? room - 2 : 256;
    if (write) {
        static const uint8_t NONE[2];
        if (cc[14] || todo_len > fits) { words("Write failed, it is locked or too small"); return; }
        two[0] = (uint8_t)(todo_len >> 8);
        two[1] = (uint8_t)todo_len;
        /* The length is last: a card taken away has no message, never half of one. */
        if (!file_write(0, NONE, 2, wr) || !file_write(2, todo, todo_len, wr) || !file_write(0, two, 2, wr) ||
            !file_read(0, two, 2, 2) || (two[0] << 8 | two[1]) != (int)todo_len ||
            !file_read(2, wrote, todo_len, rd) || memcmp(wrote, todo, todo_len)) {
            words("Write failed, hold the tag still and write again");
            return;
        }
    }
    const unsigned len = two[0] << 8 | two[1];
    card.tag.capacity = (uint16_t)(room - 2);
    if (len > room - 2) { words("The message on it is damaged"); return; }
    if (len > sizeof(card.tag.ndef)) { words("The message is too long to show here"); return; }
    if (len && !file_read(2, card.tag.ndef, len, rd)) { words("The card left before the end"); return; }
    card.tag.len = (uint16_t)len;
    card.tag.writable = !cc[14];
    if (card.tag.writable) card.tag.capacity = (uint16_t)fits;
    words(write ? "Written and read back" : len ? "Message read" : "No message on it");
}

/* A chip card, by what it answers to a name. The first two end it. */
static void chip_card(bool write)
{
    static const uint8_t TRAVEL[] = {0xa0, 0x00, 0x00, 0x02, 0x47, 0x10, 0x01};
    kind("ISO 14443-4 card");
    card.family = NFCT_ISODEP;
    unsigned sw = choose("2PAY.SYS.DDF01", 14, 0);
    if (sw == 0x9000) { card.family = NFCT_PRIVATE; kind("Payment card"); words("Only named, nothing is read from it"); return; }
    if (sw) sw = choose(TRAVEL, 7, 0x0c);
    if (sw == 0x9000) { card.family = NFCT_PRIVATE; kind("Travel document"); words("Only named, nothing is read from it"); return; }
    if (!sw) { words("The card left before the end"); return; }
    static const uint8_t VERSION[] = {0x90, 0x60, 0x00, 0x00, 0x00};
    sw = apdu(VERSION, 5);
    if (sw == 0x91af && said_len == 7 && said[0] == 4) {
        const uint8_t type = said[1] & 0x0f, major = said[3];
        kind(type == 8 ? "DESFire Light" : type == 4 ? "NTAG 4xx DNA" : type == 2 ? "MIFARE Plus" : type != 1 ? "NXP chip card" :
             major == 0 ? "DESFire" : major == 1 ? "DESFire EV1" : (major & 0x0f) == 2 ? "DESFire EV2" :
             (major & 0x0f) == 3 ? "DESFire EV3" : "DESFire, newer kind");
        /* The two other parts, so that the card is done with this command. */
        static const uint8_t MORE[] = {0x90, 0xaf, 0x00, 0x00, 0x00};
        for (int i = 0; i < 2 && sw == 0x91af; i++) sw = apdu(MORE, 5);
    }
    if (!sw) { words("The card left before the end"); return; }
    type4(write);
}

/* ---- NFC-A ------------------------------------------------------------------ */

/* Which of them: OK, CLASH for several, else as it was heard. */
static nfl_answer_t select_a(uint8_t *uid, uint8_t *len, uint8_t *sak, uint16_t *atqa)
{
    uint8_t rx[8], tx[7];
    unsigned n;
    nfl_answer_t a = nfl_bare(NULL, 0, rx, 2, &n);
    if (a == NFL_OK && n != 2) a = NFL_BAD;
    if (a != NFL_OK) return a;
    *atqa = (uint16_t)(rx[0] | rx[1] << 8);
    *len = 0;
    for (unsigned level = 0; level < 3; level++) {
        tx[0] = (uint8_t)(0x93 + level * 2);
        tx[1] = 0x20;
        a = nfl_bare(tx, 2, rx, 5, &n);
        if (a == NFL_OK && (n != 5 || (rx[0] ^ rx[1] ^ rx[2] ^ rx[3]) != rx[4])) a = NFL_BAD;
        if (a != NFL_OK) return a;
        const bool more = rx[0] == 0x88;
        memcpy(tx + 2, rx, 5);
        tx[1] = 0x70;
        const uint8_t *id = tx + 2 + (more ? 1 : 0);
        const unsigned k = more ? 3 : 4;
        a = nfl_send(tx, 7, rx, 4, &n, 1);
        if (a == NFL_OK && (n != 1 || more != ((rx[0] & 4) != 0))) a = NFL_BAD;
        if (a != NFL_OK) return a;
        if (*len + k > 10) return NFL_BAD;
        memcpy(uid + *len, id, k);
        *len = (uint8_t)(*len + k);
        *sak = rx[0];
        if (!more) return NFL_OK;
    }
    return NFL_BAD;
}
/* The same tag again after a command it did not know. */
static bool again(const ls_nfc_suite_io_t *io)
{
    uint8_t uid[10], len, sak;
    uint16_t atqa;
    for (int i = 0; i < 3; i++)
        if (nfl_begin(io) && nfl_mode(NFL_A) && select_a(uid, &len, &sak, &atqa) == NFL_OK)
            return len == card.tag.uid_len && !memcmp(uid, card.tag.uid, len);
    return false;
}
static void type2(const ls_nfc_suite_io_t *io, bool write)
{
    static const struct { uint8_t type, size, pages; const char *name; } K[] = {
        {4, 0x0b, 20, "NTAG210"}, {4, 0x0e, 41, "NTAG212"}, {4, 0x0f, 45, "NTAG213"}, {4, 0x11, 135, "NTAG215"},
        {4, 0x13, 231, "NTAG216"}, {3, 0x0b, 20, "Ultralight EV1"}, {3, 0x0e, 41, "Ultralight EV1 128"}};
    uint8_t rx[36];
    unsigned n, pages = 0;
    card.family = NFCT_TYPE2;
    kind("Type 2 tag");
    static const uint8_t GET = 0x60;
    if (nfl_send(&GET, 1, rx, 8, &n, 3) == NFL_OK && n == 8 && rx[1] == 4) {
        memcpy(card.version, rx, 8);
        for (unsigned i = 0; i < sizeof(K) / sizeof(K[0]); i++)
            if (rx[2] == K[i].type && rx[6] == K[i].size) { kind(K[i].name); pages = K[i].pages; }
    } else if (!again(io)) { words("The tag left before the end"); return; }
    unsigned want = pages ? pages : 4;
    for (unsigned at = 0, tries = 0; at < want;) {
        const uint8_t c[2] = {0x30, (uint8_t)at};
        const nfl_answer_t a = nfl_send(c, 2, rx, 16, &n, 3);
        if (a == NFL_OK && n == 16) {
            unsigned k = want - at < 4 ? want - at : 4;
            memcpy(card.mem + at * 4, rx, k * 4);
            card.have = (uint16_t)((at + k) * 4);
            at += k;
            tries = 0;
            if (at == 4 && !pages) {                        /* no version: as much as it says of itself */
                want = card.mem[12] == 0xe1 ? 4 + card.mem[14] * 2u : 16;
                if (want > 255) want = 255;
                if (want < 16) want = 16;
                if (want == 16 && card.tag.uid[0] == 4) kind("looks like Ultralight");
            }
        } else if (a == NFL_OK || a == NFL_BUS) break;      /* NAK: that page is protected or not there */
        else if (++tries > 2) { words("The tag left before the end"); return; }
    }
    card.units = (uint16_t)want;
    card.unit = 4;
    card.pages_read = (uint8_t)(card.have / 4);
    if (pages && card.pages_read == pages) {
        static const uint8_t SIG[2] = {0x3c, 0x00};
        if (nfl_send(SIG, 2, rx, 32, &n, 5) == NFL_OK && n == 32) memcpy(card.signature, rx, 32);
    }
    /* NTAG213 goes the way that also writes it; the others are read from what is here. */
    const uint8_t *cc = card.mem + 12;
    if (cc[0] == 0xe1 && cc[2] == 18) {
        ls_nfc_tag_result_t r;
        int tries = 0;
        do {                                                /* a write is tried once, a read again */
            r = ls_nfc_tag_once(io, card.tag.ndef, sizeof(card.tag.ndef), todo, write ? todo_len : 0,
                                card.tag.uid, card.tag.uid_len, false);
        } while (!write && ++tries < 3 && (!r.uid_len || r.error == LS_NFC_ERR_TRANSPORT));
        if (r.uid_len && (r.uid_len != card.tag.uid_len || memcmp(r.uid, card.tag.uid, r.uid_len))) { words("Another tag, read this one first"); card.tag.len = 0; return; }
        card.tag.len = r.error ? 0 : r.len;
        card.tag.writable = r.writable && !r.error;
        card.tag.capacity = card.tag.writable ? 141 : r.capacity;
        words(write ? r.kind == 5 ? "Written and read back" : "Write failed, hold the tag still and write again" :
              !r.uid_len ? "The tag left before the end" : r.error == LS_NFC_ERR_TOO_LARGE ? "The message is too long to show here" :
              r.error ? "Its message cannot be read" : r.len ? "Message read" : "No message on it");
        if (r.kind == 5) {                                  /* the file shall hold what is on it now */
            memset(card.mem + 16, 0, 144);
            card.mem[16] = 3; card.mem[17] = (uint8_t)todo_len;
            memcpy(card.mem + 18, todo, todo_len);
            card.mem[18 + todo_len] = 0xfe;
        }
        return;
    }
    if (write) { words("Only NTAG213 can be written here"); return; }
    ls_t2t_cc_t t;
    const uint8_t *msg = NULL;
    size_t len = 0;
    if (ls_t2t_parse_cc(card.mem, card.have, &t) != LS_NFC_ERR_NONE) { words("No message on it"); return; }
    card.tag.capacity = (uint16_t)t.memory_size_bytes;
    const int e = ls_t2t_find_ndef(card.mem, card.have, 0, &msg, &len);
    if (e) words("Its message cannot be read");
    else if (len > sizeof(card.tag.ndef)) words("The message is too long to show here");
    else {
        if (len) memcpy(card.tag.ndef, msg, len);
        card.tag.len = (uint16_t)len;
        words(len ? "Message read" : "No message on it");
    }
}
static void kind_a(const ls_nfc_suite_io_t *io, bool write)
{
    const uint8_t sak = card.tag.sak;
    if (sak & 0x20) {
        static const uint8_t RATS[] = {0xe0, 0x50};
        uint8_t a[24] = {0};
        unsigned n = 0;
        nfl_answer_t r = nfl_send(RATS, 2, a, 22, &n, 6);
        if (r != NFL_OK && again(io)) r = nfl_send(RATS, 2, a, 22, &n, 6);
        kind("ISO 14443-4 card");
        card.family = NFCT_ISODEP;
        if (r != NFL_OK || !n || a[0] != n) { words("It stopped after its number, hold it still"); return; }
        card.ats_len = (uint8_t)(n > 20 ? 20 : n);
        memcpy(card.ats, a, card.ats_len);
        /* TB(1) is the time it may take, and a pause it wants first. */
        const unsigned tb = n > 1 && (a[1] & 0x20) ? a[a[1] & 0x10 ? 3 : 2] : 0x40;
        dep_begin(n > 1 ? a[1] & 0x0f : 2, tb >> 4);
        if ((tb & 15) && (tb & 15) < 12) vTaskDelay(pdMS_TO_TICKS((303u << (tb & 15)) / 1000 + 1));
        chip_card(write);
        return;
    }
    if (sak == 0x00) { type2(io, write); return; }
    const char *k = sak == 0x08 ? "looks like Classic 1K" : sak == 0x18 ? "looks like Classic 4K" : sak == 0x09 ? "looks like Classic Mini" :
                    sak == 0x88 ? "looks like Classic 1K" : sak == 0x10 || sak == 0x11 ? "looks like MIFARE Plus" : NULL;
    kind(k ? k : "NFC-A card");
    if (k && sak != 0x10 && sak != 0x11) card.family = NFCT_CLASSIC;
    words(k ? "Its blocks need keys" : "Only its number is open");
}
static nfl_answer_t find_a(const ls_nfc_suite_io_t *io, bool write)
{
    ls_mixrf_tag_t *t = &card.tag;
    const nfl_answer_t a = select_a(t->uid, &t->uid_len, &t->sak, &t->atqa);
    if (a != NFL_OK) { t->uid_len = 0; return a; }
    card.tech = NFCT_A;
    if (write && (t->uid_len != expect[0] || memcmp(t->uid, expect + 1, t->uid_len))) { words("Another tag, read this one first"); return a; }
    kind_a(io, write);
    return a;
}

/* ---- NFC-B ------------------------------------------------------------------ */

static nfl_answer_t find_b(bool write)
{
    uint8_t rx[16];
    unsigned n;
    const nfl_answer_t a = call_b(rx, &n);
    if (a != NFL_OK) return a;
    card.tech = NFCT_B;
    card.tag.uid_len = 4;
    memcpy(card.tag.uid, rx + 1, 4);
    memcpy(card.app, rx + 5, 4);
    memcpy(card.proto, rx + 9, 3);
    kind("NFC-B card");
    words("Only its number is open");
    if (write && (expect[0] != 4 || memcmp(card.tag.uid, expect + 1, 4))) { words("Another tag, read this one first"); return a; }
    if (!(card.proto[1] & 1)) return a;
    uint8_t c[9] = {0x1d, rx[1], rx[2], rx[3], rx[4], 0x00, 0x05, 0x01, 0x00};
    dep_begin(card.proto[1] >> 4, card.proto[2] >> 4);
    nfl_answer_t r = NFL_BAD;
    for (int i = 0; i < 2 && r != NFL_OK; i++) r = nfl_send(c, 9, rx, sizeof(rx), &n, dep_wait);
    if (r != NFL_OK) { kind("ISO 14443-4 card"); words("It stopped after its number, hold it still"); return a; }
    chip_card(write);
    return a;
}

/* ---- NFC-F ------------------------------------------------------------------ */

/* Blocks of the service anybody may read. */
static bool felica_read(unsigned first, unsigned count, uint8_t *out)
{
    uint8_t c[14 + 8] = {(uint8_t)(14 + 2 * count), 0x06}, rx[13 + 64];
    unsigned n;
    memcpy(c + 2, card.tag.uid, 8);
    c[10] = 1; c[11] = 0x0b; c[12] = 0x00; c[13] = (uint8_t)count;
    for (unsigned i = 0; i < count; i++) { c[14 + 2 * i] = 0x80; c[15 + 2 * i] = (uint8_t)(first + i); }
    for (int i = 0; i < 3; i++)
        if (nfl_send(c, c[0], rx, sizeof(rx), &n, 20) == NFL_OK) {
            if (n != 13 + 16 * count || rx[1] != 0x07 || memcmp(rx + 2, card.tag.uid, 8) || rx[10] || rx[12] != count) return false;
            memcpy(out, rx + 13, 16 * count);
            return true;
        }
    return false;
}
static nfl_answer_t find_f(unsigned kbit, bool write)
{
    uint8_t rx[24], b[64];
    unsigned n;
    const nfl_answer_t a = call_f(0xffff, rx, &n);
    if (a != NFL_OK) return a;
    card.tech = NFCT_F;
    card.family = NFCT_FELICA;
    card.kbit = (uint16_t)kbit;
    card.tag.uid_len = 8;
    memcpy(card.tag.uid, rx + 2, 8);
    memcpy(card.pmm, rx + 10, 8);
    if (n >= 20) card.system = (uint16_t)(rx[18] << 8 | rx[19]);
    const uint8_t ic = card.pmm[1];
    kind(ic == 0xf0 ? "FeliCa Lite" : ic == 0xf1 ? "FeliCa Lite-S" : ic == 0xf2 ? "FeliCa Link" :
         card.system == 0x0003 || card.system == 0x8008 ? "looks like a fare card" : "FeliCa card");
    words("No message on it");
    if (write) { words("Another tag, read this one first"); return a; }
    if (call_f(0x12fc, rx, &n) != NFL_OK) return a;         /* it has no NFC Forum part */
    memcpy(card.tag.uid, rx + 2, 8);
    if (!strcmp(card.tag.type, "FeliCa card")) kind("Type 3 tag");
    if (!felica_read(0, 1, b)) { words("Its message cannot be read"); return a; }
    unsigned sum = 0;
    for (int i = 0; i < 14; i++) sum += b[i];
    const unsigned len = b[11] << 16 | b[12] << 8 | b[13], most = b[1] > 4 ? 4 : b[1];
    card.tag.capacity = (uint16_t)((b[3] << 8 | b[4]) * 16);
    if (sum != (unsigned)(b[14] << 8 | b[15]) || b[0] >> 4 != 1 || !most || len > card.tag.capacity) { words("Its message cannot be read"); return a; }
    if (len > sizeof(card.tag.ndef)) { words("The message is too long to show here"); return a; }
    for (unsigned at = 0; at < len;) {
        const unsigned blocks = (len - at + 15) / 16, k = blocks < most ? blocks : most, bytes = len - at < k * 16 ? len - at : k * 16;
        if (!felica_read(1 + at / 16, k, b)) { words("The tag left before the end"); return a; }
        memcpy(card.tag.ndef + at, b, bytes);
        at += bytes;
    }
    card.tag.len = (uint16_t)len;
    words(len ? "Message read" : "No message on it");
    return a;
}

/* ---- NFC-V ------------------------------------------------------------------ */

static const char *maker(uint8_t m)
{
    switch (m) {
    case 0x01: return "Motorola"; case 0x02: return "ST"; case 0x03: return "Hitachi"; case 0x04: return "NXP";
    case 0x05: return "Infineon"; case 0x07: return "TI"; case 0x08: return "Fujitsu"; case 0x0b: return "Atmel";
    case 0x16: return "EM"; case 0x17: return "Kovio"; case 0x2b: return "Maxim"; case 0x44: return "Gentag";
    }
    return NULL;
}
/* A command to this one tag: 1 answered, 0 refused, -1 nothing. The answer
   without its flags in v_rx, v_len bytes. */
static EXT_RAM_BSS_ATTR uint8_t v_rx[80];
static unsigned v_len;
static int to_v(uint8_t flags, uint8_t cmd, const uint8_t *arg, unsigned args, unsigned ms)
{
    uint8_t c[22] = {(uint8_t)(0x22 | flags), cmd};
    memcpy(c + 2, card.tag.uid, 8);
    memcpy(c + 10, arg, args);
    v_len = 0;
    for (int i = 0; i < 3; i++) {
        unsigned n;
        if (nfl_send(c, 10 + args, v_rx, sizeof(v_rx), &n, ms) != NFL_OK || !n) continue;
        if (v_rx[0] & 1) return 0;
        v_len = n - 1;
        memmove(v_rx, v_rx + 1, v_len);
        return 1;
    }
    return -1;
}
/* Everybody's number, one after the other: where two disagree the search goes
   down both ways. False when there are too many to tell apart. */
#define V_TAGS 8
static unsigned crowd_v(uint8_t uid[V_TAGS][8], uint8_t *dsfid)
{
    static EXT_RAM_BSS_ATTR struct { uint8_t bits, mask[8]; } todo_v[40];
    unsigned left = 1, found = 0;
    memset(&todo_v[0], 0, sizeof(todo_v[0]));
    for (unsigned asked = 0; left && asked < 40 && found < V_TAGS; asked++) {
        uint8_t rx[16] = {0}, bits = todo_v[left - 1].bits, mask[8];
        unsigned n = 0;
        memcpy(mask, todo_v[left - 1].mask, 8);
        left--;
        nfl_answer_t a = call_v(bits, mask, rx, &n);
        for (int i = 0; i < 2 && a == NFL_BAD; i++) a = call_v(bits, mask, rx, &n);
        if (a == NFL_OK) {
            if (!found) *dsfid = rx[1];
            memcpy(uid[found++], rx + 2, 8);
        } else if (a == NFL_CLASH) {
            unsigned at = bits;
            if (n > 16u + bits) { at = n - 16; memcpy(mask, rx + 2, 8); }
            if (at >= 64 || left + 2 > 40) continue;
            for (unsigned k = 2; k--;) {
                for (unsigned i = at; i < 64; i++) mask[i / 8] &= (uint8_t)~(1u << i % 8);
                if (k) mask[at / 8] |= (uint8_t)(1u << at % 8);
                todo_v[left].bits = (uint8_t)(at + 1);
                memcpy(todo_v[left++].mask, mask, 8);
            }
        }
    }
    return found;
}
static bool blocks_v(unsigned first, unsigned count, uint8_t *out)
{
    static bool single;
    if (!first) single = false;
    for (unsigned k; count; count -= k, first += k, out += k * card.unit) {
        k = single || card.unit > 16 ? 1 : 32u / card.unit < count ? 32u / card.unit : count;
        const uint8_t arg[2] = {(uint8_t)first, (uint8_t)(k - 1)};
        const int r = to_v(0, k > 1 ? 0x23 : 0x20, arg, k > 1 ? 2 : 1, 8);
        if (r <= 0 || v_len != k * card.unit) {
            if (k == 1) return false;
            single = true;                                  /* it knows only the single command */
            k = 0;
            continue;
        }
        memcpy(out, v_rx, v_len);
    }
    return true;
}
static void type5(bool write)
{
    const uint8_t *m = card.mem;
    const unsigned head = m[2] ? 4 : 8, start = head;
    if (card.have < 16 || (m[0] != 0xe1 && m[0] != 0xe2) || m[1] >> 6 != 1 || (m[1] & 0x0c)) { words("No message on it"); return; }
    unsigned area = (m[2] ? m[2] : m[6] << 8 | m[7]) * 8u;
    if (area > card.have - start) area = card.have - start;
    if (area < 4) { words("No message on it"); return; }
    /* the reader for Type 2 begins 16 bytes in; the same blocks of type, length, value here */
    static EXT_RAM_BSS_ATTR uint8_t t[16 + NFCT_MEM];
    memcpy(t + 16, m + start, area);
    const uint8_t *msg = NULL;
    size_t len = 0;
    if (ls_t2t_find_ndef(t, 16 + area, 0, &msg, &len)) { words("Its message cannot be read"); return; }
    bool open = !(m[1] & 3) && m[start] == 3 && m[start + 1] != 0xff && card.tag.uid[6] != 0x07 && card.unit <= 8;
    for (unsigned i = start / card.unit; i <= (start + area - 1) / card.unit; i++) if (card.locks[i & 255] & 1) open = false;
    for (unsigned i = start + 2 + len; open && i < start + area; i++) {
        if (m[i] == 0xfe) break;
        if (m[i]) open = false;                             /* something else follows: leave it */
    }
    const unsigned fits = area - 3 < 254 ? area - 3 : 254;
    if (write) {
        if (!open || todo_len > fits) { words("Write failed, it is locked or too small"); return; }
        memcpy(t, m, start + area);
        t[start + 1] = 0;
        memcpy(t + start + 2, todo, todo_len);
        t[start + 2 + todo_len] = 0xfe;
        /* Length nought first and the true one last: half of a message is never one. */
        const unsigned u = card.unit, a = (start + 1) / u, z = (start + 2 + todo_len) / u;
        uint8_t arg[9];
        bool ok = true;
        for (unsigned i = a; ok && i <= z + 1; i++) {
            const unsigned b = i <= z ? i : a;
            if (i > z) t[start + 1] = (uint8_t)todo_len;
            arg[0] = (uint8_t)b;
            memcpy(arg + 1, t + b * u, u);
            ok = to_v(0, 0x21, arg, 1 + u, 25) > 0;
        }
        ok = ok && blocks_v(a, z - a + 1, wrote) && !memcmp(wrote, t + a * u, (z - a + 1) * u);
        if (!ok) { words("Write failed, hold the tag still and write again"); return; }
        memcpy(card.mem, t, start + area);
        msg = todo;
        len = todo_len;
    }
    card.tag.capacity = (uint16_t)area;
    if (len > sizeof(card.tag.ndef)) { words("The message is too long to show here"); return; }
    if (len) memcpy(card.tag.ndef, msg, len);
    card.tag.len = (uint16_t)len;
    card.tag.writable = open;
    if (open) card.tag.capacity = (uint16_t)fits;
    words(write ? "Written and read back" : len ? "Message read" : "No message on it");
}
static nfl_answer_t find_v(bool write)
{
    uint8_t uid[V_TAGS][8], rx[16];
    unsigned n;
    const nfl_answer_t a = call_v(0, rx, rx, &n);
    if (a != NFL_OK && a != NFL_CLASH) return a;
    const unsigned found = crowd_v(uid, &card.dsfid);
    if (!found) return NFL_BAD;
    unsigned mine = 0;
    if (write) while (mine < found && (expect[0] != 8 || memcmp(uid[mine], expect + 1, 8))) mine++;
    card.tech = NFCT_V;
    card.family = NFCT_ISO15693;
    card.others = (uint8_t)(found - 1);
    card.tag.uid_len = 8;
    memcpy(card.tag.uid, uid[mine < found ? mine : 0], 8);
    const char *who = maker(card.tag.uid[6]);
    snprintf(card.tag.type, sizeof(card.tag.type), "ISO 15693%s%s", who ? ", " : " tag", who ? who : "");
    if (mine == found) { words("Another tag, read this one first"); return NFL_OK; }
    int r = to_v(0, 0x2b, NULL, 0, 8);
    if (r > 0 && v_len >= 9) {
        unsigned k = 9;
        const uint8_t f = v_rx[0];
        if ((f & 1) && k < v_len) card.dsfid = v_rx[k++];
        if ((f & 2) && k < v_len) card.afi = v_rx[k++];
        if ((f & 4) && k + 1 < v_len) { card.units = (uint16_t)(v_rx[k] + 1); card.unit = (uint16_t)((v_rx[k + 1] & 31) + 1); k += 2; }
        if ((f & 8) && k < v_len) card.icref = v_rx[k++];
    }
    if (!card.unit) {                                       /* it does not say: its first block does */
        const uint8_t zero = 0;
        r = to_v(0, 0x20, &zero, 1, 8);
        if (r <= 0 || !v_len || v_len > 32) { words(r < 0 ? "The tag left before the end" : "Only its number is open"); return NFL_OK; }
        card.unit = (uint16_t)v_len;
        const unsigned bytes = v_rx[0] == 0xe1 && v_len >= 4 && v_rx[2] ? 4 + v_rx[2] * 8u : v_len;
        card.units = (uint16_t)(bytes / v_len);
    }
    unsigned blocks = card.units;
    if (blocks * card.unit > NFCT_MEM) blocks = NFCT_MEM / card.unit;
    for (unsigned at = 0; at < blocks; at += 8) {
        const unsigned k = blocks - at < 8 ? blocks - at : 8;
        if (!blocks_v(at, k, card.mem + at * card.unit)) break;
        card.have = (uint16_t)((at + k) * card.unit);
    }
    if (card.have < blocks * card.unit && call_v(0, rx, rx, &n) == NFL_QUIET) { words("The tag left before the end"); return NFL_OK; }
    for (unsigned at = 0; at < blocks && blocks <= 256; at += 32) {
        const unsigned k = blocks - at < 32 ? blocks - at : 32;
        const uint8_t arg[2] = {(uint8_t)at, (uint8_t)(k - 1)};
        if (to_v(0, 0x2c, arg, 2, 8) <= 0 || v_len != k) break;
        memcpy(card.locks + at, v_rx, k);
    }
    type5(write);
    if (card.others && !write) snprintf(card.tag.status, sizeof(card.tag.status), "%u tags here, this is one of them", found);
    return NFL_OK;
}

/* ---- the job ---------------------------------------------------------------- */

static void job(const ls_mixrf_nfc_io_t *io)
{
    const bool write = todo_len != 0;
    memset(&card, 0, sizeof(card));
    bool crowd = false, garbled = false, chip = true, reader = false;
    for (int pass = 0; pass < 3 && !card.tech && !crowd; pass++) {
        chip = nfl_begin(io);
        if (!chip) { reader = (nfl_reg(0x31) & 0x40) != 0; break; }
        for (int i = 0; i < 5 && !card.tech; i++) {
            if (!nfl_mode((nfl_tech_t)(NFL_A + i))) { chip = false; break; }
            const nfl_answer_t a = i == 0 ? find_a(io, write) : i == 1 ? find_b(write) : i == 4 ? find_v(write) : find_f(i == 2 ? 212 : 424, write);
            if (a == NFL_BAD) garbled = true;
            if (a == NFL_CLASH && i == 0) { crowd = true; break; }
        }
    }
    nfl_end();
    if (!card.tech) {
        kind("No card");
        words(crowd ? "More than one card, hold one alone" : reader ? "Another reader's field is here, move away" :
              !chip ? "The reader chip did not switch on" : garbled ? "Something answers, hold it closer or alone" : "No card answered");
    }
    if (card.family == NFCT_PRIVATE) {
        /* The name is all that is kept. */
        memset(card.tag.uid, 0, sizeof(card.tag.uid));
        memset(card.ats, 0, sizeof(card.ats));
        memset(card.app, 0, sizeof(card.app));
        memset(card.proto, 0, sizeof(card.proto));
        card.ats_len = 0;
        card.tag.atqa = card.tag.sak = 0;
        memset(said, 0, sizeof(said));
    }
    card.tag.ms = (uint32_t)(esp_timer_get_time() / 1000);
    any = true;
}
const nfct_card_t *nfct_card(void)
{
    ls_mixrf_status_t s;
    ls_mixrf_snapshot(&s);
    return any && !s.tag_busy ? &card : NULL;
}
bool nfct_read(void)
{
    ls_mixrf_status_t s;
    ls_mixrf_snapshot(&s);
    if (s.tag_busy) return false;
    todo_len = 0;
    return ls_mixrf_nfc_job(job);
}
bool nfct_write(const uint8_t *ndef, size_t len)
{
    const nfct_card_t *c = nfct_card();
    ls_nfc_ndef_record_t r[8];
    if (!c || !c->tag.writable || !len || len > sizeof(todo) || len > c->tag.capacity || ls_ndef_parse(ndef, len, r, 8, NULL)) return false;
    expect[0] = c->tag.uid_len;
    memcpy(expect + 1, c->tag.uid, 10);
    memcpy(todo, ndef, len);
    todo_len = (unsigned)len;
    return ls_mixrf_nfc_job(job);
}
