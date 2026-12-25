/* What is on a tag, in words: the message lap_nfc_next hands over, taken apart
   into records a person can read, and messages made for lap_nfc_write.

       lap_ndef_t m;
       lap_ndef_read(&m, bytes, n);                    // n from ev.ndef_bytes
       for (int i = 0; i < m.n; i++) ... m.r[i].kind, m.r[i].text, m.r[i].more

       uint8_t out[144];
       int n = lap_ndef_link(out, sizeof(out), "https://example.org/");
       if (n > 0) lap_nfc_write(h, out, n);

   text is what counts (the link whole, the network's name, the person), more is
   the rest (the password, telephone and mail). Bytes that are no text become '.'.
   Nothing is allocated. */
#ifndef LAP_NDEF_H
#define LAP_NDEF_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LAP_NDEF_NONE, LAP_NDEF_TEXT, LAP_NDEF_LINK, LAP_NDEF_WIFI, LAP_NDEF_CONTACT, LAP_NDEF_PHONE, LAP_NDEF_MAIL,
       LAP_NDEF_PLACE, LAP_NDEF_APP, LAP_NDEF_BLUETOOTH, LAP_NDEF_OTHER };
typedef struct { uint8_t kind; uint16_t at, head, len; char text[128], more[96]; } lap_ndef_rec_t;    /* bytes at..at+head+len of the message */
typedef struct { uint8_t n, bad; lap_ndef_rec_t r[6]; } lap_ndef_t;     /* bad: it ends in the middle of a record */

int lap_ndef_read(lap_ndef_t *m, const uint8_t *d, size_t n);           /* how many records */
const char *lap_ndef_kind(int kind);                                    /* "LINK", "WI-FI" ... */
/* The bytes written, 0 when it does not fit. */
int lap_ndef_text(uint8_t *out, size_t cap, const char *text);
int lap_ndef_link(uint8_t *out, size_t cap, const char *url);           /* also tel:, mailto:, geo: */
int lap_ndef_wifi(uint8_t *out, size_t cap, const char *ssid, const char *password);
/* The kind of card by the two numbers it says on hello, and its room when known. */
const char *lap_ndef_card(uint16_t atqa, uint8_t sak, int capacity);

#ifdef __cplusplus
}
#endif
#endif
