/* See lap_qr.h. */
#include "lakeshark_app.h"
#include "lap_qr.h"
#include "qrcodegen.h"
#include <string.h>

_Static_assert(sizeof(((lap_qr_t *)0)->code) >= qrcodegen_BUFFER_LEN_FOR_VERSION(LAP_QR_VERSION), "lap_qr");

bool lap_qr_make(lap_qr_t *qr, const char *text)
{
    uint8_t work[qrcodegen_BUFFER_LEN_FOR_VERSION(LAP_QR_VERSION)];
    if (qr->size && !strcmp(qr->text, text)) return true;
    qr->size = 0;
    if (strlen(text) >= sizeof(qr->text)) return false;
    strcpy(qr->text, text);
    if (!qrcodegen_encodeText(text, work, qr->code, qrcodegen_Ecc_LOW, 1, LAP_QR_VERSION, qrcodegen_Mask_AUTO, true)) return false;
    qr->size = qrcodegen_getSize(qr->code);
    return true;
}
void lap_qr_draw(const lap_qr_t *qr, int x, int y)
{
    const int w = lap_qr_cols(qr), h = lap_qr_rows(qr);
    for (int r = 0; r < h; r++) for (int c = 0; c < w; c++) {
        const bool top = qrcodegen_getModule(qr->code, c - 4, r * 2 - 4), low = qrcodegen_getModule(qr->code, c - 4, r * 2 - 3);
        const uint8_t a = LAP_ATTR(LAP_BLACK, LAP_WHITE | LAP_BRIGHT);
        if (r * 2 + 1 >= qr->size + 8) lap_put_cell(x + c, y + r, LAP_QUAD(1, 1, 0, 0), LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLACK));   /* the odd half row */
        else lap_put_cell(x + c, y + r, top || low ? LAP_QUAD(top, top, low, low) : (int16_t)' ', a);
    }
}
