/* A QR code in the app's cells: an address, a Wi-Fi name, a mesh key.

       static lap_qr_t qr;
       lap_qr_make(&qr, "http://192.168.1.20:8080/");      // when the text changes
       lap_qr_draw(&qr, x, y);                             // in draw()

   Two modules a row, so a code is lap_qr_cols cells wide and half as many
   rows high, border and all: 33 x 17 for an address like that one. Black on
   white in every theme that has them; phones read it off the glass. The
   encoder is qrcodegen.h (MIT), here for codes of any other shape. */
#ifndef LAP_QR_H
#define LAP_QR_H
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LAP_QR_VERSION 10                       /* 271 bytes of text, 57 modules */
typedef struct {
    int size;                                   /* modules a side, 0 for none */
    char text[272];
    uint8_t code[((LAP_QR_VERSION * 4 + 17) * (LAP_QR_VERSION * 4 + 17) + 7) / 8 + 1];
} lap_qr_t;
/* False when the text is too long. Making the same one again costs nothing. */
bool lap_qr_make(lap_qr_t *qr, const char *text);
static inline int lap_qr_cols(const lap_qr_t *qr) { return qr->size ? qr->size + 8 : 0; }
static inline int lap_qr_rows(const lap_qr_t *qr) { return qr->size ? (qr->size + 9) / 2 : 0; }
void lap_qr_draw(const lap_qr_t *qr, int x, int y);

#ifdef __cplusplus
}
#endif
#endif
