#include "lap_bthome.h"
#include <string.h>

/* bytes; sign; places behind the point; yes or no */
static const struct { uint8_t id, bytes, sign, places, yn; const char *name, *unit; } K[] = {
    {0x00, 1, 0, 0, 0, "packet", ""}, {0x01, 1, 0, 0, 0, "battery", "%"}, {0x02, 2, 1, 2, 0, "temperature", "C"},
    {0x03, 2, 0, 2, 0, "humidity", "%"}, {0x04, 3, 0, 2, 0, "pressure", "hPa"}, {0x05, 3, 0, 2, 0, "light", "lx"},
    {0x06, 2, 0, 2, 0, "weight", "kg"}, {0x08, 2, 1, 2, 0, "dew point", "C"}, {0x09, 1, 0, 0, 0, "count", ""},
    {0x0A, 3, 0, 3, 0, "energy", "kWh"}, {0x0B, 3, 0, 2, 0, "power", "W"}, {0x0C, 2, 0, 3, 0, "voltage", "V"},
    {0x0D, 2, 0, 0, 0, "dust 2.5", "ug/m3"}, {0x0E, 2, 0, 0, 0, "dust 10", "ug/m3"}, {0x0F, 1, 0, 0, 1, "on", ""},
    {0x10, 1, 0, 0, 1, "power", ""}, {0x11, 1, 0, 0, 1, "open", ""}, {0x12, 2, 0, 0, 0, "CO2", "ppm"},
    {0x13, 2, 0, 0, 0, "TVOC", "ug/m3"}, {0x14, 2, 0, 2, 0, "moisture", "%"}, {0x15, 1, 0, 0, 1, "battery low", ""},
    {0x16, 1, 0, 0, 1, "charging", ""}, {0x1A, 1, 0, 0, 1, "door open", ""}, {0x1E, 1, 0, 0, 1, "light", ""},
    {0x20, 1, 0, 0, 1, "wet", ""}, {0x21, 1, 0, 0, 1, "motion", ""}, {0x22, 1, 0, 0, 1, "moving", ""},
    {0x23, 1, 0, 0, 1, "somebody there", ""}, {0x2B, 1, 0, 0, 1, "tampered", ""}, {0x2D, 1, 0, 0, 1, "window open", ""},
    {0x2E, 1, 0, 0, 0, "humidity", "%"}, {0x2F, 1, 0, 0, 0, "moisture", "%"}, {0x3A, 1, 0, 0, 0, "button", ""},
    {0x3D, 2, 0, 0, 0, "count", ""}, {0x3E, 4, 0, 0, 0, "count", ""}, {0x3F, 2, 1, 1, 0, "rotation", "deg"},
    {0x40, 2, 0, 0, 0, "distance", "mm"}, {0x41, 2, 0, 1, 0, "distance", "m"}, {0x43, 2, 0, 3, 0, "current", "A"},
    {0x44, 2, 0, 2, 0, "speed", "m/s"}, {0x45, 2, 1, 1, 0, "temperature", "C"}, {0x46, 1, 0, 1, 0, "UV index", ""},
    {0x51, 2, 0, 3, 0, "acceleration", "m/s2"}, {0x57, 1, 1, 0, 0, "temperature", "C"}};
static const int TEN[4] = {1, 10, 100, 1000};
static int find(int id) {
    for (int i = 0; i < (int)(sizeof(K) / sizeof(K[0])); i++) if (K[i].id == id) return i;
    return -1;
}
void lap_bthome_begin(lap_bthome_t *b) { memset(b, 0, sizeof(*b)); b->d[0] = 0x40; b->n = 1; }
bool lap_bthome_put(lap_bthome_t *b, int id, double value) {
    const int k = find(id);
    if (k < 0 || b->n < 1 || b->n + 1 + K[k].bytes > LAP_BTHOME_MAX) return false;
    const double scaled = value * TEN[K[k].places];
    const double top = K[k].bytes == 4 ? 4294967295.0 : (double)((1u << (K[k].bytes * 8 - K[k].sign)) - 1);
    if (!(scaled >= (K[k].sign ? -top - 1 : 0)) || !(scaled <= top)) return false;
    const uint32_t raw = scaled < 0 ? (uint32_t)-(int32_t)(0.5 - scaled) : (uint32_t)(scaled + 0.5 > top ? top : scaled + 0.5);
    int at = 1;                                 /* behind every id that is not greater */
    while (at < b->n && b->d[at] <= id) at += 1 + K[find(b->d[at])].bytes;
    memmove(b->d + at + 1 + K[k].bytes, b->d + at, (size_t)(b->n - at));
    b->d[at] = (uint8_t)id;
    for (int i = 0; i < K[k].bytes; i++) b->d[at + 1 + i] = (uint8_t)(raw >> (8 * i));
    b->n += 1 + K[k].bytes;
    return true;
}
int lap_bthome_advert(const lap_bthome_t *b, uint8_t out[31]) {
    const uint8_t head[7] = {2, 1, 6, (uint8_t)(b->n + 3), 0x16, LAP_BTHOME_UUID & 255, LAP_BTHOME_UUID >> 8};
    memcpy(out, head, 7);
    memcpy(out + 7, b->d, (size_t)b->n);
    return 7 + b->n;
}
bool lap_bthome_next(const uint8_t *d, int n, int *at, lap_bthome_value_t *out) {
    if (n < 1 || d[0] & 1 || d[0] >> 5 != 2) return false;
    if (*at < 1) *at = 1;
    if (*at >= n) return false;
    const int k = find(d[*at]);
    if (k < 0 || *at + 1 + K[k].bytes > n) return false;
    uint32_t raw = 0;
    for (int i = 0; i < K[k].bytes; i++) raw |= (uint32_t)d[*at + 1 + i] << (8 * i);
    double v = raw;
    if (K[k].sign && raw >> (K[k].bytes * 8 - 1)) v -= (double)(1u << (K[k].bytes * 8));
    *out = (lap_bthome_value_t){K[k].id, (uint8_t)*at, (uint8_t)(1 + K[k].bytes), K[k].places, K[k].yn, v / TEN[K[k].places], K[k].name, K[k].unit};
    *at += 1 + K[k].bytes;
    return true;
}
