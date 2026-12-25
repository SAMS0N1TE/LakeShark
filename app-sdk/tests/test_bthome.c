#include "lap_bthome.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    /* the example of bthome.io: 25.06 C and 50.55 % */
    lap_bthome_t b;
    uint8_t ad[31];
    lap_bthome_begin(&b);
    assert(lap_bthome_put(&b, LAP_BTH_HUMIDITY, 50.55) && lap_bthome_put(&b, LAP_BTH_TEMPERATURE, 25.06));
    static const uint8_t want[] = {0x02, 0x01, 0x06, 0x0A, 0x16, 0xD2, 0xFC, 0x40, 0x02, 0xCA, 0x09, 0x03, 0xBF, 0x13};
    assert(lap_bthome_advert(&b, ad) == (int)sizeof(want) && !memcmp(ad, want, sizeof(want)));
    /* everything the board can say fits, sorted, and comes back */
    static const struct { int id; double v; } in[] = {{0x3A, 1}, {0x22, 1}, {0x16, 0}, {0x0C, 3.987}, {0x04, 1008.83}, {0x03, 43}, {0x02, -12.34}, {0x01, 87}, {0x00, 255}};
    lap_bthome_begin(&b);
    for (int i = 0; i < 9; i++) assert(lap_bthome_put(&b, in[i].id, in[i].v));
    assert(b.n == LAP_BTHOME_MAX && lap_bthome_advert(&b, ad) == 31);
    assert(!lap_bthome_put(&b, LAP_BTH_BATTERY, 1));
    lap_bthome_value_t v;
    int at = 0, k = 8, last = -1;
    while (lap_bthome_next(b.d, b.n, &at, &v)) { assert(v.id > last && v.id == in[k].id && fabs(v.value - in[k].v) < 1e-9); last = v.id; k--; }
    assert(k == -1 && at == b.n);
    /* what does not fit is not sent wrong */
    lap_bthome_begin(&b);
    assert(!lap_bthome_put(&b, LAP_BTH_BATTERY, 256) && !lap_bthome_put(&b, LAP_BTH_BATTERY, -1) && !lap_bthome_put(&b, LAP_BTH_TEMPERATURE, 400));
    assert(!lap_bthome_put(&b, LAP_BTH_TEMPERATURE, NAN) && !lap_bthome_put(&b, 0x99, 1) && b.n == 1);
    /* encrypted, another version, cut short */
    at = 0; assert(!lap_bthome_next((const uint8_t[]){0x41, 1, 2}, 3, &at, &v));
    at = 0; assert(!lap_bthome_next((const uint8_t[]){0x20, 1, 2}, 3, &at, &v));
    at = 0; assert(!lap_bthome_next((const uint8_t[]){0x40, 2, 2}, 3, &at, &v));
    puts("bthome ok");
}
